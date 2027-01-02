/* Cache slots are append-only during prefetch. Cached readers may run in parallel;
 * a response becomes immutable after its release publication. Navigation/reset
 * and noncached reads still require exclusive session ownership.
 * Bounded per-tab cookie session and per-document resource cache.
 * All session operations are serialized by the owning browser worker, except
 * prefetch transfers to distinct slots, joined before any cache is consumed. */
#include "session.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdint.h>
#include <time.h>

#define CACHE_MAX 96
#define CACHE_BYTES_MAX (48u*1024u*1024u)
#define WORKERS 4
/* One wall-clock budget for all initial script downloads, including redirects
 * and module imports. A failed script must not hold the HTML document hostage. */
#define SCRIPT_LOAD_MS 8000u
static uint64_t resource_now_ms(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC,&ts))return UINT64_MAX;
    return (uint64_t)ts.tv_sec*1000u+(uint64_t)ts.tv_nsec/1000000u;
}
typedef struct {
    char *url;
    web_resource_kind_t kind;
    web_response_t response;
    int ok;
} cache_entry_t;
struct web_session {
    CURLSH *cookies;
    /* Each lane is owned by at most one worker. Never share a live easy handle. */
    CURL *clients[WORKERS],*anonymous[WORKERS];
    pthread_mutex_t locks[CURL_LOCK_DATA_LAST];
    char *origin,*base;
    int passive;
    web_csp_t csp;
    cache_entry_t cache[CACHE_MAX];
    size_t count,cache_bytes;
    uint64_t script_deadline;
};
static void lock(CURL *c,curl_lock_data d,curl_lock_access a,void *ctx) {
    (void)c; (void)a;
    if((unsigned)d<(unsigned)CURL_LOCK_DATA_LAST) pthread_mutex_lock(&((web_session_t *)ctx)->locks[d]);
}
static void unlock(CURL *c,curl_lock_data d,void *ctx) {
    (void)c;
    if((unsigned)d<(unsigned)CURL_LOCK_DATA_LAST) pthread_mutex_unlock(&((web_session_t *)ctx)->locks[d]);
}
static void clear_cache(web_session_t *s) {
    for(size_t i=0;i<s->count;i++) {
        free(s->cache[i].url); web_response_free(&s->cache[i].response);
    }
    memset(s->cache,0,sizeof(s->cache)); s->count=0;s->cache_bytes=0;
}
static void reset_origin(web_session_t *s,const char *url) {
    if(web_same_origin(s->origin,url)) return;
    for(unsigned i=0;i<WORKERS;i++) {
        if(s->clients[i]) curl_easy_cleanup(s->clients[i]);
        s->clients[i]=NULL;
        if(s->anonymous[i])curl_easy_cleanup(s->anonymous[i]);
        s->anonymous[i]=NULL;
    }
    if(s->cookies) curl_share_cleanup(s->cookies);
    s->cookies=NULL; free(s->origin); s->origin=url?strdup(url):NULL;
    if(!s->origin) return;
    CURLSH *sh=curl_share_init();
    if(!sh) return;
    if(curl_share_setopt(sh,CURLSHOPT_USERDATA,s) ||
       curl_share_setopt(sh,CURLSHOPT_LOCKFUNC,lock) ||
       curl_share_setopt(sh,CURLSHOPT_UNLOCKFUNC,unlock) ||
       curl_share_setopt(sh,CURLSHOPT_SHARE,CURL_LOCK_DATA_COOKIE)) {
        curl_share_cleanup(sh); return;
    }
    /* Optional caches; a backend without session sharing still works. */
    (void)curl_share_setopt(sh,CURLSHOPT_SHARE,CURL_LOCK_DATA_DNS);
    (void)curl_share_setopt(sh,CURLSHOPT_SHARE,CURL_LOCK_DATA_SSL_SESSION);
    s->cookies=sh;
}
web_session_t *web_session_create(void) {
    web_session_t *s=calloc(1,sizeof(*s));
    if(!s) return NULL;
    unsigned i=0;
    for(;i<(unsigned)CURL_LOCK_DATA_LAST;i++) if(pthread_mutex_init(&s->locks[i],NULL)) {
        while(i) pthread_mutex_destroy(&s->locks[--i]);
        free(s); return NULL;
    }
    return s;
}
void web_session_destroy(web_session_t *s) {
    if(!s) return;
    clear_cache(s); reset_origin(s,NULL); free(s->base);
    for(unsigned i=0;i<(unsigned)CURL_LOCK_DATA_LAST;i++) pthread_mutex_destroy(&s->locks[i]);
    free(s);
}
static CURL *client_for(web_session_t *s,unsigned lane,CURLSH *cookies) {
    /* Credential-free cross-origin requests must not reuse cookie-bearing handles. */
    CURL **slot=cookies?&s->clients[lane]:&s->anonymous[lane];
    if(!*slot)*slot=curl_easy_init();
    return *slot;
}
int web_session_fetch(web_session_t *s,const char *url,const int *cancel,web_response_t *out) {
    if(!s) return web_fetch(url,cancel,out);
    clear_cache(s); free(s->base); s->base=NULL; s->passive=0;
    reset_origin(s,url);
    if(web_fetch_reuse(url,cancel,out,0,0,s->cookies,WEB_BODY_MAX,client_for(s,0,s->cookies))) return -1;
    /* Redirect navigation uses a fresh credential-free request. Do not carry
     * a cookie jar across origins or through an uninspected redirect chain. */
    if(out->status>=300 && out->status<400) {
        web_response_free(out);
        if(web_fetch(url,cancel,out)) return -1;
        reset_origin(s,out->url);
    }
    return 0;
}
/* Only explicit form navigation may issue a credential-bearing POST. Keep
 * the cookie jar on the exact origin and validate every redirect before I/O.
 * 307/308 retain the body only on the same HTTPS origin. */
int web_session_submit(web_session_t *s,const web_form_request_t *r,const int *cancel,web_response_t *out){
    if(!out)return -1;memset(out,0,sizeof(*out));
    if(!s||!r||!r->url||!r->base||!web_same_origin(r->base,r->url)||
       (r->body&&(strncasecmp(r->base,"https://",8)||strlen(r->body)>WEB_URL_MAX))||
       !memchr(r->csp,0,sizeof(r->csp))){
        snprintf(out->error,sizeof(out->error),"Unsafe form request");return -1;
    }
    web_csp_t policy={.state=r->csp_state};memcpy(policy.text,r->csp,sizeof(policy.text));
    if(!web_csp_allow(&policy,CSP_FORM,r->base,r->url,NULL,0,NULL,0)){
        snprintf(out->error,sizeof(out->error),"Form blocked by CSP");return -1;
    }
    char *next=strdup(r->url);if(!next)return -1;
    clear_cache(s);free(s->base);s->base=NULL;s->passive=0;reset_origin(s,r->base);
    const char *body=r->body;
    for(unsigned hop=0;hop<=5;hop++){
        if(cancel&&__atomic_load_n(cancel,__ATOMIC_ACQUIRE)){free(next);return -1;}
        if(web_fetch_request(next,cancel,out,0,0,s->cookies,WEB_BODY_MAX,client_for(s,0,s->cookies),body,r->base)){free(next);return -1;}
        long status=out->status;
        if(status<300||status>=400){free(next);return 0;}
        if(hop==5||!out->redirect||!web_same_origin(r->base,out->redirect)||
           !web_csp_allow(&policy,CSP_FORM,r->base,out->redirect,NULL,0,NULL,0)){
            web_response_free(out);free(next);snprintf(out->error,sizeof(out->error),"Form redirect blocked");return -1;
        }
        if(status==301||status==302||status==303)body=NULL;
        else if(status!=307&&status!=308){web_response_free(out);free(next);snprintf(out->error,sizeof(out->error),"Unsupported form redirect");return -1;}
        free(next);next=out->redirect;out->redirect=NULL;web_response_free(out);
    }
    free(next);return -1;
}
void web_session_begin_document(web_session_t *s,const char *base,int passive) {
    if(!s) return;
    clear_cache(s); free(s->base); s->base=base?strdup(base):NULL;
    s->passive=!!passive;s->csp=(web_csp_t){0};
    uint64_t now=resource_now_ms();
    s->script_deadline=now==UINT64_MAX?0:now+SCRIPT_LOAD_MS;
}
void web_session_set_csp(web_session_t *s,const web_csp_t *p){if(s)s->csp=p?*p:(web_csp_t){0};}
static int session_csp(web_session_t *s,const char *url,web_resource_kind_t kind){
    /* Script and stylesheet elements and module imports check their specific
     * authorization before entering the cache (including nonce metadata). */
    return kind==WEB_RESOURCE_SCRIPT||kind==WEB_RESOURCE_STYLE||web_csp_allow(&s->csp,kind==WEB_RESOURCE_FONT?CSP_FONT:CSP_IMAGE,s->base,url,NULL,0,NULL,0);
}
int web_resource_allowed(const char *base,const char *url,web_resource_kind_t kind,int passive) {
    if(kind!=WEB_RESOURCE_STYLE && kind!=WEB_RESOURCE_IMAGE && kind!=WEB_RESOURCE_SCRIPT && kind!=WEB_RESOURCE_FONT) return 0;
    if(web_same_origin(base,url)) return 1;
    if(kind==WEB_RESOURCE_FONT)return 0; /* font Fetch requires CORS; not implemented yet */
    /* Cross-origin HTTPS resources are credential-free. Script callers
     * independently enforce CSP, classic-only and CORS/SRI restrictions. */
    if(!passive || !base || !url ||
       strncasecmp(base,"https://",8) || strncasecmp(url,"https://",8)) return 0;
    char *b=web_url(NULL,base),*u=web_url(NULL,url);
    int ok=b && u; free(b); free(u); return ok;
}
static int mime_ok(const char *mime,web_resource_kind_t kind) {
    if(!mime) return 0;
    if(kind==WEB_RESOURCE_IMAGE) return !strncasecmp(mime,"image/",6);
    if(kind==WEB_RESOURCE_FONT)return !strncasecmp(mime,"font/",5)||!strncasecmp(mime,"application/font-",17)||!strncasecmp(mime,"application/x-font-",19)||!strcmp(mime,"application/octet-stream");
    const char *types[]={"text/css","text/javascript","application/javascript","application/ecmascript","text/ecmascript","application/x-javascript","text/jscript","text/livescript","text/x-javascript","text/x-ecmascript","application/x-ecmascript","text/javascript1.0","text/javascript1.1","text/javascript1.2","text/javascript1.3","text/javascript1.4","text/javascript1.5"};
    size_t first=kind==WEB_RESOURCE_STYLE?0:1, end=kind==WEB_RESOURCE_STYLE?1:sizeof(types)/sizeof(types[0]);
    for(size_t i=first;i<end;i++) {
        size_t n=strlen(types[i]);
        if(!strncasecmp(mime,types[i],n) && (!mime[n] || mime[n]==';' || mime[n]==' ')) return 1;
    }
    return 0;
}
static void transfer(web_session_t *s,cache_entry_t *e,const int *cancel,unsigned lane) {
    if(cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE)) return;
    CURLSH *cookies=web_same_origin(s->origin,e->url) && web_same_origin(s->base,e->url)?s->cookies:NULL;
    char *target=strdup(e->url);
    if(!target)return;
    for(unsigned hop=0;;hop++){
        long timeout=15000L;
        if(e->kind==WEB_RESOURCE_SCRIPT){
            uint64_t now=resource_now_ms();
            if(now==UINT64_MAX||now>=s->script_deadline){
                web_response_free(&e->response);
                snprintf(e->response.error,sizeof(e->response.error),"Initial script download budget exhausted");
                free(target);return;
            }
            timeout=(long)(s->script_deadline-now);
        }
        if(web_fetch_reuse_timeout(target,cancel,&e->response,1,0,cookies,WEB_RESOURCE_BODY_MAX,client_for(s,lane,cookies),timeout)){free(target);return;}
        /* Same-origin only, and check every redirect against document CSP.
         * Script metadata is unavailable in this cache layer, so nonce/hash
         * only redirects conservatively remain blocked. */
        web_response_t *r=&e->response;
        if(hop>=3||r->status<300||r->status>=400||!r->redirect||
           !web_same_origin(e->url,r->redirect)||
           !web_csp_allow(&s->csp,e->kind==WEB_RESOURCE_SCRIPT?CSP_SCRIPT:e->kind==WEB_RESOURCE_STYLE?CSP_STYLE:e->kind==WEB_RESOURCE_FONT?CSP_FONT:CSP_IMAGE,
                           s->base,r->redirect,NULL,0,NULL,0))break;
        free(target);target=r->redirect;r->redirect=NULL;web_response_free(r);
    }
    free(target);
    if(e->response.status>=200 && e->response.status<300 &&
       web_same_origin(e->url,e->response.url) && mime_ok(e->response.mime,e->kind)) {
        size_t size=e->response.size,used=__atomic_load_n(&s->cache_bytes,__ATOMIC_RELAXED);
        while(size<=CACHE_BYTES_MAX-used) {
            if(__atomic_compare_exchange_n(&s->cache_bytes,&used,used+size,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){
                __atomic_store_n(&e->ok,1,__ATOMIC_RELEASE);return;
            }
        }
    }
    long status=e->response.status;char reason[96];snprintf(reason,sizeof(reason),"%s",e->response.mime?e->response.mime:"no MIME");
    web_response_free(&e->response);
    snprintf(e->response.error,sizeof(e->response.error),"HTTP %ld or resource policy/budget (%s)",status,reason);
}
static cache_entry_t *find(web_session_t *s,const char *url,web_resource_kind_t kind) {
    size_t count=__atomic_load_n(&s->count,__ATOMIC_ACQUIRE);
    for(size_t i=0;i<count;i++) if(s->cache[i].kind==kind && !strcmp(s->cache[i].url,url)) return &s->cache[i];
    return NULL;
}
static cache_entry_t *add(web_session_t *s,const char *url,web_resource_kind_t kind) {
    size_t count=__atomic_load_n(&s->count,__ATOMIC_RELAXED);
    if(count==CACHE_MAX || !web_resource_allowed(s->base,url,kind,s->passive) || !session_csp(s,url,kind)) return NULL;
    char *copy=strdup(url); if(!copy) return NULL;
    cache_entry_t *e=&s->cache[count];e->url=copy;e->kind=kind;
    __atomic_store_n(&s->count,count+1,__ATOMIC_RELEASE);return e;
}
typedef struct { web_session_t *s; size_t next,end; const int *cancel; } batch_t;
typedef struct { batch_t *batch; unsigned lane; } worker_arg_t;
static void *worker(void *ctx) {
    worker_arg_t *arg=ctx;
    batch_t *b=arg->batch;
    for(;;) {
        size_t i=__atomic_fetch_add(&b->next,1,__ATOMIC_RELAXED);
        if(i>=b->end) break;
        transfer(b->s,&b->s->cache[i],b->cancel,arg->lane);
    }
    return NULL;
}
void web_session_prefetch(web_session_t *s,const web_resource_request_t *req,size_t count,const int *cancel) {
    if(!s || !req) return;
    size_t start=s->count;
    for(size_t i=0;i<count && s->count<CACHE_MAX;i++)
        if(req[i].url && !find(s,req[i].url,req[i].kind)) add(s,req[i].url,req[i].kind);
    if(start==s->count) return;
    batch_t b={s,start,s->count,cancel}; pthread_t threads[WORKERS-1]; unsigned n=0;
    worker_arg_t args[WORKERS];
    for(unsigned i=0;i<WORKERS;i++) args[i]=(worker_arg_t){&b,i};
    size_t lanes=s->count-start;
    while(n<WORKERS-1 && n+1<lanes && !pthread_create(&threads[n],NULL,worker,&args[n+1])) n++;
    worker(&args[0]);
    for(unsigned i=0;i<n;i++) pthread_join(threads[i],NULL);
}
static int get_resource(web_session_t *s,const char *base,const char *url,web_resource_kind_t kind,const int *cancel,int cache_only,web_response_t *out) {
    if(!out) return -1;
    memset(out,0,sizeof(*out));
    if(!s || !web_same_origin(base,s->base) || !web_resource_allowed(base,url,kind,s->passive) || !session_csp(s,url,kind) ||
       (cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE))) return -1;
    cache_entry_t *e=find(s,url,kind);
    if(!e && cache_only) return -1;
    if(!e) { e=add(s,url,kind); if(!e) return -1; transfer(s,e,cancel,0); }
    if(!__atomic_load_n(&e->ok,__ATOMIC_ACQUIRE)){
        /* Failure text is only read by the exclusive, joined loader. */
        if(!cache_only)snprintf(out->error,sizeof(out->error),"%s",e->response.error);
        return -1;
    }
    const web_response_t *r=&e->response;
    out->body=malloc(r->size+1); out->url=strdup(r->url); out->mime=strdup(r->mime);
    if(!out->body || !out->url || !out->mime) { web_response_free(out); return -1; }
    memcpy(out->body,r->body,r->size+1); out->size=r->size; out->status=r->status; out->has_csp=r->has_csp;memcpy(out->csp,r->csp,sizeof(out->csp));
    return 0;
}

int web_session_resource(web_session_t *s,const char *base,const char *url,web_resource_kind_t kind,const int *cancel,web_response_t *out) {
    return get_resource(s,base,url,kind,cancel,0,out);
}
int web_session_cached(web_session_t *s,const char *base,const char *url,web_resource_kind_t kind,web_response_t *out) {
    return get_resource(s,base,url,kind,NULL,1,out);
}
