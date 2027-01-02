/* The network thread: libcurl's multi interface, redirects with cookies of
 * the right site only, a cache in memory, WebSockets. Interface: loader.h. */
#include "loader.h"
#include <curl/curl.h>
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define CACHE_BYTES (64u*1024u*1024u)
#define CACHE_ENTRIES 1024
#define REDIRECTS 20
typedef struct cached {
    struct cached *next,*prev; char *url,*headers,*body,*etag,*modified,*vary_cookie; size_t size; int status; time_t fresh_until;
} cached_t;
typedef struct entry {
    web_load_t out; struct entry *next; web_loader_t *l; web_load_fn fn; void *ctx;
    CURL *e; struct curl_slist *list; char *method,*given,*referrer,*top; uint8_t *data; size_t data_size,capacity,limit;
    int timeout; uint8_t no_cookies,no_cache,reload,stream,manual,hops,told,failed; size_t header_size; cached_t *old;
} entry_t;
struct web_loader {
    pthread_t thread; pthread_mutex_t lock; CURLM *multi; CURLSH *share; pthread_mutex_t shared[CURL_LOCK_DATA_LAST];
    entry_t *queue,**tail; int quit,active; char *agent,*languages; /* languages: the Accept-Language line */
    cached_t *first,*last; size_t bytes,count; /* used by the network thread only; the newest first */
    CURL *jar; /* to read and write cookies */
};
static void share_lock(CURL *e,curl_lock_data d,curl_lock_access a,void *p){(void)e;(void)a;pthread_mutex_lock(&((web_loader_t *)p)->shared[d]);}
static void share_unlock(CURL *e,curl_lock_data d,void *p){(void)e;pthread_mutex_unlock(&((web_loader_t *)p)->shared[d]);}

/* ---- headers ---- */
static char *find_header(const char *h,const char *name){
    size_t n=strlen(name),used=0;char *o=NULL;
    for(const char *p=h;p&&*p;){
        const char *e=strchr(p,'\n');if(!e)e=p+strlen(p);
        if(!strncasecmp(p,name,n)&&p[n]==':'){
            const char *v=p+n+1;while(v<e&&*v==' ')v++;
            size_t k=(size_t)(e-v);char *q=realloc(o,used+k+3);if(!q)break;
            o=q;if(used){memcpy(o+used,", ",2);used+=2;}
            memcpy(o+used,v,k);used+=k;o[used]=0;
        }
        p=*e?e+1:e;
    }
    return o;
}
char *web_load_header(const web_load_t *l,const char *name){return find_header(l->headers,name);}
/* ---- cache ---- */
static void cache_drop(web_loader_t *l,cached_t *c){
    if(c->prev)c->prev->next=c->next;else l->first=c->next;
    if(c->next)c->next->prev=c->prev;else l->last=c->prev;
    l->bytes-=c->size;l->count--;free(c->url);free(c->headers);free(c->body);free(c->etag);free(c->modified);free(c);
}
static cached_t *cache_find(web_loader_t *l,const char *url){for(cached_t *c=l->first;c;c=c->next)if(!strcmp(c->url,url))return c;return NULL;}
static time_t freshness(const char *headers){ /* seconds from now; <0: must not be kept */
    char *c=find_header(headers,"cache-control");time_t t=0;int given=0;
    if(c){
        for(char *p=c;*p;p++)*p=(char)tolower((unsigned char)*p);
        if(strstr(c,"no-store")){free(c);return -1;}
        char *m=strstr(c,"max-age=");if(m){t=strtol(m+8,NULL,10);given=1;}
        if(strstr(c,"no-cache")){t=0;given=1;}
        free(c);
    }
    if(!given&&(c=find_header(headers,"expires"))){time_t at=curl_getdate(c,NULL),now=time(NULL);if(at>now)t=at-now;given=1;free(c);}
    if(!given&&(c=find_header(headers,"last-modified"))){time_t at=curl_getdate(c,NULL),now=time(NULL);if(at>0&&at<now)t=(now-at)/10;if(t>86400)t=86400;free(c);}
    return t;
}
static void cache_put(web_loader_t *l,entry_t *e,const char *url){
    web_load_t *o=&e->out;if(o->status!=200||o->size>CACHE_BYTES/4)return;
    time_t t=freshness(o->headers);cached_t *old=cache_find(l,url);if(old)cache_drop(l,old);
    char *etag=find_header(o->headers,"etag"),*mod=find_header(o->headers,"last-modified"),*vary=find_header(o->headers,"vary");
    if(t<0||(vary&&strchr(vary,'*'))||(t==0&&!etag&&!mod)){free(etag);free(mod);free(vary);return;}
    free(vary);cached_t *c=calloc(1,sizeof(*c));if(c){
        c->url=strdup(url);c->headers=strdup(o->headers?o->headers:"");c->body=malloc(o->size+1);c->size=o->size;c->status=200;c->etag=etag;c->modified=mod;c->fresh_until=time(NULL)+t;
        if(c->url&&c->headers&&c->body){memcpy(c->body,o->body?o->body:"",o->size);c->body[o->size]=0;c->next=l->first;if(l->first)l->first->prev=c;else l->last=c;l->first=c;l->bytes+=c->size;l->count++;etag=mod=NULL;}
        else{free(c->url);free(c->headers);free(c->body);free(c);}
    }
    free(etag);free(mod);while(l->last&&(l->bytes>CACHE_BYTES||l->count>CACHE_ENTRIES))cache_drop(l,l->last);
}
static int from_cache(entry_t *e,const cached_t *c){
    web_load_t *o=&e->out;free(o->headers);free(o->body);o->status=c->status;o->headers=strdup(c->headers);o->body=malloc(c->size+1);o->size=c->size;
    if(!o->headers||!o->body){o->status=0;return 0;}
    memcpy(o->body,c->body,c->size+1);return 1;
}
/* ---- transfers ---- */
static size_t on_header(char *p,size_t a,size_t b,void *ctx){
    entry_t *e=ctx;size_t n=a*b;web_load_t *o=&e->out;
    if(n>=5&&!strncasecmp(p,"HTTP/",5)){free(o->headers);o->headers=NULL;e->header_size=0;return n;}
    while(n&&(p[n-1]=='\n'||p[n-1]=='\r'))n--;
    const char *c=memchr(p,':',n);if(!c||!strncasecmp(p,"set-cookie",10))return a*b;
    if(e->header_size+n>256*1024)return 0;
    char *q=realloc(o->headers,e->header_size+n+2);if(!q)return 0;
    o->headers=q;q+=e->header_size;memcpy(q,p,n);for(char *k=q;k<q+(c-p);k++)*k=(char)tolower((unsigned char)*k);
    q[n]='\n';q[n+1]=0;e->header_size+=n+1;return a*b;
}
static void tell_head(entry_t *e){
    if(e->told)return;
    long s=0;curl_easy_getinfo(e->e,CURLINFO_RESPONSE_CODE,&s);e->out.status=(int)s;e->told=1;if(e->stream)e->fn(e->ctx,&e->out,WEB_LOAD_HEAD);
}
static size_t on_body(char *p,size_t a,size_t b,void *ctx){
    entry_t *e=ctx;size_t n=a*b;web_load_t *o=&e->out;if(__atomic_load_n(&o->cancelled,__ATOMIC_ACQUIRE))return 0;
    long s=0;curl_easy_getinfo(e->e,CURLINFO_RESPONSE_CODE,&s);if(s>=300&&s<400&&!e->manual){char *r=NULL;if(!curl_easy_getinfo(e->e,CURLINFO_REDIRECT_URL,&r)&&r)return n;}
    if(n>e->limit-o->size){snprintf(o->error,sizeof(o->error),"The answer is too big");return 0;}
    size_t need=o->size+n+1;
    if(need>e->capacity){size_t c=e->capacity?e->capacity:8192;while(c<need)c*=2;char *q=realloc(o->body,c);if(!q)return 0;o->body=q;e->capacity=c;}
    memcpy(o->body+o->size,p,n);o->size+=n;o->body[o->size]=0;
    if(e->stream){tell_head(e);e->fn(e->ctx,o,WEB_LOAD_DATA);o->size=0;} /* the receiver took it */
    return n;
}
static int on_progress(void *ctx,curl_off_t a,curl_off_t b,curl_off_t c,curl_off_t d){(void)a;(void)b;(void)c;(void)d;return __atomic_load_n(&((entry_t *)ctx)->out.cancelled,__ATOMIC_ACQUIRE);}
static void add_line(entry_t *e,const char *s){struct curl_slist *n=curl_slist_append(e->list,s);if(n)e->list=n;}
static int has_line(const char *h,const char *name){size_t n=strlen(name);for(const char *p=h;p&&*p;){if(!strncasecmp(p,name,n)&&p[n]==':')return 1;p=strchr(p,'\n');if(p)p++;}return 0;}
static int begin(web_loader_t *l,entry_t *e){
    web_load_t *o=&e->out;CURL *c=e->e?e->e:curl_easy_init();if(!c)return -1;
    e->e=c;curl_easy_reset(c);curl_slist_free_all(e->list);e->list=NULL;int get=!strcmp(e->method,"GET");
#define SET(k,v) curl_easy_setopt(c,k,v)
    SET(CURLOPT_URL,o->url);SET(CURLOPT_PROTOCOLS_STR,"http,https");SET(CURLOPT_NOSIGNAL,1L);SET(CURLOPT_HTTP_VERSION,(long)CURL_HTTP_VERSION_2TLS);SET(CURLOPT_PIPEWAIT,1L);
    SET(CURLOPT_ACCEPT_ENCODING,"");SET(CURLOPT_USERAGENT,l->agent);SET(CURLOPT_CONNECTTIMEOUT_MS,15000L);if(!e->stream)SET(CURLOPT_TIMEOUT_MS,(long)(e->timeout?e->timeout:60000));
    SET(CURLOPT_WRITEFUNCTION,on_body);SET(CURLOPT_WRITEDATA,e);SET(CURLOPT_HEADERFUNCTION,on_header);SET(CURLOPT_HEADERDATA,e);SET(CURLOPT_NOPROGRESS,0L);SET(CURLOPT_XFERINFOFUNCTION,on_progress);SET(CURLOPT_XFERINFODATA,e);SET(CURLOPT_PRIVATE,e);
    SET(CURLOPT_DISALLOW_USERNAME_IN_URL,0L);SET(CURLOPT_COOKIEFILE,"");
    if(!e->no_cookies&&(!e->top||web_url_same_site(e->top,o->url)))SET(CURLOPT_SHARE,l->share);
    if(!strcmp(e->method,"HEAD"))SET(CURLOPT_NOBODY,1L);
    else if(!get){
        if(e->data||!strcmp(e->method,"POST")||!strcmp(e->method,"PUT")){SET(CURLOPT_POSTFIELDSIZE_LARGE,(curl_off_t)e->data_size);SET(CURLOPT_POSTFIELDS,e->data?(char *)e->data:"");}
        SET(CURLOPT_CUSTOMREQUEST,e->method);
    }
    for(const char *p=e->given;p&&*p;){size_t n=strcspn(p,"\n");char *s=strndup(p,n);if(s){add_line(e,s);free(s);}p+=n;if(*p)p++;}
    if(!has_line(e->given,"accept"))add_line(e,"Accept: */*");
    if(!has_line(e->given,"accept-language"))add_line(e,l->languages);
    if(e->data&&!has_line(e->given,"content-type"))add_line(e,"Content-Type:");
    add_line(e,"Expect:");
    if(e->referrer&&!(web_url_is(e->referrer,"https")&&!web_url_is(o->url,"https"))){ /* other sites learn only the origin */
        char *r=NULL;if(web_url_same_origin(e->referrer,o->url))r=strndup(e->referrer,strcspn(e->referrer,"#"));
        else{web_url_parts_t u;if(!web_url_split(e->referrer,&u)){if(asprintf(&r,"%s/",u.origin)<0)r=NULL;web_url_parts_free(&u);}}
        if(r)SET(CURLOPT_REFERER,r);
        free(r);
    }
    e->old=NULL;
    if(get&&!e->no_cache&&!e->stream){
        cached_t *k=cache_find(l,o->url);
        if(k&&(!e->reload)&&k->fresh_until>time(NULL)&&from_cache(e,k))return 1;
        if(k&&(k->etag||k->modified)){
            char b[600];if(k->etag){snprintf(b,sizeof(b),"If-None-Match: %.500s",k->etag);add_line(e,b);}
            if(k->modified){snprintf(b,sizeof(b),"If-Modified-Since: %.500s",k->modified);add_line(e,b);}
        }
    }
    SET(CURLOPT_HTTPHEADER,e->list);
#undef SET
    free(o->headers);o->headers=NULL;e->header_size=0;o->size=0;e->told=0;o->error[0]=0;
    return curl_multi_add_handle(l->multi,c)?-1:0;
}
static void done(web_loader_t *l,entry_t *e){
    if(e->e){curl_multi_remove_handle(l->multi,e->e);curl_easy_cleanup(e->e);e->e=NULL;}
    curl_slist_free_all(e->list);e->list=NULL;l->active--;
    if(!e->out.body)e->out.body=calloc(1,1);
    if(!e->out.body)e->out.status=0;
    if(!e->out.status&&!e->out.error[0])snprintf(e->out.error,sizeof(e->out.error),e->out.cancelled?"Cancelled":"Cannot load");
    e->fn(e->ctx,&e->out,WEB_LOAD_DONE);
}
static void finished(web_loader_t *l,entry_t *e,CURLcode code){
    web_load_t *o=&e->out;curl_multi_remove_handle(l->multi,e->e);
    if(code){o->status=0;if(!o->error[0])snprintf(o->error,sizeof(o->error),"%s",curl_easy_strerror(code));done(l,e);return;}
    long s=0;char *r=NULL;curl_easy_getinfo(e->e,CURLINFO_RESPONSE_CODE,&s);curl_easy_getinfo(e->e,CURLINFO_REDIRECT_URL,&r);o->status=(int)s;
    if(s==304){cached_t *k=cache_find(l,o->url);if(k){time_t t=freshness(o->headers);k->fresh_until=time(NULL)+(t>0?t:0);if(from_cache(e,k)){done(l,e);return;}}}
    if((s==301||s==302||s==303||s==307||s==308)&&r){
        char *next=web_url_resolve(NULL,r);if(!next){o->status=0;snprintf(o->error,sizeof(o->error),"Redirect to a wrong address");done(l,e);return;}
        if(e->manual){o->redirect=next;done(l,e);return;}
        if(++e->hops>REDIRECTS||!(web_url_is(next,"http")||web_url_is(next,"https"))){free(next);o->status=0;snprintf(o->error,sizeof(o->error),"Too many redirects");done(l,e);return;}
        const char *hash=strchr(o->url,'#');if(hash&&!strchr(next,'#')){char *q=malloc(strlen(next)+strlen(hash)+1);if(q){sprintf(q,"%s%s",next,hash);free(next);next=q;}}
        if(s==303||((s==301||s==302)&&!strcmp(e->method,"POST"))){if(strcmp(e->method,"HEAD")){free(e->method);e->method=strdup("GET");}free(e->data);e->data=NULL;e->data_size=0;}
        free(o->url);o->url=next;o->redirected=1;int k=e->method?begin(l,e):-1;
        if(k){if(k<0)o->status=0;done(l,e);}
        return;
    }
    if(e->stream)tell_head(e);
    else if(!strcmp(e->method,"GET")&&!e->no_cache)cache_put(l,e,o->url);
    done(l,e);
}
static void *work(void *p){
    web_loader_t *l=p;
    for(;;){
        pthread_mutex_lock(&l->lock);entry_t *q=l->queue;l->queue=NULL;l->tail=&l->queue;int quit=l->quit;pthread_mutex_unlock(&l->lock);
        while(q){
            entry_t *e=q;q=q->next;e->next=NULL;l->active++;int k=e->out.cancelled||quit?-1:begin(l,e);if(k){if(k<0)e->out.status=0;done(l,e);}
        }
        int running=0;curl_multi_perform(l->multi,&running);
        CURLMsg *m;int left;while((m=curl_multi_info_read(l->multi,&left)))if(m->msg==CURLMSG_DONE){entry_t *e=NULL;curl_easy_getinfo(m->easy_handle,CURLINFO_PRIVATE,&e);CURLcode c=m->data.result;if(e)finished(l,e,c);}
        if(quit&&!l->active)break;
        pthread_mutex_lock(&l->lock);int more=l->queue!=NULL;pthread_mutex_unlock(&l->lock);
        if(!more)curl_multi_poll(l->multi,NULL,0,l->active?1000:60000,NULL);
    }
    return NULL;
}
static char *language_line(const char *list){ /* each next one is wanted a little less */
    char *o=NULL;size_t n=0;FILE *f=open_memstream(&o,&n);if(!f)return NULL;
    fputs("Accept-Language: ",f);int q=10;
    for(const char *s=list;*s;){size_t k=strcspn(s,", ");if(k){fprintf(f,"%s%.*s",q<10?",":"",(int)k,s);if(q<10)fprintf(f,";q=0.%d",q);if(q>1)q--;}s+=k;s+=strspn(s,", ");}
    fclose(f);return o;
}
web_loader_t *web_loader_create(const char *agent,const char *languages){
    static int ready;if(!__atomic_exchange_n(&ready,1,__ATOMIC_ACQ_REL)&&curl_global_init(CURL_GLOBAL_DEFAULT))return NULL;
    web_loader_t *l=calloc(1,sizeof(*l));if(!l)return NULL;
    l->tail=&l->queue;l->agent=strdup(agent);l->languages=language_line(languages);l->multi=curl_multi_init();l->share=curl_share_init();l->jar=curl_easy_init();
    pthread_mutex_init(&l->lock,NULL);for(int i=0;i<CURL_LOCK_DATA_LAST;i++)pthread_mutex_init(&l->shared[i],NULL);
    if(!l->agent||!l->languages||!l->multi||!l->share||!l->jar)goto failed;
    curl_share_setopt(l->share,CURLSHOPT_USERDATA,l);curl_share_setopt(l->share,CURLSHOPT_LOCKFUNC,share_lock);curl_share_setopt(l->share,CURLSHOPT_UNLOCKFUNC,share_unlock);
    if(curl_share_setopt(l->share,CURLSHOPT_SHARE,CURL_LOCK_DATA_COOKIE))goto failed;
    curl_easy_setopt(l->jar,CURLOPT_COOKIEFILE,"");curl_easy_setopt(l->jar,CURLOPT_SHARE,l->share);
    curl_multi_setopt(l->multi,CURLMOPT_MAX_HOST_CONNECTIONS,6L);curl_multi_setopt(l->multi,CURLMOPT_MAX_TOTAL_CONNECTIONS,32L);
    if(pthread_create(&l->thread,NULL,work,l))goto failed;
    return l;
failed:
    if(l->multi)curl_multi_cleanup(l->multi);
    if(l->jar)curl_easy_cleanup(l->jar);
    if(l->share)curl_share_cleanup(l->share);
    free(l->agent);free(l->languages);free(l);return NULL;
}
void web_loader_destroy(web_loader_t *l){
    if(!l)return;
    pthread_mutex_lock(&l->lock);l->quit=1;pthread_mutex_unlock(&l->lock);curl_multi_wakeup(l->multi);pthread_join(l->thread,NULL);
    while(l->first)cache_drop(l,l->first);
    curl_multi_cleanup(l->multi);curl_easy_cleanup(l->jar);curl_share_cleanup(l->share);free(l->agent);free(l->languages);
    pthread_mutex_destroy(&l->lock);for(int i=0;i<CURL_LOCK_DATA_LAST;i++)pthread_mutex_destroy(&l->shared[i]);
    free(l);
}
web_load_t *web_loader_start(web_loader_t *l,const web_load_request_t *r,web_load_fn fn,void *ctx,void *user){
    entry_t *e=calloc(1,sizeof(*e));if(!e)return NULL;
    e->l=l;e->fn=fn;e->ctx=ctx;e->out.user=user;e->out.url=strdup(r->url);e->method=strdup(r->method?r->method:"GET");e->given=r->headers?strdup(r->headers):NULL;e->referrer=r->referrer?strdup(r->referrer):NULL;e->top=r->top?strdup(r->top):NULL;
    if(r->body){e->data=malloc(r->body_size+1);if(e->data)memcpy(e->data,r->body,r->body_size);e->data_size=r->body_size;}
    e->limit=r->limit?r->limit:64u*1024u*1024u;e->timeout=r->timeout_ms;e->no_cookies=r->no_cookies;e->no_cache=r->no_cache;e->reload=r->reload;e->stream=r->stream;e->manual=r->manual_redirect;
    if(!e->out.url||!e->method||(r->body&&!e->data)){web_load_free(&e->out);return NULL;}
    pthread_mutex_lock(&l->lock);*l->tail=e;l->tail=&e->next;pthread_mutex_unlock(&l->lock);curl_multi_wakeup(l->multi);return &e->out;
}
void web_load_cancel(web_load_t *o){if(!o)return;entry_t *e=(entry_t *)o;__atomic_store_n(&o->cancelled,1,__ATOMIC_RELEASE);curl_multi_wakeup(e->l->multi);}
void web_load_free(web_load_t *o){
    if(!o)return;
    entry_t *e=(entry_t *)o;free(o->url);free(o->headers);free(o->body);free(o->redirect);free(e->method);free(e->given);free(e->referrer);free(e->top);free(e->data);free(e);
}
/* ---- cookies ---- */
static pthread_mutex_t jar_lock=PTHREAD_MUTEX_INITIALIZER;
char *web_loader_cookies(web_loader_t *l,const char *url){
    web_url_parts_t u;if(web_url_split(url,&u))return strdup("");
    size_t n=0;char *o=calloc(1,1);int secure=!strcmp(u.protocol,"https:");struct curl_slist *list=NULL;time_t now=time(NULL);
    pthread_mutex_lock(&jar_lock);curl_easy_getinfo(l->jar,CURLINFO_COOKIELIST,&list);pthread_mutex_unlock(&jar_lock);
    for(struct curl_slist *k=list;k&&o;k=k->next){ /* domain, subdomains, path, secure, expires, name, value */
        if(!strncmp(k->data,"#HttpOnly_",10))continue;
        char *f[7]={0},*p=k->data;for(int i=0;i<7&&p;i++){f[i]=p;if(i<6&&(p=strchr(p,'\t')))*p++=0;}
        if(!f[5])continue;
        const char *d=*f[0]=='.'?f[0]+1:f[0];size_t dn=strlen(d),hn=strlen(u.hostname),pn=strlen(f[2]);
        int host=!strcasecmp(d,u.hostname)||(!strcmp(f[1],"TRUE")&&hn>dn&&u.hostname[hn-dn-1]=='.'&&!strcasecmp(u.hostname+hn-dn,d));long long exp=atoll(f[4]);
        if(!host||(!strcmp(f[3],"TRUE")&&!secure)||(exp&&exp<now)||strncmp(u.pathname,f[2],pn)||(u.pathname[pn]&&u.pathname[pn]!='/'&&f[2][pn?pn-1:0]!='/'))continue;
        const char *v=f[6]?f[6]:"";size_t a=strlen(f[5]),b=strlen(v);char *q=realloc(o,n+a+b+4);if(!q)break;
        o=q;if(n){memcpy(o+n,"; ",2);n+=2;}
        memcpy(o+n,f[5],a);n+=a;o[n++]='=';memcpy(o+n,v,b+1);n+=b;
    }
    curl_slist_free_all(list);web_url_parts_free(&u);return o;
}
void web_loader_set_cookie(web_loader_t *l,const char *url,const char *text){
    web_url_parts_t u;if(strlen(text)>4096||strpbrk(text,"\r\n")||web_url_split(url,&u))return;
    /* libcurl takes a cookie without an address only when its domain and path are written in it. */
    char *low=strdup(text);for(char *p=low;p&&*p;p++)*p=(char)tolower((unsigned char)*p);
    char *d=low?strstr(low,"domain="):NULL,*path=low?strstr(low,"path="):NULL;int bad=!low||strstr(low,"httponly")!=NULL;
    if(d){d+=7;if(*d=='.')d++;size_t n=strcspn(d,"; ");d[n]=0;size_t h=strlen(u.hostname);if(n>h||strcasecmp(u.hostname+h-n,d)||(h>n&&u.hostname[h-n-1]!='.')||!strchr(d,'.'))bad=strcmp(d,u.hostname)!=0;}
    char *dir=strdup(u.pathname),*line=NULL;if(dir){char *s=strrchr(dir,'/');if(s&&s!=dir)*s=0;else strcpy(dir,"/");}
    if(!bad&&dir&&asprintf(&line,"Set-Cookie: %s%s%s%s%s",text,d?"":"; domain=",d?"":u.hostname,path?"":"; path=",path?"":dir)>0){pthread_mutex_lock(&jar_lock);curl_easy_setopt(l->jar,CURLOPT_COOKIELIST,line);pthread_mutex_unlock(&jar_lock);free(line);}
    free(dir);free(low);web_url_parts_free(&u);
}
/* ---- WebSockets ---- */
struct web_socket { pthread_t thread; pthread_mutex_t lock; web_loader_t *l; char *url,*origin,*protocols; web_socket_fn fn; void *ctx; struct out { struct out *next; size_t size; int kind; uint8_t data[]; } *first,**last; int stop,closing,code,cookies; };
static int socket_progress(void *ctx,curl_off_t a,curl_off_t b,curl_off_t c,curl_off_t d){(void)a;(void)b;(void)c;(void)d;return __atomic_load_n(&((web_socket_t *)ctx)->stop,__ATOMIC_ACQUIRE);} /* ends a connection that is still being made */
static size_t socket_header(char *p,size_t a,size_t b,void *ctx){char *o=ctx;size_t n=a*b;if(n>23&&!strncasecmp(p,"sec-websocket-protocol:",23)){const char *v=p+23;size_t k=n-23;while(k&&*v==' '){v++;k--;}while(k&&(unsigned char)v[k-1]<=' ')k--;if(k<100){memcpy(o,v,k);o[k]=0;}}return n;}
static void *socket_work(void *p){
    web_socket_t *s=p;CURL *c=curl_easy_init();struct curl_slist *h=NULL;char b[2048],chosen[100]="";int last=WEB_SOCKET_FAILED,code=1006;uint8_t *msg=NULL;size_t used=0,cap=0;int binary=0;
    if(!c)goto out;
    snprintf(b,sizeof(b),"Origin: %.1000s",s->origin);h=curl_slist_append(h,b);if(s->protocols&&*s->protocols){snprintf(b,sizeof(b),"Sec-WebSocket-Protocol: %.1000s",s->protocols);h=curl_slist_append(h,b);}
    curl_easy_setopt(c,CURLOPT_URL,s->url);curl_easy_setopt(c,CURLOPT_CONNECT_ONLY,2L);curl_easy_setopt(c,CURLOPT_NOSIGNAL,1L);curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT_MS,15000L);curl_easy_setopt(c,CURLOPT_USERAGENT,s->l->agent);curl_easy_setopt(c,CURLOPT_HTTPHEADER,h);if(s->cookies)curl_easy_setopt(c,CURLOPT_SHARE,s->l->share);curl_easy_setopt(c,CURLOPT_NOPROGRESS,0L);curl_easy_setopt(c,CURLOPT_XFERINFOFUNCTION,socket_progress);curl_easy_setopt(c,CURLOPT_XFERINFODATA,s);curl_easy_setopt(c,CURLOPT_HEADERFUNCTION,socket_header);curl_easy_setopt(c,CURLOPT_HEADERDATA,chosen);
    if(curl_easy_perform(c))goto out;
    s->fn(s->ctx,WEB_SOCKET_OPEN,chosen,strlen(chosen),0);int sent_close=0;
    for(;;){
        pthread_mutex_lock(&s->lock);struct out *o=s->first;if(o){s->first=o->next;if(!s->first)s->last=&s->first;}int stop=s->stop;pthread_mutex_unlock(&s->lock);
        if(stop)break;
        if(o){
            size_t at=0;CURLcode r=CURLE_OK;
            do{size_t n=0;r=curl_ws_send(c,o->data+at,o->size-at,&n,0,(unsigned)o->kind);at+=n;if(r==CURLE_AGAIN){struct timespec t={0,5000000};nanosleep(&t,NULL);}}while((r==CURLE_OK||r==CURLE_AGAIN)&&at<o->size&&!s->stop);
            if(o->kind==CURLWS_CLOSE)sent_close=1;
            free(o);if(r&&r!=CURLE_AGAIN)break;
            continue;
        }
        size_t n=0;const struct curl_ws_frame *f=NULL;CURLcode r=curl_ws_recv(c,b,sizeof(b),&n,&f);
        if(r==CURLE_AGAIN){curl_socket_t fd;if(curl_easy_getinfo(c,CURLINFO_ACTIVESOCKET,&fd)||fd==CURL_SOCKET_BAD)break;struct curl_waitfd w={fd,CURL_WAIT_POLLIN,0};CURLM *m=curl_multi_init();if(!m)break;curl_multi_poll(m,&w,1,20,NULL);curl_multi_cleanup(m);continue;}
        if(r||!f)break;
        if(f->flags&CURLWS_CLOSE){code=n>=2?((uint8_t)b[0]<<8|(uint8_t)b[1]):1005;last=WEB_SOCKET_CLOSED;if(!sent_close){size_t z;curl_ws_send(c,b,n<2?0:2,&z,0,CURLWS_CLOSE);}used=0;if(n>2){msg=realloc(msg,n);if(msg){memcpy(msg,b+2,n-2);used=n-2;}}break;}
        if(f->flags&(CURLWS_PING|CURLWS_PONG))continue;
        if(f->flags&CURLWS_BINARY)binary=1;else if(f->flags&CURLWS_TEXT)binary=0;
        if(used+n+1>cap){size_t k=cap?cap:4096;while(k<used+n+1)k*=2;uint8_t *q=k>64u<<20?NULL:realloc(msg,k);if(!q)break;msg=q;cap=k;}
        memcpy(msg+used,b,n);used+=n;
        if(!f->bytesleft&&!(f->flags&CURLWS_CONT)){msg[used]=0;s->fn(s->ctx,binary?WEB_SOCKET_BINARY:WEB_SOCKET_TEXT,msg,used,0);used=0;}
    }
    if(sent_close&&last==WEB_SOCKET_FAILED){last=WEB_SOCKET_CLOSED;code=s->code;}
out:
    s->fn(s->ctx,last,msg&&last==WEB_SOCKET_CLOSED?msg:(const void *)"",last==WEB_SOCKET_CLOSED&&msg?used:0,code);free(msg);if(c)curl_easy_cleanup(c);curl_slist_free_all(h);return NULL;
}
web_socket_t *web_socket_open(web_loader_t *l,const char *url,const char *origin,const char *protocols,int cookies,web_socket_fn fn,void *ctx){
    web_socket_t *s=calloc(1,sizeof(*s));if(!s)return NULL;
    pthread_mutex_init(&s->lock,NULL);s->l=l;s->url=strdup(url);s->origin=strdup(origin);s->protocols=protocols?strdup(protocols):NULL;s->fn=fn;s->ctx=ctx;s->cookies=cookies;s->last=&s->first;
    if(!s->url||!s->origin||pthread_create(&s->thread,NULL,socket_work,s)){free(s->url);free(s->origin);free(s->protocols);free(s);return NULL;}
    return s;
}
static int queue_frame(web_socket_t *s,const void *d,size_t n,int kind){
    struct out *o=malloc(sizeof(*o)+n);if(!o)return -1;
    o->next=NULL;o->size=n;o->kind=kind;if(n)memcpy(o->data,d,n);
    pthread_mutex_lock(&s->lock);if(s->closing){pthread_mutex_unlock(&s->lock);free(o);return -1;}if(kind==CURLWS_CLOSE)s->closing=1;*s->last=o;s->last=&o->next;pthread_mutex_unlock(&s->lock);return 0;
}
int web_socket_send(web_socket_t *s,const void *d,size_t n,int binary){return queue_frame(s,d,n,binary?CURLWS_BINARY:CURLWS_TEXT);}
void web_socket_close(web_socket_t *s,int code,const char *reason){uint8_t b[126];size_t n=reason?strlen(reason):0;if(n>123)n=123;s->code=code?code:1005;b[0]=(uint8_t)(s->code>>8);b[1]=(uint8_t)s->code;if(n)memcpy(b+2,reason,n);queue_frame(s,b,code?n+2:0,CURLWS_CLOSE);}
void web_socket_free(web_socket_t *s){
    if(!s)return;
    pthread_mutex_lock(&s->lock);__atomic_store_n(&s->stop,1,__ATOMIC_RELEASE);pthread_mutex_unlock(&s->lock);pthread_join(s->thread,NULL);
    for(struct out *o=s->first,*n;o;o=n){n=o->next;free(o);}
    pthread_mutex_destroy(&s->lock);free(s->url);free(s->origin);free(s->protocols);free(s);
}
