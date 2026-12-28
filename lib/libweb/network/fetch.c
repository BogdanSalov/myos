#include <web.h>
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
    free(r->body); free(r->url); free(r->mime);
    memset(r, 0, sizeof(*r));
}

typedef struct { web_response_t *r; const int *cancel; size_t capacity; } transfer_t;
static size_t append(char *data, size_t size, size_t count, void *ctx) {
    transfer_t *t = ctx;
    if(size && count > WEB_BODY_MAX / size) return 0;
    size_t n = size * count;
    if(n > WEB_BODY_MAX - t->r->size) return 0;
    size_t need = t->r->size + n + 1;
    if(need > t->capacity) {
        size_t cap = t->capacity ? t->capacity : 4096;
        while(cap < need) cap *= 2;
        if(cap > WEB_BODY_MAX + 1) cap = WEB_BODY_MAX + 1;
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

static int fetch(const char *url, const int *cancel, web_response_t *out, int resource) {
    if(!out) return -1;
    memset(out, 0, sizeof(*out));
    char *safe = web_url(NULL, url);
    if(!safe) { snprintf(out->error, sizeof(out->error), "Invalid HTTP(S) URL"); return -1; }
    CURL *c = curl_easy_init();
    if(!c) { free(safe); snprintf(out->error, sizeof(out->error), "No HTTP client"); return -1; }
    transfer_t t = {out, cancel, 0};
    CURLcode code;
#define SET(k, v) do { code = curl_easy_setopt(c, k, v); if(code) goto finish; } while(0)
    SET(CURLOPT_URL, safe);
    SET(CURLOPT_PROTOCOLS_STR, "http,https");
    SET(CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    SET(CURLOPT_DISALLOW_USERNAME_IN_URL, 1L);
    SET(CURLOPT_FOLLOWLOCATION, resource ? 0L : 1L);
    SET(CURLOPT_MAXREDIRS, 8L);
    SET(CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_2TLS);
    SET(CURLOPT_SSL_VERIFYPEER, 1L);
    SET(CURLOPT_SSL_VERIFYHOST, 2L);
    SET(CURLOPT_NOSIGNAL, 1L);
    SET(CURLOPT_CONNECTTIMEOUT_MS, resource ? 2000L : 10000L);
    SET(CURLOPT_TIMEOUT_MS, resource ? 2500L : 30000L);
    SET(CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)WEB_BODY_MAX);
    SET(CURLOPT_ACCEPT_ENCODING, "");
    SET(CURLOPT_USERAGENT, "MyOS-Browser/0.1");
    SET(CURLOPT_WRITEFUNCTION, append);
    SET(CURLOPT_WRITEDATA, &t);
    SET(CURLOPT_NOPROGRESS, 0L);
    SET(CURLOPT_XFERINFOFUNCTION, progress);
    SET(CURLOPT_XFERINFODATA, &t);
    code = curl_easy_perform(c);
finish:
#undef SET
    if(code == CURLE_OK) {
        char *effective = NULL, *mime = NULL;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &out->status);
        curl_easy_getinfo(c, CURLINFO_EFFECTIVE_URL, &effective);
        curl_easy_getinfo(c, CURLINFO_CONTENT_TYPE, &mime);
        out->url = web_url(NULL, effective);
        out->mime = strdup(mime ? mime : "application/octet-stream");
        if(!out->body) out->body = calloc(1, 1);
        if(!out->url || !out->mime || !out->body) code = CURLE_OUT_OF_MEMORY;
    }
    curl_easy_cleanup(c);
    free(safe);
    if(code != CURLE_OK) {
        web_response_free(out);
        snprintf(out->error, sizeof(out->error), "%s", curl_easy_strerror(code));
        return -1;
    }
    return 0;
}

int web_fetch(const char *url,const int *cancel,web_response_t *out) {
    return fetch(url,cancel,out,0);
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
    if(fetch(url,cancel,out,1)) return -1;
    if(out->status<200 || out->status>=300 || !web_same_origin(base,out->url)) {
        web_response_free(out); return -1;
    }
    return 0;
}
