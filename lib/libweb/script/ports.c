/* What scripts of different threads say to each other: ports (the ends of a
 * MessageChannel, a BroadcastChannel) and the life of workers. Values are
 * packed by js/net.js. Interface: core.h.
 *
 * A worker is a view without a picture: a thread with a page whose window
 * became the scope of a worker (js/worker.js). */
#include "core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define FN(name) static WEB_FN(name)
typedef struct word { struct word *next; size_t size; int text; uint8_t data[]; } word_t; /* text: from C, not a packed value */
/* script NULL: on the way to another thread; channel: of a BroadcastChannel, which has no other end */
struct web_port { struct web_port *next; uint32_t id,other; char *channel; web_script_t *script; web_view_t *view; word_t *first,**last; };
struct web_worker { struct web_worker *next; web_view_t *view; web_engine_t *engine; uint32_t id,port; int refs; char *key; }; /* key: of a SharedWorker, those are in the list of the engine */
typedef struct web_client { struct web_client *next; struct web_worker *worker; uint32_t id; } client_t;
typedef struct { web_engine_t *e; uint32_t id; } call_t;
static uint32_t last_id;
static uint32_t new_id(void){return __atomic_add_fetch(&last_id,1,__ATOMIC_RELAXED);}

/* ---- values as bytes: numbers, text, lists and ArrayBuffers ---- */
uint8_t *web_value_write(JSContext *c,JSValueConst v,size_t *n){uint8_t *b=JS_WriteObject(c,n,v,0),*o=b?malloc(*n+1):NULL;if(o)memcpy(o,b,*n);js_free(c,b);return o;}
JSValue web_value_read(JSContext *c,const uint8_t *b,size_t n){return JS_ReadObject(c,b,n,0);}

/* ---- ports: all of them are in the engine, under port_lock ---- */
static struct web_port *port_of(web_engine_t *e,uint32_t id){for(struct web_port *k=e->ports;k;k=k->next)if(k->id==id)return k;return NULL;}
static struct web_port *port_new(web_engine_t *e,uint32_t id,uint32_t other){struct web_port *k=calloc(1,sizeof(*k));if(k){k->id=id;k->other=other;k->last=&k->first;k->next=e->ports;e->ports=k;}return k;}
static void port_free(struct web_port *k){while(k->first){word_t *w=k->first;k->first=w->next;free(w);}free(k->channel);free(k);}
static void port_drop(web_engine_t *e,struct web_port *k){for(struct web_port **at=&e->ports;*at;at=&(*at)->next)if(*at==k){*at=k->next;break;}port_free(k);}
static void arrived(void *x){
    call_t *q=x;web_engine_t *e=q->e;pthread_mutex_lock(&e->port_lock);struct web_port *k=port_of(e,q->id);web_script_t *s=k?k->script:NULL;word_t *l=NULL;
    if(s&&!s->page->closing&&pthread_equal(web_view_thread(k->view),pthread_self())){l=k->first;k->first=NULL;k->last=&k->first;}
    pthread_mutex_unlock(&e->port_lock);
    for(word_t *w=l,*n;w;w=n){
        n=w->next;pthread_mutex_lock(&e->port_lock);k=port_of(e,q->id);int here=k&&k->script==s;pthread_mutex_unlock(&e->port_lock); /* a message may close or send away the port */
        if(here){web_script_enter(s);JSValue a[2]={JS_NewUint32(s->ctx,q->id),w->text?JS_NewStringLen(s->ctx,(char *)w->data,w->size):web_value_read(s->ctx,w->data,w->size)};if(JS_IsException(a[1])){web_report(s);web_script_leave(s);}else{JS_FreeValue(s->ctx,web_call_hook(s,HOOK_port,2,a));web_reactions(s);web_script_leave(s);}}
        free(w);
    }
    free(q);
}
static void wake(web_engine_t *e,struct web_port *k){call_t *q=k->view?malloc(sizeof(*q)):NULL;if(!q)return;*q=(call_t){e,k->id};web_view_post(k->view,arrived,q);}
static void put(web_engine_t *e,struct web_port *k,const void *b,size_t n,int text){word_t *w=malloc(sizeof(*w)+n);if(!w)return;w->next=NULL;w->size=n;w->text=text;memcpy(w->data,b,n);int first=!k->first;*k->last=w;k->last=&w->next;if(first)wake(e,k);}
static void port_post(web_engine_t *e,uint32_t from,const uint8_t *b,size_t n){
    pthread_mutex_lock(&e->port_lock);struct web_port *k=port_of(e,from);
    if(k&&k->channel){for(struct web_port *o=e->ports;o;o=o->next)if(o!=k&&o->channel&&!strcmp(o->channel,k->channel))put(e,o,b,n,0);}
    else if(k&&(k=port_of(e,k->other)))put(e,k,b,n,0);
    pthread_mutex_unlock(&e->port_lock);
}
/* For other files: a port that only C writes to. */
uint32_t web_port_make(web_script_t *s){web_engine_t *e=s->page->engine;uint32_t id=new_id();pthread_mutex_lock(&e->port_lock);struct web_port *k=port_new(e,id,0);if(k){k->script=s;k->view=s->page->view;}pthread_mutex_unlock(&e->port_lock);return id;}
void web_port_tell(web_engine_t *e,uint32_t id,const char *t){pthread_mutex_lock(&e->port_lock);struct web_port *k=port_of(e,id);if(k)put(e,k,t,strlen(t),1);pthread_mutex_unlock(&e->port_lock);}
void web_port_end(web_engine_t *e,uint32_t id){pthread_mutex_lock(&e->port_lock);struct web_port *k=port_of(e,id);if(k)port_drop(e,k);pthread_mutex_unlock(&e->port_lock);}
#define ID(i) ({uint32_t id_=0;JS_ToUint32(c,&id_,ARG(i));id_;})
FN(port_pair){WEB_SCRIPT(c);web_engine_t *e=p->engine;uint32_t x=new_id(),y=new_id();pthread_mutex_lock(&e->port_lock);port_new(e,x,y);port_new(e,y,x);pthread_mutex_unlock(&e->port_lock);JSValue r=JS_NewArray(c);JS_SetPropertyUint32(c,r,0,JS_NewUint32(c,x));JS_SetPropertyUint32(c,r,1,JS_NewUint32(c,y));return r;}
FN(port_take){WEB_SCRIPT(c);web_engine_t *e=p->engine;uint32_t id=ID(0);pthread_mutex_lock(&e->port_lock);struct web_port *k=port_of(e,id);if(k&&!k->script){k->script=s;k->view=p->view;if(k->first)wake(e,k);}pthread_mutex_unlock(&e->port_lock);return JS_UNDEFINED;} /* its messages come to this page from now on */
FN(port_give){WEB_SCRIPT(c);web_engine_t *e=p->engine;uint32_t id=ID(0);pthread_mutex_lock(&e->port_lock);struct web_port *k=port_of(e,id);if(k&&(!k->script||k->script==s)){k->script=NULL;k->view=NULL;}pthread_mutex_unlock(&e->port_lock);return JS_UNDEFINED;}
FN(port_send){WEB_SCRIPT(c);size_t k;uint8_t *b=web_value_write(c,ARG(1),&k);if(!b)return JS_EXCEPTION;port_post(p->engine,ID(0),b,k);free(b);return JS_UNDEFINED;}
FN(port_close){WEB_SCRIPT(c);web_engine_t *e=p->engine;uint32_t id=ID(0);pthread_mutex_lock(&e->port_lock);struct web_port *k=port_of(e,id);if(k)port_drop(e,k);pthread_mutex_unlock(&e->port_lock);return JS_UNDEFINED;}
FN(channel){ /* (name) -> a port that reaches all channels with this name of the same origin */
    WEB_SCRIPT(c);web_engine_t *e=p->engine;char *name=web_js_dup(c,ARG(0)),*o=web_page_origin(p),*key=NULL;if(!name||!o||asprintf(&key,"%s %u\n%s",o,strcmp(o,"null")?0:p->serial,name)<0)key=NULL;
    uint32_t id=new_id();pthread_mutex_lock(&e->port_lock);struct web_port *k=key?port_new(e,id,0):NULL;if(k){k->channel=key;k->script=s;k->view=p->view;}pthread_mutex_unlock(&e->port_lock);if(!k)free(key);
    free(name);free(o);return JS_NewUint32(c,k?id:0);
}

/* ---- workers ---- */
typedef struct { web_view_t *view; web_page_t *page; char *url,*referrer,*name,*origin; int module,shared; uint32_t port; web_csp_t csp; } start_t;
static void start_free(start_t *k){free(k->url);free(k->referrer);free(k->origin);web_csp_free(&k->csp);free(k);}
static void say(web_script_t *s,const char *what,const char *text){web_event_named(s->page,NULL,what,text,NULL,NULL);}
static void main_done(void *ctx,int ok){web_page_t *p=ctx;if(!ok)say(p->script,"-failed","The module of the worker failed");say(p->script,"-started",NULL);}
static void main_run(void *ctx){web_page_t *p=ctx;if(web_page_alive(p))web_module_run(p->script,p->worker->module,main_done,p);}
static void main_ready(void *ctx,int ok){web_page_t *p=ctx;if(ok)web_view_post(p->view,main_run,p);else main_done(p,0);} /* later: the module may be known only then */
static void begin(start_t *k,web_page_t *p,const char *text,size_t size,const char *headers,int status){
    web_page_open(p,"",0,"text/html;charset=utf-8",headers,status);web_script_t *s=p->script;if(!s)return;
    if(!text){say(s,"-failed","The script of the worker can't be loaded");return;}
    size_t n=0;char *t=web_decode_text(text,size,"text/javascript;charset=utf-8",NULL,&n);
    if(k->module){if(!(p->worker->module=web_module_load(s,NULL,p->url,t?t:"",n,main_ready,p)))main_done(p,0);free(t);return;}
    web_script_run(s,NULL,t?t:"",n,p->url);free(t);say(s,"-started",NULL);
}
static void loaded(void *ctx,web_fetch_t *f,int event){
    start_t *k=ctx;web_page_t *p=f->page;if(event!=WEB_LOAD_DONE)return;
    char *type=web_fetch_header(f,"content-type");int ok=f->status>=200&&f->status<300&&!(type&&!strncasecmp(type,"text/html",9));free(type);
    if(!web_url_is(p->url,"blob")&&!web_url_is(p->url,"data")&&f->url){free(p->url);p->url=strdup(f->url);}
    begin(k,p,ok?f->body:NULL,f->size,f->headers,f->status);start_free(k);
}
static void start(void *ctx){
    start_t *k=ctx;web_page_t *p=web_page_create(k->view,NULL,NULL,k->url,k->referrer);if(!p){start_free(k);return;}
    p->worker=calloc(1,sizeof(*p->worker));if(!p->worker){web_page_free(p);start_free(k);return;}
    *p->worker=(struct web_worker_scope){.shared=k->shared,.port=k->port,.name=k->name,.origin=k->origin};k->name=k->origin=NULL;p->scripts=1;p->csp=k->csp;k->csp=(web_csp_t){0};web_view_next(k->view,p);
    web_load_request_t r={.url=k->url,.referrer=k->referrer};if(!web_page_fetch(p,&r,WEB_FOR_SCRIPT,loaded,k)){begin(k,p,NULL,0,NULL,0);start_free(k);}
}
void web_worker_scope_free(struct web_worker_scope *w){if(!w)return;free(w->name);free(w->origin);free(w);}
FN(worker){ /* (url, module, name, port, shared) -> number, 0: not allowed */
    WEB_SCRIPT(c);web_engine_t *e=p->engine;char *url=web_js_dup(c,ARG(0)),*name=web_js_dup(c,ARG(2)),*o=web_page_origin(p),*key=NULL;int shared=JS_ToBool(c,ARG(4))>0;uint32_t port=ID(3);client_t *k=NULL;struct web_worker *w=NULL;
    web_csp_ask_t ask={.url=url};if(!url||!name||!o||p->closing||!web_csp_allow(&p->csp,CSP_WORKER,p->url,&ask)||(shared&&asprintf(&key,"%s\n%s\n%s",o,url,name)<0))goto out;
    if(!(k=calloc(1,sizeof(*k))))goto out;
    if(shared){pthread_mutex_lock(&e->port_lock);for(w=e->shared;w&&strcmp(w->key,key);)w=w->next;if(w)w->refs++;pthread_mutex_unlock(&e->port_lock);}
    if(!w){
        start_t *b=calloc(1,sizeof(*b));w=calloc(1,sizeof(*w));web_view_t *v=b&&w?web_view_create(e,NULL,NULL):NULL;if(!v){free(b);free(w);free(k);k=NULL;goto out;}
        *w=(struct web_worker){.view=v,.engine=e,.id=new_id(),.refs=1};uint32_t control=port;
        if(shared){w->port=new_id();control=new_id();pthread_mutex_lock(&e->port_lock);port_new(e,w->port,control);port_new(e,control,w->port);w->key=key;key=NULL;w->next=e->shared;e->shared=w;pthread_mutex_unlock(&e->port_lock);}
        *b=(start_t){.view=v,.url=url,.referrer=strdup(p->url),.name=name,.origin=o,.module=JS_ToBool(c,ARG(1))>0,.shared=shared,.port=control};url=name=o=NULL;
        if(web_url_is(b->url,"blob")||web_url_is(b->url,"data")){if(p->csp.text)web_csp_add(&b->csp,p->csp.text,p->csp.length);if(web_url_is(b->url,"data")){free(b->origin);b->origin=strdup("null");}}
        web_view_post(v,start,b);
    }
    k->worker=w;k->id=w->id;k->next=s->workers;s->workers=k;
    if(shared){JSValue l=JS_NewArray(c);JS_SetPropertyUint32(c,l,0,JS_NewInt32(c,3));JS_SetPropertyUint32(c,l,1,JS_NewUint32(c,port));size_t n;uint8_t *b=web_value_write(c,l,&n);JS_FreeValue(c,l);if(b)port_post(e,w->port,b,n);free(b);}
out:
    free(url);free(name);free(o);free(key);return JS_NewUint32(c,k?k->id:0);
}
static void worker_leave(struct web_worker *w){
    web_engine_t *e=w->engine;int last;pthread_mutex_lock(&e->port_lock);last=!--w->refs;
    if(last&&w->key)for(struct web_worker **at=&e->shared;*at;at=&(*at)->next)if(*at==w){*at=w->next;break;}
    pthread_mutex_unlock(&e->port_lock);if(!last)return;
    web_view_destroy(w->view);free(w->key);free(w);
}
FN(worker_end){WEB_SCRIPT(c);uint32_t id=ID(0);for(client_t **at=&s->workers;*at;at=&(*at)->next)if((*at)->id==id){client_t *k=*at;*at=k->next;worker_leave(k->worker);free(k);break;}return JS_UNDEFINED;}
void web_ports_free(web_script_t *s){ /* of a page that goes away */
    web_engine_t *e=s->page->engine;pthread_mutex_lock(&e->port_lock);
    for(struct web_port **at=&e->ports;*at;)if((*at)->script==s){struct web_port *k=*at;*at=k->next;port_free(k);}else at=&(*at)->next;
    pthread_mutex_unlock(&e->port_lock);
    while(s->workers){client_t *k=s->workers;s->workers=k->next;worker_leave(k->worker);free(k);}
}
void web_ports_end(web_engine_t *e){while(e->ports){struct web_port *k=e->ports;e->ports=k->next;port_free(k);}}
FN(run){WEB_SCRIPT(c);size_t k;const char *t=web_str(c,ARG(0),&k);char *u=web_js_dup(c,ARG(1));JSValue r=t&&u?JS_Eval(c,t,k,u,JS_EVAL_TYPE_GLOBAL):JS_EXCEPTION;JS_FreeCString(c,t);free(u);return r;} /* (text, address): importScripts() */
FN(local){WEB_SCRIPT(c);char *u=web_js_dup(c,ARG(0)),*type=NULL,*b=NULL;size_t k=0;if(u&&web_url_is(u,"blob"))b=web_script_blob(p,u,&k,&type);else if(u&&web_url_is(u,"data"))b=web_data_url(u,&k,&type);JSValue r=b?web_buffer(c,b,k):JS_NULL;free(b);free(type);free(u);return r;} /* the bytes of a blob: or data: address */
FN(scope_close){WEB_SCRIPT(c);p->closing=1;while(s->timer_count){web_timer_t *t=&s->timers[--s->timer_count];JS_FreeValue(c,t->fn);JS_FreeValue(c,t->args);}return JS_UNDEFINED;}
FN(scope){WEB_SCRIPT(c);if(!p->worker)return JS_NULL;JSValue r=JS_NewArray(c);JS_SetPropertyUint32(c,r,0,JS_NewBool(c,p->worker->shared));JS_SetPropertyUint32(c,r,1,JS_NewString(c,p->worker->name));JS_SetPropertyUint32(c,r,2,JS_NewUint32(c,p->worker->port));return r;}
static const JSCFunctionListEntry own[]={JS_CFUNC_DEF("portPair",0,port_pair),JS_CFUNC_DEF("portTake",1,port_take),JS_CFUNC_DEF("portGive",1,port_give),JS_CFUNC_DEF("portSend",2,port_send),JS_CFUNC_DEF("portClose",1,port_close),JS_CFUNC_DEF("channel",1,channel),JS_CFUNC_DEF("worker",5,worker),JS_CFUNC_DEF("workerEnd",1,worker_end),JS_CFUNC_DEF("run",2,run),JS_CFUNC_DEF("scope",0,scope),JS_CFUNC_DEF("scopeClose",0,scope_close),JS_CFUNC_DEF("local",1,local)};
void web_add_ports(JSContext *c,JSValue to){WEB_LIST(c,to,own);}
