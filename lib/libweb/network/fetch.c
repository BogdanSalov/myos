#include <web.h>
#include "session.h"
#include "../security/csp.h"
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

int web_init(void) { return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK ? 0 : -1; }
void web_shutdown(void) { curl_global_cleanup(); }

char *web_url(const char *base, const char *reference) {
    if(!reference || !*reference || strlen(reference) > WEB_URL_MAX) return NULL;
    for(const unsigned char *p = (const unsigned char *)reference; *p; ++p)
        if(*p < 32 || *p == 127) return NULL;
    CURLU *u = curl_url();
    char *scheme = NULL, *value = NULL, *result = NULL, *host = NULL;
    if(!u) return NULL;
    if(base && curl_url_set(u, CURLUPART_URL, base, CURLU_DISALLOW_USER)) goto done;
    if(curl_url_set(u, CURLUPART_URL, reference, CURLU_DISALLOW_USER)) goto done;
    if(curl_url_get(u, CURLUPART_SCHEME, &scheme, 0) ||
       (strcasecmp(scheme, "http") && strcasecmp(scheme, "https"))) goto done;
    if(curl_url_get(u, CURLUPART_HOST, &host, 0) || !*host) goto done;
    if(!curl_url_get(u, CURLUPART_URL, &value, 0) && strlen(value) <= WEB_URL_MAX)
        result = strdup(value);
done:
    curl_free(host); curl_free(scheme); curl_free(value); curl_url_cleanup(u);
    return result;
}

void web_response_free(web_response_t *r) {
    if(!r) return;
    free(r->body); free(r->url); free(r->mime);free(r->redirect);
    memset(r, 0, sizeof(*r));
}

typedef struct { web_response_t *r; const int *cancel; size_t capacity,limit; char **http_headers;size_t header_size; } transfer_t;
static size_t append(char *data, size_t size, size_t count, void *ctx) {
    transfer_t *t = ctx;
    if(size && count > t->limit / size) return 0;
    size_t n = size * count;
    if(n > t->limit - t->r->size) return 0;
    size_t need = t->r->size + n + 1;
    if(need > t->capacity) {
        size_t cap = t->capacity ? t->capacity : 4096;
        while(cap < need) cap *= 2;
        if(cap > t->limit + 1) cap = t->limit + 1;
        char *p = realloc(t->r->body, cap);
        if(!p) return 0;
        t->r->body = p; t->capacity = cap;
    }
    memcpy(t->r->body + t->r->size, data, n);
    t->r->size += n;
    t->r->body[t->r->size] = 0;
    return n;
}

static int progress(void *ctx, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un) {
    (void)dt; (void)dn; (void)ut; (void)un;
    transfer_t *t = ctx;
    return t->cancel && __atomic_load_n(t->cancel, __ATOMIC_ACQUIRE);
}

static size_t headers(char *data,size_t size,size_t count,void *ctx) {
    transfer_t *t=ctx;
    size_t n=size*count;
    if(n>=5 && !strncasecmp(data,"HTTP/",5)){
        t->r->has_csp=0;t->r->csp[0]=0;
        if(t->http_headers){free(*t->http_headers);*t->http_headers=NULL;t->header_size=0;}
    }else if(t->http_headers&&n&&memchr(data,':',n)&&strncasecmp(data,"Set-Cookie:",11)&&strncasecmp(data,"Set-Cookie2:",12)){
        if(n>65536u-t->header_size)return 0;
        char *p=realloc(*t->http_headers,t->header_size+n+1);if(!p)return 0;
        *t->http_headers=p;memcpy(p+t->header_size,data,n);t->header_size+=n;p[t->header_size]=0;
    }
    if(n>=24 && !strncasecmp(data,"Content-Security-Policy:",24))
        web_csp_append(t->r->csp,&t->r->has_csp,data+24,n-24);
    /* Obsolete folded CSP headers are rejected rather than truncated. */
    else if(n && (data[0]==' '||data[0]=='\t') && t->r->has_csp)t->r->has_csp=2;
    return n;
}
static int fetch_request_timeout(const char *url,const int *cancel,web_response_t *out,
                    int resource,int redirects,CURLSH *cookies,size_t limit,CURL *client,const char *post,const char *base,long timeout_ms,const web_http_options_t *http) {
    if(!out) return -1;
    memset(out, 0, sizeof(*out));
    char *safe = web_url(NULL, url);
    if(!safe) { snprintf(out->error, sizeof(out->error), "Invalid HTTP(S) URL"); return -1; }
    CURL *c = client ? client : curl_easy_init();
    if(!c) { free(safe); snprintf(out->error, sizeof(out->error), "No HTTP client"); return -1; }
    if(client) curl_easy_reset(c);
    transfer_t t = {.r=out,.cancel=cancel,.limit=limit,.http_headers=http?http->response_headers:NULL};
    CURLcode code;
    struct curl_slist *request_headers=NULL;
#define SET(k, v) do { code = curl_easy_setopt(c, k, v); if(code) goto finish; } while(0)
    SET(CURLOPT_URL, safe);
    if(post){
        SET(CURLOPT_POST,1L);
        SET(CURLOPT_POSTFIELDSIZE_LARGE,(curl_off_t)strlen(post));
        SET(CURLOPT_POSTFIELDS,post);
        if(base&&web_same_origin(base,safe)){
            const char *host=strstr(base,"://");
            if(host){
                size_t len=(size_t)(host+3-base)+strcspn(host+3,"/?#");
                char origin[WEB_URL_MAX+16];
                if(len<=WEB_URL_MAX){
                    snprintf(origin,sizeof(origin),"Origin: %.*s",(int)len,base);
                    request_headers=curl_slist_append(NULL,origin);
                    if(!request_headers){code=CURLE_OUT_OF_MEMORY;goto finish;}
                    SET(CURLOPT_HTTPHEADER,request_headers);
                }
            }
        }
    }
    if(http){
        if(!strcmp(http->method,"HEAD"))SET(CURLOPT_NOBODY,1L);
        else if(strcmp(http->method,"GET")){
            if(http->body){SET(CURLOPT_POSTFIELDSIZE_LARGE,(curl_off_t)http->body_size);SET(CURLOPT_POSTFIELDS,http->body);}
            SET(CURLOPT_CUSTOMREQUEST,http->method);
        }
        for(const char *p=http->headers;p&&*p;){
            size_t n=strcspn(p,"\n");char *line=strndup(p,n);
            if(!line){code=CURLE_OUT_OF_MEMORY;goto finish;}
            struct curl_slist *next=curl_slist_append(request_headers,line);free(line);
            if(!next){code=CURLE_OUT_OF_MEMORY;goto finish;}request_headers=next;
            p+=n;if(*p)p++;
        }
        if(request_headers)SET(CURLOPT_HTTPHEADER,request_headers);
    }
    SET(CURLOPT_PROTOCOLS_STR, "http,https");
    SET(CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    SET(CURLOPT_DISALLOW_USERNAME_IN_URL, 1L);
    SET(CURLOPT_FOLLOWLOCATION, redirects ? 1L : 0L);
    if(cookies) { SET(CURLOPT_SHARE,cookies); SET(CURLOPT_COOKIEFILE,""); }
    SET(CURLOPT_MAXREDIRS, 8L);
    SET(CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_2TLS);
    SET(CURLOPT_SSL_VERIFYPEER, 1L);
    SET(CURLOPT_SSL_VERIFYHOST, 2L);
    SET(CURLOPT_NOSIGNAL, 1L);
    if(timeout_ms<=0)timeout_ms=resource?15000L:30000L;
    SET(CURLOPT_CONNECTTIMEOUT_MS, timeout_ms<10000L?timeout_ms:10000L);
    SET(CURLOPT_TIMEOUT_MS, timeout_ms);
    SET(CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)limit);
    SET(CURLOPT_ACCEPT_ENCODING, "");
    SET(CURLOPT_USERAGENT, "MyOS-Browser/0.1");
    SET(CURLOPT_WRITEFUNCTION, append);
    SET(CURLOPT_WRITEDATA, &t);
    SET(CURLOPT_HEADERFUNCTION,headers);
    SET(CURLOPT_HEADERDATA,&t);
    SET(CURLOPT_NOPROGRESS, 0L);
    SET(CURLOPT_XFERINFOFUNCTION, progress);
    SET(CURLOPT_XFERINFODATA, &t);
    code = curl_easy_perform(c);
finish:
#undef SET
    if(code == CURLE_OK) {
        char *effective = NULL, *mime = NULL,*redirect=NULL;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &out->status);
        curl_easy_getinfo(c, CURLINFO_EFFECTIVE_URL, &effective);
        curl_easy_getinfo(c, CURLINFO_CONTENT_TYPE, &mime);
        out->url = web_url(NULL, effective);
        if(!curl_easy_getinfo(c,CURLINFO_REDIRECT_URL,&redirect)&&redirect)out->redirect=web_url(out->url,redirect);
        out->mime = strdup(mime ? mime : "application/octet-stream");
        if(!out->body) out->body = calloc(1, 1);
        if(!out->url || !out->mime || !out->body) code = CURLE_OUT_OF_MEMORY;
    }
    if(cookies) {
        struct curl_slist *list=NULL;
        if(!curl_easy_getinfo(c,CURLINFO_COOKIELIST,&list)) {
            unsigned count=0;
            for(struct curl_slist *p=list;p;p=p->next) count++;
            if(count>256) curl_easy_setopt(c,CURLOPT_COOKIELIST,"ALL");
            curl_slist_free_all(list);
        }
    }
    if(client) curl_easy_reset(c);
    else curl_easy_cleanup(c);
    curl_slist_free_all(request_headers);
    free(safe);
    if(code != CURLE_OK) {
        web_response_free(out);
        snprintf(out->error, sizeof(out->error), "%s", curl_easy_strerror(code));
        return -1;
    }
    return 0;
}

int web_fetch_request(const char *url,const int *cancel,web_response_t *out,
                    int resource,int redirects,CURLSH *cookies,size_t limit,CURL *client,const char *post,const char *base) {
    return fetch_request_timeout(url,cancel,out,resource,redirects,cookies,limit,client,post,base,0,NULL);
}
int web_fetch_reuse_timeout(const char *url,const int *cancel,web_response_t *out,int resource,int redirects,CURLSH *cookies,size_t limit,CURL *client,long timeout_ms){
    return fetch_request_timeout(url,cancel,out,resource,redirects,cookies,limit,client,NULL,NULL,timeout_ms,NULL);
}
int web_fetch_http(const char *url,const int *cancel,web_response_t *out,const web_http_options_t *http){
    return fetch_request_timeout(url,cancel,out,1,0,NULL,WEB_RESOURCE_BODY_MAX,NULL,NULL,NULL,0,http);
}
int web_fetch_reuse(const char *url,const int *cancel,web_response_t *out,int resource,int redirects,CURLSH *cookies,size_t limit,CURL *client){
    return web_fetch_request(url,cancel,out,resource,redirects,cookies,limit,client,NULL,NULL);
}
int web_fetch_internal(const char *url,const int *cancel,web_response_t *out,
                       int resource,int redirects,CURLSH *cookies,size_t limit) {
    return web_fetch_reuse(url,cancel,out,resource,redirects,cookies,limit,NULL);
}

int web_fetch(const char *url,const int *cancel,web_response_t *out) {
    return web_fetch_internal(url,cancel,out,0,1,NULL,WEB_BODY_MAX);
}
int web_same_origin(const char *a,const char *b) {
    if(!a || !b) return 0;
    CURLU *x=curl_url(), *y=curl_url();
    int same=0;
    if(!x || !y || curl_url_set(x,CURLUPART_URL,a,CURLU_DISALLOW_USER) ||
       curl_url_set(y,CURLUPART_URL,b,CURLU_DISALLOW_USER)) goto done;
    const CURLUPart parts[]={CURLUPART_SCHEME,CURLUPART_HOST,CURLUPART_PORT};
    for(size_t i=0;i<sizeof(parts)/sizeof(parts[0]);i++) {
        char *u=NULL,*v=NULL;
        int ok=!curl_url_get(x,parts[i],&u,CURLU_DEFAULT_PORT) &&
               !curl_url_get(y,parts[i],&v,CURLU_DEFAULT_PORT) && !strcasecmp(u,v);
        if(i==0 && ok) ok=!strcasecmp(u,"https") || !strcasecmp(u,"http");
        curl_free(u); curl_free(v);
        if(!ok) goto done;
    }
    same=1;
done:
    if(x) curl_url_cleanup(x);
    if(y) curl_url_cleanup(y);
    return same;
}
int web_fetch_resource(const char *base,const char *url,const int *cancel,web_response_t *out) {
    if(!out) return -1;
    memset(out,0,sizeof(*out));
    if(!web_same_origin(base,url) || (cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE))) return -1;
    if(web_fetch_internal(url,cancel,out,1,0,NULL,WEB_RESOURCE_BODY_MAX)) return -1;
    if(out->status<200 || out->status>=300 || !web_same_origin(base,out->url)) {
        web_response_free(out); return -1;
    }
    return 0;
}

/* Credential-free classic script redirects are individually checked before
 * sending a request. Cross-origin redirects and nonce-only redirect grants
 * stay blocked until the full Fetch/CSP redirect algorithms are implemented. */
int web_fetch_classic_resource(const char *base,const char *url,const web_csp_t *csp,const int *cancel,web_response_t *out){
    if(!out)return -1;
    memset(out,0,sizeof(*out));
    if(!web_resource_allowed(base,url,WEB_RESOURCE_SCRIPT,1)){
        snprintf(out->error,sizeof(out->error),"origin blocked");return -1;
    }
    char *next=strdup(url);
    if(!next){snprintf(out->error,sizeof(out->error),"out of memory");return -1;}
    for(unsigned hop=0;hop<4;hop++){
        if(web_fetch_internal(next,cancel,out,1,0,NULL,WEB_RESOURCE_BODY_MAX)){free(next);return -1;}
        if(out->status>=200&&out->status<300&&web_same_origin(next,out->url)){free(next);return 0;}
        if(out->status>=300&&out->status<400&&out->redirect&&hop<3&&
           web_same_origin(url,out->redirect)&&web_csp_allow(csp,CSP_SCRIPT,base,out->redirect,NULL,0,NULL,0)){
            free(next);next=out->redirect;out->redirect=NULL;web_response_free(out);continue;
        }
        long status=out->status;int redirect=out->redirect!=NULL;web_response_free(out);free(next);
        snprintf(out->error,sizeof(out->error),"HTTP %ld%s",status,redirect?" redirect blocked":"");return -1;
    }
    free(next);return -1;
}
