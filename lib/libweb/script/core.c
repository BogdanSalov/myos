/* The runtime of a tab and the scripts of its pages: running, modules with
 * import(), timers, promises, and events from the page. Interface: script.h. */
#include "core.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define LONGEST_RUN 20000 /* ms a script may go on without an end */
/* ---- small things ---- */
char *web_js_dup(JSContext *c,JSValueConst v){size_t n;const char *t=JS_ToCStringLen(c,&n,v);if(!t)return NULL;char *o=malloc(n+1);if(o){memcpy(o,t,n);o[n]=0;}JS_FreeCString(c,t);return o;}
double web_num(JSContext *c,JSValueConst v,double other){double d;if(JS_IsUndefined(v)||JS_ToFloat64(c,&d,v)){JS_FreeValue(c,JS_GetException(c));return other;}return isnan(d)?other:d;}
uint8_t *web_bytes(JSContext *c,JSValueConst v,size_t *n){
    *n=0;if(!JS_IsObject(v))return NULL;
    static uint8_t none[1];size_t size,at,length,each;uint8_t *b=JS_GetArrayBuffer(c,&size,v);if(b){*n=size;return b;}
    JS_FreeValue(c,JS_GetException(c));
    JSValue o=JS_GetTypedArrayBuffer(c,v,&at,&length,&each);
    if(JS_IsException(o)){ /* a DataView */
        JS_FreeValue(c,JS_GetException(c));o=JS_GetPropertyStr(c,v,"buffer");if(!JS_IsObject(o)){JS_FreeValue(c,o);return NULL;}
        JSValue f=JS_GetPropertyStr(c,v,"byteOffset"),l=JS_GetPropertyStr(c,v,"byteLength");at=(size_t)web_num(c,f,0);length=(size_t)web_num(c,l,0);JS_FreeValue(c,f);JS_FreeValue(c,l);
    }
    b=JS_GetArrayBuffer(c,&size,o);JS_FreeValue(c,o);
    if(!b){JS_FreeValue(c,JS_GetException(c));return none;}
    if(at>size||length>size-at)return none;
    *n=length;return b+at;
}
JSValue web_buffer(JSContext *c,const void *b,size_t n){return JS_NewArrayBufferCopy(c,b?b:"",n);}
/* ---- entering and leaving ---- */
int web_script_interrupted(JSRuntime *rt,void *ctx){
    (void)rt;web_heap_t *h=ctx;if(h->stopped)return 1;
    if(web_view_stopping(h->view)||(h->deadline>0&&web_clock()>h->deadline)){h->stopped=1;return 1;}
    return 0;
}
void web_script_enter(web_script_t *s){web_heap_t *h=s->heap;if(h->depth<64)h->entered[h->depth]=s;if(!h->depth++){h->stopped=0;h->deadline=s->page->worker?INFINITY:web_clock()+LONGEST_RUN;JS_UpdateStackTop(h->rt);}}
static void rejections(web_script_t *s){
    while(s->rejection_count){
        JSValue v[2]={s->rejections[0].promise,s->rejections[0].reason};s->rejection_count--;memmove(s->rejections,s->rejections+1,s->rejection_count*sizeof(*s->rejections));
        JS_FreeValue(s->ctx,web_call_hook(s,HOOK_rejected,2,v));
    }
}
static void jobs(web_heap_t *h){
    JSContext *c;int r;
    while((r=JS_ExecutePendingJob(h->rt,&c))!=0)if(r<0){
        web_script_t *s=JS_GetContextOpaque(c);if(s)web_report(s);else JS_FreeValue(c,JS_GetException(c));
        if(h->stopped)break;
    }
    for(web_script_t *s=h->all;s;s=s->next)if(s->rejection_count)rejections(s);
}
void web_script_leave(web_script_t *s){
    web_heap_t *h=s->heap;
    if(h->depth==1)jobs(h);
    h->depth--;
}
void web_script_jobs(web_script_t *s){if(!s||s->heap->depth)return;web_script_enter(s);web_reactions(s);web_script_leave(s);}
JSValue web_call_hook(web_script_t *s,int hook,int n,JSValue *a){
    JSContext *c=s->ctx;JSValue r=JS_UNDEFINED;
    if(s->ready&&!(s->heap->stopped&&s->heap->depth)){
        web_script_enter(s);r=JS_Call(c,s->hook[hook],JS_UNDEFINED,n,a);if(JS_IsException(r)){if(hook==HOOK_report)JS_FreeValue(c,JS_GetException(c));else web_report(s);r=JS_UNDEFINED;}
        web_script_leave(s);
    }
    for(int i=0;i<n;i++)JS_FreeValue(c,a[i]);
    return r;
}
void web_report(web_script_t *s){
    JSContext *c=s->ctx;
    if(s->heap->stopped){JS_FreeValue(c,JS_GetException(c));if(!web_view_stopping(s->heap->view))web_page_log(s->page,"error","A script ran for too long and was stopped");return;}
    JSValue e=JS_GetException(c);JS_FreeValue(c,web_call_hook(s,HOOK_report,1,&e));
}
JSValue web_dom_error(JSContext *c,const char *name,const char *format,...){
    char b[300];va_list v;va_start(v,format);vsnprintf(b,sizeof(b),format,v);va_end(v);web_script_t *s=JS_GetContextOpaque(c);
    if(!s||!s->ready)return JS_ThrowTypeError(c,"%s",b);
    JSValue a[2]={JS_NewString(c,b),JS_NewString(c,name)},e=JS_Call(c,s->hook[HOOK_dom_error],JS_UNDEFINED,2,a);JS_FreeValue(c,a[0]);JS_FreeValue(c,a[1]);
    return JS_IsException(e)?e:JS_Throw(c,e);
}
static void rejection(JSContext *c,JSValueConst promise,JSValueConst reason,JS_BOOL handled,void *x){
    (void)x;web_script_t *s=JS_GetContextOpaque(c);if(!s)return;
    if(handled){
        for(size_t i=0;i<s->rejection_count;i++)if(JS_VALUE_GET_PTR(s->rejections[i].promise)==JS_VALUE_GET_PTR(promise)){JS_FreeValue(c,s->rejections[i].promise);JS_FreeValue(c,s->rejections[i].reason);s->rejection_count--;memmove(s->rejections+i,s->rejections+i+1,(s->rejection_count-i)*sizeof(*s->rejections));return;}
        return;
    }
    if(WEB_GROW(s->rejections,s->rejection_capacity,s->rejection_count+1))return;
    s->rejections[s->rejection_count].promise=JS_DupValue(c,promise);s->rejections[s->rejection_count++].reason=JS_DupValue(c,reason);
}

/* ---- the prelude: compiled once, every page loads the result ---- */
__asm__(".section .rodata\n.global web_prelude_start\n.hidden web_prelude_start\nweb_prelude_start:\n.ascii \"(function(N,G){'use strict';\"\n"
    ".incbin \"lib/libweb/script/js/base.js\"\n.incbin \"lib/libweb/script/js/dom.js\"\n.incbin \"lib/libweb/script/js/html.js\"\n.incbin \"lib/libweb/script/js/css.js\"\n"
    ".incbin \"lib/libweb/script/js/net.js\"\n.incbin \"lib/libweb/script/js/media.js\"\n.incbin \"lib/libweb/script/js/window.js\"\n.incbin \"lib/libweb/script/js/zones.js\"\n.incbin \"lib/libweb/script/js/intl.js\"\n.incbin \"lib/libweb/script/js/canvas.js\"\n.incbin \"lib/libweb/script/js/webgl.js\"\n.incbin \"lib/libweb/script/js/db.js\"\n.incbin \"lib/libweb/script/js/wasm.js\"\n.incbin \"lib/libweb/script/js/worker.js\"\n"
    ".ascii \"return H})\"\n.byte 0\n.global web_prelude_end\n.hidden web_prelude_end\nweb_prelude_end:\n.previous\n");
static struct { pthread_mutex_t lock; uint8_t *code; size_t size; } prelude={.lock=PTHREAD_MUTEX_INITIALIZER};
static JSValue load_prelude(JSContext *c){
    pthread_mutex_lock(&prelude.lock);
    if(!prelude.code){
        JSRuntime *rt=JS_GetRuntime(c);int keep=JS_GetStripInfo(rt);JS_SetStripInfo(rt,JS_STRIP_SOURCE);
        JSValue f=JS_Eval(c,web_prelude_start,(size_t)(web_prelude_end-web_prelude_start)-1,"browser",JS_EVAL_TYPE_GLOBAL|JS_EVAL_FLAG_COMPILE_ONLY);JS_SetStripInfo(rt,keep);
        if(JS_IsException(f)){pthread_mutex_unlock(&prelude.lock);return f;}
        size_t n;uint8_t *b=JS_WriteObject(c,&n,f,JS_WRITE_OBJ_BYTECODE);JS_FreeValue(c,f);
        if(b){uint8_t *k=malloc(n);if(k){memcpy(k,b,n);prelude.size=n;prelude.code=k;}js_free(c,b);}
    }
    pthread_mutex_unlock(&prelude.lock);if(!prelude.code)return JS_ThrowOutOfMemory(c);
    JSValue f=JS_ReadObject(c,prelude.code,prelude.size,JS_READ_OBJ_BYTECODE);return JS_IsException(f)?f:JS_EvalFunction(c,f);
}

/* ---- modules ---- */
typedef struct web_graph { struct web_graph *next; web_module_t *root; web_module_fn ready; void *ctx; JSValue resolve,reject; uint8_t import; } web_graph_t;
struct web_module { web_module_t *next; web_script_t *script; char *url,*base; uint8_t state,seen; /* 0 on the way, 1 compiled, 2 failed */ JSValue def,error; web_module_t **deps; size_t dep_count,dep_capacity; web_fetch_t *fetch; };
static web_module_t *module_find(web_script_t *s,const char *url){for(web_module_t *m=s->modules;m;m=m->next)if(!strcmp(m->url,url))return m;return NULL;}
static char *mapped(const web_scope_t *o,const char *spec){
    const web_mapped_t *best=NULL;size_t longest=0;
    for(size_t i=0;i<o->count;i++){const web_mapped_t *k=&o->list[i];size_t n=strlen(k->from);if(!strcmp(k->from,spec))return strdup(k->to);if(n&&k->from[n-1]=='/'&&n>longest&&!strncmp(spec,k->from,n)){best=k;longest=n;}}
    if(!best)return NULL;
    char *o2=NULL;if(asprintf(&o2,"%s%s",best->to,spec+longest)<0)return NULL;
    return o2;
}
static char *module_resolve(web_script_t *s,const char *base,const char *spec){
    web_module_t *m=module_find(s,base);if(m)base=m->base;else if(!strstr(base,"://"))base=s->page->base;
    char *url=*spec=='/'||!strncmp(spec,"./",2)||!strncmp(spec,"../",3)?web_url_resolve(base,spec):strchr(spec,':')?web_url_resolve(NULL,spec):NULL,*to=NULL;const char *key=url?url:spec;
    for(web_scope_t *o=s->map;o&&!to;o=o->next){if(o->prefix){size_t n=strlen(o->prefix);if(strncmp(base,o->prefix,n)||(n&&o->prefix[n-1]!='/'&&base[n]))continue;}to=mapped(o,key);}
    if(to){free(url);return to;}
    return url;
}
static void map_add(web_script_t *s,JSValueConst from,char *prefix){
    JSContext *c=s->ctx;JSPropertyEnum *k;uint32_t n;if(!JS_IsObject(from)||JS_GetOwnPropertyNames(c,&k,&n,from,JS_GPN_STRING_MASK|JS_GPN_ENUM_ONLY)){JS_FreeValue(c,JS_GetException(c));free(prefix);return;}
    web_scope_t *o=s->map;while(o&&strcmp(o->prefix?o->prefix:"",prefix?prefix:""))o=o->next;
    if(!o&&(o=calloc(1,sizeof(*o)))){o->prefix=prefix;prefix=NULL;if(o->prefix){web_scope_t **at=&s->map;while(*at&&(*at)->prefix&&strlen((*at)->prefix)>strlen(o->prefix))at=&(*at)->next;o->next=*at;*at=o;}else{web_scope_t **at=&s->map;while(*at)at=&(*at)->next;*at=o;}}
    for(uint32_t i=0;i<n&&o;i++){
        JSValue v=JS_GetProperty(c,from,k[i].atom);const char *key=JS_AtomToCString(c,k[i].atom);char *to=JS_IsString(v)?web_js_dup(c,v):NULL,*url=to?web_url_resolve(s->page->base,to):NULL;
        if(key&&url&&!WEB_GROW(o->list,o->capacity,o->count+1)){char *f=*key=='/'||!strncmp(key,"./",2)||!strncmp(key,"../",3)?web_url_resolve(s->page->base,key):strdup(key);o->list[o->count++]=(web_mapped_t){f?f:strdup(key),url};url=NULL;}
        free(to);free(url);JS_FreeCString(c,key);JS_FreeValue(c,v);
    }
    JS_FreePropertyEnum(c,k,n);free(prefix);
}
void web_script_import_map(web_script_t *s,const char *text,size_t size){
    if(!s)return;
    JSContext *c=s->ctx;web_script_enter(s);JSValue o=JS_ParseJSON(c,text,size,"importmap");
    if(JS_IsException(o))web_report(s);
    else{
        JSValue i=JS_GetPropertyStr(c,o,"imports"),k=JS_GetPropertyStr(c,o,"scopes");map_add(s,i,NULL);JSPropertyEnum *e;uint32_t n;
        if(JS_IsObject(k)&&!JS_GetOwnPropertyNames(c,&e,&n,k,JS_GPN_STRING_MASK|JS_GPN_ENUM_ONLY)){for(uint32_t j=0;j<n;j++){JSValue v=JS_GetProperty(c,k,e[j].atom);const char *key=JS_AtomToCString(c,e[j].atom);char *u=key?web_url_resolve(s->page->base,key):NULL;if(u)map_add(s,v,u);JS_FreeCString(c,key);JS_FreeValue(c,v);}JS_FreePropertyEnum(c,e,n);}
        JS_FreeValue(c,i);JS_FreeValue(c,k);
    }
    JS_FreeValue(c,o);web_script_leave(s);
}
static void graphs(web_script_t *s);
static void module_fail(web_module_t *m,const char *why){if(JS_IsUndefined(m->error)){JSContext *c=m->script->ctx;JS_ThrowTypeError(c,"%s %s",why,m->url);m->error=JS_GetException(c);}m->state=2;}
static void module_compile(web_module_t *m,const char *text,size_t size);
static void module_came(void *ctx,web_fetch_t *f,int event){
    web_module_t *m=ctx;web_script_t *s=m->script;web_page_t *p=s->page;if(event!=WEB_LOAD_DONE)return;
    m->fetch=NULL;web_script_enter(s);
    char *type=web_fetch_header(f,"content-type");size_t n=0;
    if(f->status<200||f->status>299||(type&&!strncasecmp(type,"text/html",9))||!web_page_cors(p,f,0)){web_page_log(p,"error","Cannot load the module %.300s (%d %s)",m->url,f->status,f->error);p->failed_loads++;module_fail(m,"Failed to fetch the module");}
    else{
        free(m->base);m->base=strdup(f->url);char *t=web_decode_text(f->body,f->size,"text/javascript;charset=utf-8",NULL,&n);
        if(!t)module_fail(m,"No memory for the module");
        else if(type&&(strstr(type,"json")||!strncasecmp(type,"text/css",8))){ /* data as a module */
            int css=!strncasecmp(type,"text/css",8);JSValue v=JS_NewStringLen(s->ctx,t,n),j=JS_JSONStringify(s->ctx,v,JS_UNDEFINED,JS_UNDEFINED);const char *q=JS_ToCString(s->ctx,j);char *o=NULL;int k=asprintf(&o,css?"const s=new CSSStyleSheet();s.replaceSync(%s);export default s":"export default JSON.parse(%s)",q?q:"''");
            if(k>0)module_compile(m,o,(size_t)k);else module_fail(m,"No memory for the module");
            free(o);JS_FreeCString(s->ctx,q);JS_FreeValue(s->ctx,v);JS_FreeValue(s->ctx,j);
        }else module_compile(m,t,n);
        free(t);
    }
    free(type);web_script_leave(s);graphs(s);
}
static web_module_t *module_get(web_script_t *s,const char *url,web_node_t *n){
    web_module_t *m=module_find(s,url);if(m)return m;
    if(!(m=calloc(1,sizeof(*m))))return NULL;
    m->script=s;m->url=strdup(url);m->base=strdup(url);m->def=m->error=JS_UNDEFINED;m->next=s->modules;s->modules=m;
    if(!web_page_may(s->page,WEB_FOR_SCRIPT,url,n)){module_fail(m,"The policy of the page blocks");return m;}
    web_load_request_t r={.url=url};m->fetch=web_page_fetch_cors(s->page,&r,WEB_FOR_SCRIPT,module_came,m,0);if(!m->fetch)module_fail(m,"Cannot load the module");
    return m;
}
static void module_compile(web_module_t *m,const char *text,size_t size){
    web_script_t *s=m->script;JSContext *c=s->ctx;
    JSValue v=JS_Eval(c,text,size,m->url,JS_EVAL_TYPE_MODULE|JS_EVAL_FLAG_COMPILE_ONLY|JS_EVAL_FLAG_NO_RESOLVE);
    if(JS_IsException(v)){m->error=JS_GetException(c);m->state=2;JSValue e=JS_DupValue(c,m->error);JS_FreeValue(c,web_call_hook(s,HOOK_report,1,&e));return;}
    m->def=v;m->state=1;JSModuleDef *d=JS_VALUE_GET_PTR(v);
    JSValue meta=JS_GetImportMeta(c,d);if(JS_IsObject(meta)){size_t k=strlen(m->base);const char *h=strstr(m->base,"#inline-");JS_DefinePropertyValueStr(c,meta,"url",JS_NewStringLen(c,m->base,h?(size_t)(h-m->base):k),JS_PROP_C_W_E);}JS_FreeValue(c,meta);
    for(int i=0,count=JS_GetModuleRequestCount(d);i<count;i++){
        JSAtom at=JS_GetModuleRequestName(c,d,i);const char *spec=JS_AtomToCString(c,at);char *url=spec?module_resolve(s,m->url,spec):NULL;
        web_module_t *k=url?module_get(s,url,NULL):NULL;
        if(!k){JS_ThrowTypeError(c,"Cannot resolve the module '%s'",spec?spec:"");m->error=JS_GetException(c);m->state=2;JSValue e=JS_DupValue(c,m->error);JS_FreeValue(c,web_call_hook(s,HOOK_report,1,&e));}
        else if(!WEB_GROW(m->deps,m->dep_capacity,m->dep_count+1))m->deps[m->dep_count++]=k;
        free(url);JS_FreeCString(c,spec);JS_FreeAtom(c,at);if(m->state==2)break;
    }
}
static int graph_state(web_module_t *m,web_module_t **bad){ /* 0 something is on the way, 1 all there, 2 one failed */
    if(m->seen)return 1;
    m->seen=1;if(m->state!=1){if(m->state==2)*bad=m;return m->state;}
    int all=1;for(size_t i=0;i<m->dep_count;i++){int r=graph_state(m->deps[i],bad);if(r==2)return 2;if(!r)all=0;}
    return all;
}
static void import_done(web_script_t *s,web_graph_t *g,int ok,web_module_t *bad){
    JSContext *c=s->ctx;web_script_enter(s);
    if(ok){
        JSValue r=JS_LoadModule(c,g->root->url,g->root->url);
        if(!JS_IsException(r)){JSAtom then=JS_NewAtom(c,"then");JSValue a[2]={g->resolve,g->reject};JS_FreeValue(c,JS_Invoke(c,r,then,2,a));JS_FreeAtom(c,then);}else web_report(s);
        JS_FreeValue(c,r);
    }else{JSValue e=bad&&!JS_IsUndefined(bad->error)?JS_DupValue(c,bad->error):JS_UNDEFINED;JS_FreeValue(c,JS_Call(c,g->reject,JS_UNDEFINED,1,&e));JS_FreeValue(c,e);}
    JS_FreeValue(c,g->resolve);JS_FreeValue(c,g->reject);web_script_leave(s);
}
static void graphs(web_script_t *s){
    for(web_graph_t **at=&s->graphs;*at;){
        web_graph_t *g=*at;for(web_module_t *m=s->modules;m;m=m->next)m->seen=0;
        web_module_t *bad=NULL;int r=graph_state(g->root,&bad);if(!r){at=&g->next;continue;}
        *at=g->next;if(g->import)import_done(s,g,r==1,bad);else if(g->ready)g->ready(g->ctx,r==1);
        free(g);at=&s->graphs; /* the list may be another one now */
    }
}
static web_graph_t *graph_new(web_script_t *s,web_module_t *root){web_graph_t *g=calloc(1,sizeof(*g));if(g){g->root=root;g->resolve=g->reject=JS_UNDEFINED;web_graph_t **at=&s->graphs;while(*at)at=&(*at)->next;*at=g;}return g;}
web_module_t *web_module_load(web_script_t *s,web_node_t *n,const char *url,const char *text,size_t size,web_module_fn ready,void *ctx){
    if(!s)return NULL;
    web_module_t *m;
    if(text){
        if(!(m=calloc(1,sizeof(*m))))return NULL;
        m->script=s;if(asprintf(&m->url,"%.*s#inline-%u",(int)strcspn(url,"#"),url,++s->inline_id)<0)m->url=strdup(url);
        m->base=strdup(s->page->base);m->def=m->error=JS_UNDEFINED;m->next=s->modules;s->modules=m;web_script_enter(s);module_compile(m,text,size);web_script_leave(s);
    }else if(!(m=module_get(s,url,n)))return NULL;
    web_graph_t *g=graph_new(s,m);if(g){g->ready=ready;g->ctx=ctx;}
    graphs(s);return m;
}
static JSValue run_over(JSContext *c,JSValueConst self,int n,JSValueConst *a,int failed,JSValue *data){
    (void)self;web_script_t *s=JS_GetContextOpaque(c);if(!s)return JS_UNDEFINED;
    uint32_t id=(uint32_t)JS_VALUE_GET_INT(data[0]);
    if(failed){JSValue e=JS_DupValue(c,ARG(0));JS_FreeValue(c,web_call_hook(s,HOOK_report,1,&e));}
    for(struct web_run **at=&s->runs;*at;at=&(*at)->next)if((*at)->id==id){struct web_run *r=*at;*at=r->next;r->done(r->ctx,!failed);free(r);break;}
    return JS_UNDEFINED;
}
void web_module_run(web_script_t *s,web_module_t *m,web_module_fn done,void *ctx){
    if(!s)return;
    JSContext *c=s->ctx;struct web_run *r=calloc(1,sizeof(*r));if(!r)return;
    *r=(struct web_run){s->runs,++s->run_id,done,ctx};s->runs=r;web_script_enter(s);
    JSValue v=JS_ResolveModule(c,m->def)<0?JS_EXCEPTION:JS_EvalFunction(c,JS_DupValue(c,m->def)),id=JS_NewInt32(c,(int32_t)r->id);
    if(JS_IsException(v)){JSValue e=JS_GetException(c);JS_FreeValue(c,run_over(c,JS_UNDEFINED,1,&e,1,&id));JS_FreeValue(c,e);}
    else{
        JSValue f[2]={JS_NewCFunctionData(c,run_over,1,0,1,&id),JS_NewCFunctionData(c,run_over,1,1,1,&id)};JSAtom then=JS_NewAtom(c,"then");
        JS_FreeValue(c,JS_Invoke(c,v,then,2,f));JS_FreeAtom(c,then);JS_FreeValue(c,f[0]);JS_FreeValue(c,f[1]);
    }
    JS_FreeValue(c,v);web_script_leave(s);
}
static char *normalize(JSContext *c,const char *base,const char *name,void *x){
    (void)x;web_script_t *s=JS_GetContextOpaque(c);if(!s){JS_ThrowTypeError(c,"The page is gone");return NULL;}
    if(module_find(s,name))return js_strdup(c,name);
    char *u=module_resolve(s,base,name);if(!u){JS_ThrowTypeError(c,"Cannot resolve the module '%s'",name);return NULL;}
    char *o=js_strdup(c,u);free(u);return o;
}
static JSModuleDef *no_module(JSContext *c,const char *name,void *x){(void)x;JS_ThrowTypeError(c,"The module %s is not loaded",name);return NULL;}
static int dynamic_import(JSContext *c,const char *base,const char *spec,JSValueConst resolve,JSValueConst reject,void *x){
    (void)x;web_script_t *s=JS_GetContextOpaque(c);if(!s)return -1;
    char *url=module_resolve(s,base?base:"",spec);web_module_t *m=url?module_get(s,url,NULL):NULL;free(url);
    if(!m){JS_ThrowTypeError(c,"Cannot resolve the module '%s'",spec);return -1;}
    web_graph_t *g=graph_new(s,m);if(!g)return -1;
    g->import=1;g->resolve=JS_DupValue(c,resolve);g->reject=JS_DupValue(c,reject);graphs(s);return 0;
}

/* ---- life ---- */
web_script_t *web_script_create(web_page_t *p){
    web_script_t *s=calloc(1,sizeof(*s));if(!s)return NULL;
    web_page_t *top=p;while(top->up)top=top->up;
    web_heap_t *h=top!=p&&top->script?top->script->heap:NULL;
    if(!h){
        if(!(h=calloc(1,sizeof(*h)))){free(s);return NULL;}
        h->view=p->view;h->rt=JS_NewRuntime();if(!h->rt){free(h);free(s);return NULL;}
        JS_SetMemoryLimit(h->rt,(size_t)1<<30);JS_SetGCThreshold(h->rt,4u<<20);JS_SetMaxStackSize(h->rt,3u<<20);JS_SetInterruptHandler(h->rt,web_script_interrupted,h);JS_SetHostPromiseRejectionTracker(h->rt,rejection,NULL);
        JS_SetModuleLoaderFunc(h->rt,normalize,no_module,NULL);JS_SetDynamicImportFunc(h->rt,dynamic_import,NULL);web_dom_init(h->rt);web_wasm_init(h);
    }
    h->refs++;s->heap=h;s->page=p;s->next=h->all;h->all=s;s->last_reaction=&s->reactions;s->current=JS_NULL;for(int i=0;i<HOOK_COUNT;i++)s->hook[i]=JS_UNDEFINED;
    s->svg=JS_UNDEFINED;for(int i=0;i<3;i++)s->wasm_errors[i]=JS_UNDEFINED;for(int i=0;i<PROTO_COUNT;i++)s->proto[i]=JS_UNDEFINED;
    JSContext *c=s->ctx=JS_NewContext(h->rt);if(!c){web_script_free(s);return NULL;}
    JS_SetContextOpaque(c,s);p->script=s;web_script_enter(s); /* the prelude makes the object of the document */
    JSValue f=load_prelude(c),g=JS_GetGlobalObject(c),o=JS_NewObject(c);web_add_dom(c,o);web_add_cssom(c,o);web_add_native(c,o);web_add_net(c,o);web_add_canvas(c,o);web_add_gl(c,o);web_add_keys(c,o);web_add_media(c,o);web_add_ports(c,o);web_add_db(c,o);web_add_wasm(c,o);
    JSValue a[2]={o,g},r=JS_IsException(f)?JS_EXCEPTION:JS_Call(c,f,g,2,a);
    if(JS_IsException(r)){JSValue e=JS_GetException(c),k=JS_GetPropertyStr(c,e,"stack");const char *t=JS_ToCString(c,e),*w=JS_ToCString(c,k);web_page_log(p,"error","The Web API did not start: %s\n%s",t?t:"",w?w:"");JS_FreeCString(c,t);JS_FreeCString(c,w);JS_FreeValue(c,e);JS_FreeValue(c,k);}
    else{
        static const char *const names[]={
#define X(n) #n,
            WEB_HOOKS(X)
#undef X
        };
        for(int i=0;i<HOOK_COUNT;i++)s->hook[i]=JS_GetPropertyStr(c,r,names[i]);
        s->ready=1;
    }
    JS_FreeValue(c,r);JS_FreeValue(c,f);JS_FreeValue(c,g);JS_FreeValue(c,o);
    web_script_leave(s);web_script_policy(s);return s;
}
void web_script_policy(web_script_t *s){web_csp_ask_t q={0};if(s&&!web_csp_allow(&s->page->csp,CSP_EVAL,s->page->url,&q))JS_SetDynamicCodeAllowed(s->ctx,0);}
void web_script_free(web_script_t *s){
    if(!s)return;
    JSContext *c=s->ctx;web_heap_t *h=s->heap;s->ready=0;
    if(c){
        web_db_leave(s);web_ports_free(s);web_net_free(s);web_blobs_free(s);web_afters_free(s);JS_FreeValue(c,s->svg);for(int i=0;i<3;i++)JS_FreeValue(c,s->wasm_errors[i]);web_cssom_free(s);JS_SetContextOpaque(c,NULL);
        for(size_t i=0;i<s->page->extra_count;i++){web_extra_t *e=s->page->extras[i];if(e->wrapper){JSValue v=JS_MKPTR(JS_TAG_OBJECT,e->wrapper);JS_SetOpaque(v,NULL);e->wrapper=NULL;JS_FreeValue(c,v);}}
        for(size_t i=0;i<s->timer_count;i++){JS_FreeValue(c,s->timers[i].fn);JS_FreeValue(c,s->timers[i].args);}
        for(size_t i=0;i<s->rejection_count;i++){JS_FreeValue(c,s->rejections[i].promise);JS_FreeValue(c,s->rejections[i].reason);}
        for(web_graph_t *g=s->graphs,*n;g;g=n){n=g->next;JS_FreeValue(c,g->resolve);JS_FreeValue(c,g->reject);free(g);}
        for(web_module_t *m=s->modules,*n;m;m=n){n=m->next;if(m->fetch)web_fetch_cancel(m->fetch);JS_FreeValue(c,m->def);JS_FreeValue(c,m->error);free(m->url);free(m->base);free(m->deps);free(m);}
        for(int i=0;i<HOOK_COUNT;i++)JS_FreeValue(c,s->hook[i]);
        for(int i=0;i<PROTO_COUNT;i++)JS_FreeValue(c,s->proto[i]);
        JS_FreeValue(c,s->current);JS_FreeContext(c);
    }
    for(struct web_run *r=s->runs,*n;r;r=n){n=r->next;free(r);}
    for(web_reaction_t *r=s->reactions,*n;r;r=n){n=r->next;free(r->name);free(r->old);free(r->now);free(r);}
    for(web_scope_t *o=s->map,*n;o;o=n){n=o->next;for(size_t i=0;i<o->count;i++){free(o->list[i].from);free(o->list[i].to);}free(o->list);free(o->prefix);free(o);}
    for(size_t i=0;i<sizeof(s->selectors)/sizeof(*s->selectors);i++)free(s->selectors[i].text);
    for(web_script_t **at=&h->all;*at;at=&(*at)->next)if(*at==s){*at=s->next;break;}
    web_arena_free(&s->arena);free(s->timers);free(s->rejections);free(s);
    if(!--h->refs){JS_RunGC(h->rt);JS_FreeRuntime(h->rt);web_wasm_free(h);free(h);}
}

/* ---- running ---- */
void web_script_run(web_script_t *s,web_node_t *element,const char *text,size_t size,const char *url){
    if(!s||!text)return;
    JSContext *c=s->ctx;web_script_enter(s);JSValue keep=s->current;s->current=element?web_wrap(c,element):JS_NULL;
    JSValue r=JS_Eval(c,text,size,url,JS_EVAL_TYPE_GLOBAL);if(JS_IsException(r))web_report(s);
    JS_FreeValue(c,r);JS_FreeValue(c,s->current);s->current=keep;web_reactions(s);web_script_leave(s);
}
char *web_script_eval(web_script_t *s,const char *text){
    if(!s)return NULL;
    JSContext *c=s->ctx;char *o=NULL;web_script_enter(s);JSValue r=JS_Eval(c,text,strlen(text),"eval",JS_EVAL_TYPE_GLOBAL);
    if(JS_IsException(r)){JSValue e=JS_GetException(c);const char *t=JS_ToCString(c,e);if(asprintf(&o,"!%s",t?t:"error")<0)o=NULL;JS_FreeCString(c,t);JS_FreeValue(c,e);}
    else if(!(o=web_js_dup(c,r))){JS_FreeValue(c,JS_GetException(c));o=strdup("!no string");}
    JS_FreeValue(c,r);web_script_leave(s);return o;
}
int web_script_matches(web_script_t *s,const char *pattern,const char *text){
    if(!s)return 1;
    JSContext *c=s->ctx;web_script_enter(s);JSValue g=JS_GetGlobalObject(c),k=JS_GetPropertyStr(c,g,"RegExp");char *all=NULL;int ok=1;
    if(asprintf(&all,"^(?:%s)$",pattern)>0){
        JSValue a[2]={JS_NewString(c,all),JS_NewString(c,"v")},re=JS_CallConstructor(c,k,2,a);
        if(!JS_IsException(re)){JSAtom t=JS_NewAtom(c,"test");JSValue v=JS_NewString(c,text),r=JS_Invoke(c,re,t,1,&v);ok=JS_IsException(r)||JS_ToBool(c,r);JS_FreeValue(c,r);JS_FreeValue(c,v);JS_FreeAtom(c,t);}
        JS_FreeValue(c,JS_GetException(c));JS_FreeValue(c,re);JS_FreeValue(c,a[0]);JS_FreeValue(c,a[1]);
    }
    free(all);JS_FreeValue(c,k);JS_FreeValue(c,g);web_script_leave(s);return ok;
}
void web_script_inline(web_script_t *s,web_node_t *n,const char *name){
    if(!s||!s->ready)return;
    JSValue a[2]={web_wrap(s->ctx,n),JS_NewString(s->ctx,name+2)};JS_FreeValue(s->ctx,web_call_hook(s,HOOK_inline,2,a));
}

/* ---- timers ---- */
double web_script_next(const web_script_t *s){
    if(!s)return INFINITY;
    if(s->wants_frame||s->wants_observe)return 0;
    double at=INFINITY;for(size_t i=0;i<s->timer_count;i++)if(s->timers[i].due<at)at=s->timers[i].due;
    for(web_page_t *f=s->page->frames;f;f=f->next_frame){double k=web_script_next(f->script);if(k<at)at=k;}
    return at;
}
void web_script_timers(web_script_t *s){
    if(!s)return;
    JSContext *c=s->ctx;double began=web_clock();int hidden=!web_view_visible(s->page->view);
    for(;;){
        size_t best=(size_t)-1;double now=web_clock();
        for(size_t i=0;i<s->timer_count;i++)if(s->timers[i].due<=now&&s->timers[i].due<=began&&(best==(size_t)-1||s->timers[i].due<s->timers[best].due||(s->timers[i].due==s->timers[best].due&&s->timers[i].id<s->timers[best].id)))best=i;
        if(best==(size_t)-1)break;
        web_timer_t t=s->timers[best];
        if(t.every>=0){double w=t.every<4&&t.nesting>5?4:t.every<1?1:t.every;if(hidden&&w<1000)w=1000;s->timers[best].due=now+w;s->timers[best].nesting++;JS_DupValue(c,t.fn);JS_DupValue(c,t.args);}
        else s->timers[best]=s->timers[--s->timer_count];
        web_script_enter(s);s->nesting=t.nesting+1;uint32_t count=0;JSValue list[16];
        if(JS_IsObject(t.args)){JSValue l=JS_GetPropertyStr(c,t.args,"length");JS_ToUint32(c,&count,l);if(count>16)count=16;for(uint32_t i=0;i<count;i++)list[i]=JS_GetPropertyUint32(c,t.args,i);}
        JSValue r=JS_IsFunction(c,t.fn)?JS_Call(c,t.fn,JS_UNDEFINED,(int)count,list):JS_UNDEFINED;
        if(JS_IsString(t.fn)){size_t k;const char *text=JS_ToCStringLen(c,&k,t.fn);if(text)r=JS_Eval(c,text,k,s->page->url,JS_EVAL_TYPE_GLOBAL);JS_FreeCString(c,text);}
        if(JS_IsException(r))web_report(s);
        JS_FreeValue(c,r);for(uint32_t i=0;i<count;i++)JS_FreeValue(c,list[i]);
        JS_FreeValue(c,t.fn);JS_FreeValue(c,t.args);web_reactions(s);web_script_leave(s);s->nesting=0;
        if(web_clock()-began>12||s->page->closing)break;
    }
    for(web_page_t *f=s->page->frames,*n;f;f=n){n=f->next_frame;web_script_timers(f->script);if(!web_page_alive(n))break;}
}
void web_script_frame(web_script_t *s,double now){
    if(!s)return;
    if(s->wants_frame){s->wants_frame=0;JSValue a=JS_NewFloat64(s->ctx,now);JS_FreeValue(s->ctx,web_call_hook(s,HOOK_frame,1,&a));}
    for(web_page_t *f=s->page->frames,*n;f;f=n){n=f->next_frame;web_script_frame(f->script,now);if(!web_page_alive(n))break;}
}
void web_script_observe(web_script_t *s){
    if(!s)return;
    if(s->wants_observe||s->observes){s->wants_observe=0;if(web_page_update(s->page))s->wants_observe=0;JS_FreeValue(s->ctx,web_call_hook(s,HOOK_observe,0,NULL));}
    for(web_page_t *f=s->page->frames,*n;f;f=n){n=f->next_frame;web_script_observe(f->script);if(!web_page_alive(n))break;}
}
int web_script_running(const web_script_t *s){return s->heap->depth>0;}
int web_script_busy(const web_script_t *s){
    if(!s)return 0;
    if(s->busy>0||s->graphs||s->wants_frame)return 1;
    for(web_page_t *f=s->page->frames;f;f=f->next_frame)if(f->fetches||web_script_busy(f->script))return 1;
    return 0;
}

/* ---- events ---- */
void web_listen(web_script_t *s,const char *type,int delta){uint16_t *k=&s->listening[web_hash(type,strlen(type))&255];if(delta>0){if(*k<65535)++*k;}else if(*k&&*k<65535)--*k;}
static web_script_t *heard(web_page_t *p,const char *type){
    if(p->worker&&*type!='-')return NULL; /* NULL: nobody listens */
    web_script_t *s=p->script;if(!s||!s->ready)return NULL;
    return *type=='-'||s->listening[web_hash(type,strlen(type))&255]?s:NULL;
}
static int answer(web_script_t *s,int hook,int n,JSValue *a){JSValue r=web_call_hook(s,hook,n,a);int no=JS_ToBool(s->ctx,r)>0;JS_FreeValue(s->ctx,r);web_reactions(s);return no;}
#define STR(t) JS_NewString(s->ctx,(t))
#define INT(v) JS_NewInt32(s->ctx,(v))
#define NUM(v) JS_NewFloat64(s->ctx,(double)(v))
#define OPT(t) web_js_str(s->ctx,(t))
#define NODE(v) web_wrap(s->ctx,(v))
int web_event(web_page_t *p,web_node_t *t,const char *type,unsigned flags){web_script_t *s=heard(p,type);if(!s)return 0;JSValue a[]={NODE(t),STR(type),INT((int)flags)};return answer(s,HOOK_fire,3,a);}
int web_event_mouse(web_page_t *p,web_node_t *t,const char *type,const web_input_event_t *e,int detail,web_node_t *related){
    web_script_t *s=heard(p,type);if(!s)return 0;
    JSValue a[]={NODE(t),STR(type),NUM((float)e->x/p->scale),NUM((float)e->y/p->scale),INT(e->button),INT(p->buttons),INT((int)e->mods),INT(detail),NODE(related),NUM(e->dx),NUM(e->dy)};return answer(s,HOOK_mouse,11,a);
}
int web_event_key(web_page_t *p,web_node_t *t,const char *type,const web_input_event_t *e){web_script_t *s=heard(p,type);if(!s)return 0;JSValue a[]={NODE(t),STR(type),STR(e->key),STR(e->code),INT((int)e->mods),INT(e->repeat)};return answer(s,HOOK_key,6,a);}
int web_event_input(web_page_t *p,web_node_t *t,const char *type,const char *kind,const char *data){web_script_t *s=heard(p,type);if(!s)return 0;JSValue a[]={NODE(t),STR(type),OPT(kind),OPT(data)};return answer(s,HOOK_input,4,a);}
int web_event_named(web_page_t *p,web_node_t *t,const char *type,const char *x,const char *y,const char *z){web_script_t *s=heard(p,type);if(!s)return 0;JSValue a[]={NODE(t),STR(type),OPT(x),OPT(y),OPT(z)};return answer(s,HOOK_named,5,a);}
int web_event_focus(web_page_t *p,web_node_t *t,const char *type,web_node_t *related){web_script_t *s=heard(p,type);if(!s)return 0;JSValue a[]={NODE(t),STR(type),NODE(related)};return answer(s,HOOK_focus,3,a);}
int web_event_submit(web_page_t *p,web_node_t *t,web_node_t *by){web_script_t *s=heard(p,"submit");if(!s)return 0;JSValue a[]={NODE(t),NODE(by)};return answer(s,HOOK_submit,2,a);}
int web_script_watches(const web_page_t *p){return p->script&&p->script->watches;}
void web_script_changed(web_page_t *p,web_node_t *n,int what,const char *name,const char *old,web_node_t *added,web_node_t *removed,web_node_t *prev,web_node_t *next){
    web_script_t *s=p->script;if(!s||!(s->watches&1))return;
    JSValue a[]={NODE(n),INT(what),OPT(name),OPT(old),NODE(added),NODE(removed),NODE(prev),NODE(next)};JS_FreeValue(s->ctx,web_call_hook(s,HOOK_mutated,8,a));
}
void web_script_element(web_page_t *p,web_node_t *n,int what,const char *name,const char *old,const char *now){
    web_script_t *s=p->script;if(!s||!(s->watches&2)||n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return;
    web_extra_t *e=web_extra_of(n);if(what&&!(e&&e->custom))return;
    if(!what&&!(e&&e->custom)){size_t k;const char *t=(const char *)lxb_dom_element_local_name((lxb_dom_element_t *)n,&k);if((!t||!memchr(t,'-',k))&&!web_has(n,"is"))return;}
    web_reaction_t *r=calloc(1,sizeof(*r));if(!r)return;
    *r=(web_reaction_t){NULL,n,what,name?strdup(name):NULL,old?strdup(old):NULL,now?strdup(now):NULL};*s->last_reaction=r;s->last_reaction=&r->next;
}
void web_reactions(web_script_t *s){
    if(!s->reactions||s->reacting)return;
    s->reacting=1;
    while(s->reactions){
        web_reaction_t *r=s->reactions;s->reactions=r->next;if(!s->reactions)s->last_reaction=&s->reactions;
        JSValue a[]={NODE(r->node),INT(r->what),OPT(r->name),OPT(r->old),OPT(r->now)};free(r->name);free(r->old);free(r->now);free(r);JS_FreeValue(s->ctx,web_call_hook(s,HOOK_reactions,5,a));
    }
    s->reacting=0;
}
