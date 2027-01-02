/* Requests and WebSockets of scripts. fetch(), XMLHttpRequest, EventSource
 * and the preflight of CORS are js/net.js over this. Interface: core.h. */
#include "core.h"
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FN(name) static WEB_FN(name)
typedef struct web_call { struct web_call *next; web_script_t *s; uint32_t id; web_fetch_t *fetch; JSValue fn; int credentials,open; } web_call_t; /* open: no-cors, the script gets no content */
static uint32_t last_id;
static void tell(web_call_t *q,int n,JSValue *a){web_script_t *s=q->s;JSContext *c=s->ctx;JSValue f=JS_DupValue(c,q->fn);web_script_enter(s);JSValue r=JS_Call(c,f,JS_UNDEFINED,n,a);if(JS_IsException(r))web_report(s);JS_FreeValue(c,r);JS_FreeValue(c,f);for(int i=0;i<n;i++)JS_FreeValue(c,a[i]);web_reactions(s);web_script_leave(s);}
static void call_free(web_call_t *q){web_script_t *s=q->s;for(web_call_t **at=&s->calls;*at;at=&(*at)->next)if(*at==q){*at=q->next;break;}s->busy--;JS_FreeValue(s->ctx,q->fn);free(q);}
/* To the script: (0, status, headers, address, may be read), (1, bytes), (2, error or null) */
static void came(void *x,web_fetch_t *f,int event){
    web_call_t *q=x;JSContext *c=q->s->ctx;web_page_t *p=q->s->page;
    if(event==WEB_LOAD_HEAD){int ok=f->status&&web_page_cors(p,f,q->credentials);JSValue a[5]={JS_NewInt32(c,0),JS_NewInt32(c,f->status),JS_NewString(c,f->headers?f->headers:""),JS_NewString(c,f->url?f->url:""),JS_NewBool(c,ok)};tell(q,5,a);return;}
    if(f->size&&(event==WEB_LOAD_DATA||!f->load)){JSValue a[2]={JS_NewInt32(c,1),web_buffer(c,f->body,f->size)};tell(q,2,a);} /* what didn't come from the network is there at once */
    if(event!=WEB_LOAD_DONE)return;
    JSValue a[2]={JS_NewInt32(c,2),f->status&&!f->error[0]?JS_NULL:JS_NewString(c,f->error[0]?f->error:"The request failed")};q->fetch=NULL;tell(q,2,a);call_free(q);
}
FN(fetch_start){ /* (url, method, headers, body or null, credentials -1 0 1, flags 1 reload 2 no cache 4 redirects are answers 8 no Referer, milliseconds, callback) -> number, 0: not allowed */
    WEB_SCRIPT(c);char *url=web_js_dup(c,ARG(0)),*method=web_js_dup(c,ARG(1)),*headers=web_js_dup(c,ARG(2));int32_t cred=0,flags=0,ms=0;JS_ToInt32(c,&cred,ARG(4));JS_ToInt32(c,&flags,ARG(5));JS_ToInt32(c,&ms,ARG(6));
    size_t z=0;uint8_t *b=JS_IsObject(ARG(3))?web_bytes(c,a[3],&z):NULL;web_call_t *q=NULL;uint32_t id=0;
    if(url&&method&&headers&&!p->closing&&web_page_may(p,WEB_FOR_FETCH,url,NULL)&&(q=calloc(1,sizeof(*q)))){
        q->s=s;q->id=id=__atomic_add_fetch(&last_id,1,__ATOMIC_RELAXED);q->fn=JS_DupValue(c,ARG(7));q->credentials=cred;q->next=s->calls;s->calls=q;s->busy++;
        web_load_request_t r={.url=url,.method=method,.headers=headers,.body=b,.body_size=z,.timeout_ms=ms,.reload=flags&1,.no_cache=(flags&2)!=0,.stream=1,.manual_redirect=(flags&4)!=0,.referrer=flags&8?"":NULL};
        q->fetch=web_page_fetch_cors(p,&r,WEB_FOR_FETCH,came,q,cred);if(!q->fetch){call_free(q);id=0;}
    }
    free(url);free(method);free(headers);return JS_NewUint32(c,id);
}
FN(fetch_stop){WEB_SCRIPT(c);uint32_t id=0;JS_ToUint32(c,&id,ARG(0));for(web_call_t *q=s->calls;q;q=q->next)if(q->id==id){web_fetch_t *f=q->fetch;q->fetch=NULL;web_fetch_cancel(f);call_free(q);break;}return JS_UNDEFINED;}
static void beacon_done(void *ctx,web_load_t *l,int event){(void)ctx;if(event==WEB_LOAD_DONE)web_load_free(l);}
FN(beacon){ /* (url, headers, bytes): goes on when the page is gone */
    WEB_SCRIPT(c);char *url=web_js_dup(c,ARG(0)),*given=web_js_dup(c,ARG(1)),*o=web_page_origin(p),*h=NULL;size_t z=0;uint8_t *b=JS_IsObject(ARG(2))?web_bytes(c,a[2],&z):NULL;int ok=0;
    if(url&&given&&o&&web_page_may(p,WEB_FOR_FETCH,url,NULL)&&asprintf(&h,"%sOrigin: %s\n",given,o)>0){web_page_t *top=p;while(top->up)top=top->up;web_load_request_t r={.url=url,.method="POST",.headers=h,.body=b,.body_size=z,.top=top->url,.referrer=p->url,.limit=1u<<20};ok=web_loader_start(p->engine->loader,&r,beacon_done,NULL,NULL)!=NULL;}
    free(url);free(given);free(o);free(h);return JS_NewBool(c,ok);
}
/* ---- WebSocket: what its thread says comes as a task ---- */
typedef struct web_wire { struct web_wire *next; web_script_t *s; web_view_t *view; web_socket_t *socket; uint32_t id; int refs; JSValue fn; } web_wire_t; /* refs: the script and the tasks on the way */
typedef struct { web_wire_t *w; int event,code; size_t size; char data[]; } word_t;
static void wire_drop(web_wire_t *w){if(!__atomic_sub_fetch(&w->refs,1,__ATOMIC_ACQ_REL))free(w);}
static void wire_end(web_wire_t *w){web_script_t *s=w->s;for(web_wire_t **at=&s->wires;*at;at=&(*at)->next)if(*at==w){*at=w->next;break;}w->s=NULL;web_socket_free(w->socket);w->socket=NULL;JS_FreeValue(s->ctx,w->fn);wire_drop(w);}
static void spoke(void *x){
    word_t *o=x;web_wire_t *w=o->w;web_script_t *s=w->s;
    if(s){
        JSContext *c=s->ctx;int last=o->event==WEB_SOCKET_CLOSED||o->event==WEB_SOCKET_FAILED;JSValue f=JS_DupValue(c,w->fn),a[3]={JS_NewInt32(c,o->event),o->event==WEB_SOCKET_BINARY?web_buffer(c,o->data,o->size):JS_NewStringLen(c,o->data,o->size),JS_NewInt32(c,o->code)};if(last)wire_end(w);
        web_script_enter(s);JSValue r=JS_Call(c,f,JS_UNDEFINED,3,a);if(JS_IsException(r))web_report(s);JS_FreeValue(c,r);JS_FreeValue(c,f);for(int i=0;i<3;i++)JS_FreeValue(c,a[i]);web_reactions(s);web_script_leave(s);
    }
    wire_drop(w);free(o);
}
static void heard(void *x,int event,const void *data,size_t size,int code){ /* on the thread of the socket */
    web_wire_t *w=x;word_t *o;while(!(o=malloc(sizeof(*o)+size+1)))sched_yield();
    *o=(word_t){w,event,code,size};if(size)memcpy(o->data,data,size);
    o->data[size]=0;__atomic_add_fetch(&w->refs,1,__ATOMIC_ACQ_REL);web_view_post(w->view,spoke,o);
}
FN(socket_open){ /* (url, protocols, callback) -> number, 0: not allowed. The callback: (event, text or bytes, code) */
    WEB_SCRIPT(c);char *url=web_js_dup(c,ARG(0)),*protocols=web_js_dup(c,ARG(1)),*o=web_page_origin(p),*http=NULL;web_wire_t *w=NULL;uint32_t id=0;
    if(url&&protocols&&o&&asprintf(&http,"http%s",url+2)>0&&web_page_may(p,WEB_FOR_FETCH,url,NULL)&&(w=calloc(1,sizeof(*w)))){
        web_page_t *top=p;while(top->up)top=top->up;
        w->s=s;w->view=p->view;w->refs=1;w->id=id=__atomic_add_fetch(&last_id,1,__ATOMIC_RELAXED);w->fn=JS_DupValue(c,ARG(2));w->next=s->wires;s->wires=w;
        w->socket=web_socket_open(p->engine->loader,url,o,protocols,web_url_same_site(top->url,http),heard,w);if(!w->socket){wire_end(w);id=0;}
    }
    free(url);free(protocols);free(o);free(http);return JS_NewUint32(c,id);
}
static web_wire_t *wire_of(JSContext *c,web_script_t *s,JSValueConst v){uint32_t id=0;JS_ToUint32(c,&id,v);for(web_wire_t *w=s->wires;w;w=w->next)if(w->id==id)return w;return NULL;}
FN(socket_send){WEB_SCRIPT(c);web_wire_t *w=wire_of(c,s,ARG(0));if(!w)return JS_FALSE;size_t k;if(JS_IsString(ARG(1))){const char *t=web_str(c,a[1],&k);int bad=!t||web_socket_send(w->socket,t,k,0);JS_FreeCString(c,t);return JS_NewBool(c,!bad);}uint8_t *b=web_bytes(c,ARG(1),&k);return JS_NewBool(c,b&&!web_socket_send(w->socket,b,k,1));}
FN(socket_close){WEB_SCRIPT(c);web_wire_t *w=wire_of(c,s,ARG(0));int32_t code=0;JS_ToInt32(c,&code,ARG(1));char *t=web_js_dup(c,ARG(2));if(w)web_socket_close(w->socket,code,t);free(t);return JS_UNDEFINED;}
void web_net_free(web_script_t *s){
    while(s->calls){web_call_t *q=s->calls;web_fetch_t *f=q->fetch;q->fetch=NULL;web_fetch_cancel(f);call_free(q);}
    while(s->wires)wire_end(s->wires);
}
/* ---- XMLHttpRequest that waits ---- */
typedef struct { pthread_mutex_t lock; pthread_cond_t done; int over; } wait_t;
static void waited(void *x,web_load_t *l,int event){(void)l;wait_t *w=x;if(event!=WEB_LOAD_DONE)return;pthread_mutex_lock(&w->lock);w->over=1;pthread_cond_signal(&w->done);pthread_mutex_unlock(&w->lock);}
FN(fetch_wait){ /* (url, method, headers, body or null, credentials, milliseconds, for importScripts()) -> [status, headers, address, bytes, may be read], null: not allowed */
    WEB_SCRIPT(c);char *url=web_js_dup(c,ARG(0)),*method=web_js_dup(c,ARG(1)),*headers=web_js_dup(c,ARG(2)),*o=web_page_origin(p),*h=NULL;int32_t cred=0,ms=0;JS_ToInt32(c,&cred,ARG(4));JS_ToInt32(c,&ms,ARG(5));size_t z=0;uint8_t *b=JS_IsObject(ARG(3))?web_bytes(c,a[3],&z):NULL;JSValue r=JS_NULL;
    if(!url||!method||!headers||!o||strncmp(url,"http",4)||!web_page_may(p,JS_ToBool(c,ARG(6))>0?WEB_FOR_SCRIPT:WEB_FOR_FETCH,url,NULL))goto out;
    int same=web_page_same_origin(p,url);web_page_t *top=p;while(top->up)top=top->up;
    if(asprintf(&h,"%s%s%s%s",headers,same?"":"Origin: ",same?"":o,same?"":"\n")<0){h=NULL;goto out;}
    wait_t w={.over=0};pthread_mutex_init(&w.lock,NULL);pthread_cond_init(&w.done,NULL);
    web_load_request_t q={.url=url,.method=method,.headers=h,.body=b,.body_size=z,.top=top->url,.referrer=p->url,.timeout_ms=ms>0?ms:30000,.no_cookies=!same&&cred<1};web_load_t *l=web_loader_start(p->engine->loader,&q,waited,&w,NULL);
    if(l){
        pthread_mutex_lock(&w.lock);int gone=0;while(!w.over){struct timespec t;clock_gettime(CLOCK_REALTIME,&t);if((t.tv_nsec+=100000000)>999999999){t.tv_nsec-=1000000000;t.tv_sec++;}pthread_cond_timedwait(&w.done,&w.lock,&t);if(!w.over&&!gone&&web_view_stopping(p->view)){gone=1;pthread_mutex_unlock(&w.lock);web_load_cancel(l);pthread_mutex_lock(&w.lock);}}pthread_mutex_unlock(&w.lock);
        web_fetch_t f={.page=p,.status=l->status,.url=l->url,.headers=l->headers};int ok=l->status&&web_page_cors(p,&f,cred);
        r=JS_NewArray(c);JS_SetPropertyUint32(c,r,0,JS_NewInt32(c,l->status));JS_SetPropertyUint32(c,r,1,JS_NewString(c,l->headers?l->headers:""));JS_SetPropertyUint32(c,r,2,JS_NewString(c,l->url?l->url:""));JS_SetPropertyUint32(c,r,3,web_buffer(c,l->body,l->size));JS_SetPropertyUint32(c,r,4,JS_NewBool(c,ok));web_load_free(l);
    }
    pthread_mutex_destroy(&w.lock);pthread_cond_destroy(&w.done);
out:
    free(url);free(method);free(headers);free(o);free(h);return r;
}
static const JSCFunctionListEntry own[]={JS_CFUNC_DEF("fetchWait",7,fetch_wait),JS_CFUNC_DEF("fetch",8,fetch_start),JS_CFUNC_DEF("abort",1,fetch_stop),JS_CFUNC_DEF("beacon",3,beacon),JS_CFUNC_DEF("socket",3,socket_open),JS_CFUNC_DEF("socketSend",2,socket_send),JS_CFUNC_DEF("socketClose",3,socket_close)};
void web_add_net(JSContext *c,JSValue to){WEB_LIST(c,to,own);}
