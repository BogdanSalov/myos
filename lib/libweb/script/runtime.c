/* QuickJS core only. Modules are bounded, same-origin JavaScript resources;
 * no std/os bindings, native modules, filesystem or arbitrary module paths. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "script.h"
#include "../html/document.h"
#include "../style/cascade.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <unistd.h>

uint64_t web_script_now(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC,&ts)) return UINT64_MAX;
    return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}
/* QuickJS contexts can migrate from the 1 MiB loader stack to the UI
 * thread. Rebase and size the guard on every host entry. Never disable it. */
static void stack_guard(web_script_t *s){
    JS_UpdateStackTop(s->rt);
    size_t budget=64u*1024u;
    pthread_attr_t attr;
    /* musl discovers the initial thread's stack by probing mremap().
     * MyOS does not implement mapping growth, so that probe can spin
     * forever before the JS watchdog is even installed or reset.
     * Use the conservative guard on the initial thread; pthread-created
     * workers have explicit stack metadata and do not need that probe. */
    if(gettid()!=getpid()&&!pthread_getattr_np(pthread_self(),&attr)){
        void *base=NULL;size_t size=0;
        if(!pthread_attr_getstack(&attr,&base,&size)){
            uintptr_t sp=(uintptr_t)&attr,low=(uintptr_t)base;
            if(sp>low&&sp-low<size&&sp-low>128u*1024u){
                size_t available=sp-low-96u*1024u;
                budget=available<384u*1024u?available:384u*1024u;
            }
        }
        pthread_attr_destroy(&attr);
    }
    JS_SetMaxStackSize(s->rt,budget);
}
/* A finite interrupt counter backs up the clock if the kernel clock stalls.
 * All nested operations in a UI turn share one deadline, never renew it. */
/* The soft slice is tested only BETWEEN tasks. A single indivisible
 * callback has a separate watchdog; ordinary queue backlog never kills a page. */
#define WEB_JS_UI_SLICE_MS 8u
#define WEB_JS_UI_HARD_MS 50u
#define WEB_JS_PUMP_INTERVAL 16u
#define WEB_JS_INTERRUPT_FUEL 1024u
void web_script_suspend(web_script_t *s,const char *reason) {
    if(s->suspended)return;
    s->suspended=1;
    web_script_report(s,"error",reason,strlen(reason));
    s->callback_errors++;
    web_api_network_cancel_all(s);
    for(unsigned i=0;i<s->dynamic_count;i++)
        __atomic_store_n(&s->dynamic[i].cancel,1,__ATOMIC_RELEASE);
}
int web_script_budget_expired(web_script_t *s) {
    if(s->suspended||(s->cancel&&__atomic_load_n(s->cancel,__ATOMIC_ACQUIRE)))return 1;
    if(s->timed_out||web_script_now()>=s->deadline){s->timed_out=1;return 1;}
    return 0;
}
static int interrupt(JSRuntime *rt,void *opaque) {
    (void)rt;web_script_t *s=opaque;
    if(!s->interrupt_fuel){s->timed_out=1;return 1;}
    s->interrupt_fuel--;
    return web_script_budget_expired(s);
}
static void reset_budget(web_script_t *s,uint64_t now,unsigned ms) {
    s->timed_out=0;s->interrupt_fuel=WEB_JS_INTERRUPT_FUEL;
    s->deadline=now==UINT64_MAX?now:now+ms;
    s->soft_deadline=s->deadline;
    s->geometry_queries=0;s->geometry_turn_reflows=0;s->computed_turn=0;
}
static void finish_budget(web_script_t *s) {
    if(s->timed_out){
        if(++s->watchdog_strikes>=3)web_script_suspend(s,"JavaScript paused: repeated execution timeouts");
        else web_script_report(s,"error","JavaScript execution timed out",30);
    }else s->watchdog_strikes=0;
}
void web_script_report(web_script_t *s,const char *level,const char *message,size_t length) {
    if(!s || !message)return;
    char clean[160];size_t n=length<sizeof(clean)-1?length:sizeof(clean)-1;
    for(size_t i=0;i<n;i++){unsigned char c=(unsigned char)message[i];clean[i]=(c<32||c==127)?' ':c;}
    clean[n]=0;
    if(!strcmp(level,"error"))snprintf(s->last_error,sizeof(s->last_error),"%s",clean);
    if(s->log_count<128){s->log_count++;fprintf(stderr,"[browser JS %s] %s\n",level,clean);}
}
static void clear_exception(JSContext *ctx) {
    JSValue e=JS_GetException(ctx);
    web_script_t *s=JS_GetContextOpaque(ctx);
    /* Converting a thrown object can execute arbitrary JS getters/toString.
     * Never run those after timeout, and never flood the synchronous log. */
    if(s&&(s->timed_out||s->suspended)){
        JS_FreeValue(ctx,e);return;
    }
    int log_stack=s&&s->log_count<32;
    size_t len=0;const char *message=JS_ToCStringLen(ctx,&len,e);
    if(message){web_script_report(JS_GetContextOpaque(ctx),"error",message,len);JS_FreeCString(ctx,message);}
    else {JSValue nested=JS_GetException(ctx);JS_FreeValue(ctx,nested);
        web_script_report(JS_GetContextOpaque(ctx),"error","JavaScript exception",20);}
    /* Preserve the source URL and line number in stderr without replacing the
     * short diagnostic with a generic secondary exception. */
    if(log_stack&&JS_IsObject(e)&&!web_script_budget_expired(s)){
        JSValue stack=JS_GetPropertyStr(ctx,e,"stack");
        if(!JS_IsException(stack)){
            const char *trace=JS_ToCString(ctx,stack);
            if(trace){fprintf(stderr,"[browser JS stack] %.2048s\n",trace);JS_FreeCString(ctx,trace);}
            else {JSValue nested=JS_GetException(ctx);JS_FreeValue(ctx,nested);}
        }else{JSValue nested=JS_GetException(ctx);JS_FreeValue(ctx,nested);}
        JS_FreeValue(ctx,stack);
    }
    JS_FreeValue(ctx,e);
}
static int module_seen(web_script_t *s,const char *name) {
    for(unsigned i=0;i<s->module_count;i++)if(!strcmp(s->module_names[i],name))return 1;
    return 0;
}
static int module_record(web_script_t *s,const char *name,size_t bytes) {
    if(s->module_count>=WEB_JS_MODULES || bytes>4u*1024u*1024u-s->module_bytes)return -1;
    char *copy=strdup(name);if(!copy)return -1;
    s->module_names[s->module_count++]=copy;s->module_bytes+=bytes;return 0;
}
static char *module_normalize(JSContext *ctx,const char *base,const char *name,void *opaque) {
    web_script_t *s=opaque;
    if(!s->base || !name || !*name ||
       (strncmp(name,"./",2) && strncmp(name,"../",3) && name[0]!='/' &&
        strncasecmp(name,"http://",7) && strncasecmp(name,"https://",8))) {
        JS_ThrowTypeError(ctx,"only same-origin URL module specifiers are supported");return NULL;
    }
    char *url=web_url(base,name);
    if(!url || !web_same_origin(s->base,url)) {
        free(url);JS_ThrowTypeError(ctx,"cross-origin module blocked");return NULL;
    }
    char *result=js_strdup(ctx,url);free(url);return result;
}
static int import_attributes(JSContext *ctx,void *opaque,JSValueConst attributes) {
    (void)opaque;
    if(JS_IsUndefined(attributes) || JS_IsNull(attributes))return 0;
    JSPropertyEnum *props=NULL;uint32_t count=0;
    if(JS_GetOwnPropertyNames(ctx,&props,&count,attributes,JS_GPN_STRING_MASK)<0)return -1;
    JS_FreePropertyEnum(ctx,props,count);
    if(!count)return 0;
    JS_ThrowTypeError(ctx,"module import attributes unsupported");return -1;
}
static int module_meta(JSContext *ctx,JSModuleDef *m,const char *name) {
    JSValue meta=JS_GetImportMeta(ctx,m);
    if(JS_IsException(meta))return -1;
    int rc=JS_SetPropertyStr(ctx,meta,"url",JS_NewString(ctx,name));
    JS_FreeValue(ctx,meta);return rc;
}
static JSModuleDef *module_loader(JSContext *ctx,const char *name,void *opaque,JSValueConst attributes) {
    web_script_t *s=opaque;
    if(import_attributes(ctx,opaque,attributes))return NULL;
    /* Only initial page loading may perform I/O. The GUI thread never
     * fetches a new module synchronously in a later event or timer. */
    if(!s->module_loading || !s->session || !s->base || !web_same_origin(s->base,name) ||
       !web_csp_allow(s->csp,CSP_SCRIPT,s->base,name,NULL,0,NULL,0) ||
       s->module_count>=WEB_JS_MODULES || interrupt(s->rt,s)) {
        JS_ThrowTypeError(ctx,"module unavailable outside bounded document loading");return NULL;
    }
    uint64_t before=web_script_now();
    web_response_t r={0};
    int rc=web_session_resource(s->session,s->base,name,WEB_RESOURCE_SCRIPT,s->cancel,&r);
    uint64_t after=web_script_now();
    if(after!=UINT64_MAX && before!=UINT64_MAX && after>=before &&
       s->deadline<=UINT64_MAX-(after-before))s->deadline+=after-before;
    if(rc || module_record(s,name,r.size)) {
        web_response_free(&r);JS_ThrowTypeError(ctx,"module download or budget failed");return NULL;
    }
    JSValue v=JS_Eval(ctx,r.body,r.size,name,JS_EVAL_TYPE_MODULE|JS_EVAL_FLAG_COMPILE_ONLY);
    web_response_free(&r);
    if(JS_IsException(v))return NULL;
    JSModuleDef *m=JS_VALUE_GET_PTR(v);
    if(module_meta(ctx,m,name)<0){JS_FreeValue(ctx,v);return NULL;}
    /* QuickJS retains the compiled module in its module registry. */
    JS_FreeValue(ctx,v);return m;
}
static void report_value(JSContext *ctx,JSValueConst v) {
    size_t n=0;const char *text=JS_ToCStringLen(ctx,&n,v);
    if(text){web_script_report(JS_GetContextOpaque(ctx),"error",text,n);JS_FreeCString(ctx,text);}
    else clear_exception(ctx);
}
static void poll_modules(web_script_t *s) {
    for(unsigned i=0;i<s->module_pending_count;) {
        JSValue p=s->module_pending[i];JSPromiseStateEnum state=JS_PromiseState(s->ctx,p);
        if(state==JS_PROMISE_PENDING){i++;continue;}
        if(state==JS_PROMISE_REJECTED){JSValue reason=JS_PromiseResult(s->ctx,p);
            report_value(s->ctx,reason);JS_FreeValue(s->ctx,reason);s->callback_errors++;}
        JS_FreeValue(s->ctx,p);
        s->module_pending[i]=s->module_pending[--s->module_pending_count];
    }
}
web_script_t *web_script_create(lxb_html_document_t *dom,const char *base,const web_csp_t *csp) {
    web_script_t *s=calloc(1,sizeof(*s));
    if(!s) { fprintf(stderr,"[browser JS init] script allocation failed\n"); return NULL; }
    const char *stage="base URL allocation";
    s->pump=JS_UNDEFINED; s->dispatch=JS_UNDEFINED; s->dom_types=JS_UNDEFINED; s->viewport=1024;
    s->base=base?strdup(base):NULL;
    if(base && !s->base) goto fail;
    stage="QuickJS runtime";
    s->dom=dom;s->csp=csp; s->deadline=UINT64_MAX; s->interrupt_fuel=WEB_JS_INTERRUPT_FUEL; s->rt=JS_NewRuntime();
    if(!s->rt) goto fail;
    JS_SetMemoryLimit(s->rt,32u*1024u*1024u);
    stack_guard(s);
    JS_SetCanBlock(s->rt,0);
    JS_SetInterruptHandler(s->rt,interrupt,s);
    JS_SetModuleLoaderFunc2(s->rt,module_normalize,module_loader,import_attributes,s);
    stage="QuickJS context";
    s->ctx=JS_NewContext(s->rt);
    if(!s->ctx) goto fail;
    JS_SetContextOpaque(s->ctx,s);
    JS_SetDynamicCodeAllowed(s->ctx,web_csp_allow(csp,CSP_EVAL,base,NULL,NULL,0,NULL,0));
    stage="DOM bindings";
    reset_budget(s,web_script_now(),500);
    if(web_dom_install(s)) goto fail;
    stage="Web API bootstrap";
    if(web_api_install(s)) goto fail;
    return s;
fail:
    fprintf(stderr,"[browser JS init] %s failed\n",stage);
    if(s->ctx) clear_exception(s->ctx);
    web_script_destroy(s); return NULL;
}
void web_script_destroy(web_script_t *s) {
    if(!s) return;
    web_document_geometry_clear(s);
    web_document_computed_clear(s);
    if(s->rt) JS_UpdateStackTop(s->rt);
    if(s->ctx) {
        web_dynamic_destroy(s);
        web_api_destroy(s);
        JS_FreeValue(s->ctx,s->dom_types);
        for(unsigned i=0;i<s->module_pending_count;i++)JS_FreeValue(s->ctx,s->module_pending[i]);
        for(size_t i=0;i<s->wrapper_capacity;i++)if(s->wrappers[i].node)JS_FreeValue(s->ctx,s->wrappers[i].value);
        js_free(s->ctx,s->wrappers);
        JS_FreeContext(s->ctx);
    }
    if(s->rt) JS_FreeRuntime(s->rt);
    for(unsigned i=0;i<s->module_count;i++)free(s->module_names[i]);
    free(s->base); free(s);
}
static int evaluate(web_script_t *s,const char *source,size_t n,const int *cancel,const char *name,int module) {
    if(!s || s->suspended || !source || n>WEB_RESOURCE_BODY_MAX) return -1;
    if(s->ui_turn&&web_script_budget_expired(s))return -1;
    const int *previous_cancel=s->cancel;
    if(!cancel)cancel=previous_cancel;
    if(cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE)) return -1;
    if(module && (!name || module_seen(s,name)))return name?0:-1;
    if(module && module_record(s,name,n))return -1;
    uint64_t start=web_script_now();
    if(start==UINT64_MAX) return -1;
    char *input=malloc(n+1);
    if(!input) return -1;
    memcpy(input,source,n); input[n]=0;
    stack_guard(s);
    if(!s->ui_turn)reset_budget(s,start,200);
    s->cancel=cancel;
    s->module_loading=module;
    JSValue v=JS_Eval(s->ctx,input,n,name?name:"document-script.js",
                      module?(JS_EVAL_TYPE_MODULE|JS_EVAL_FLAG_COMPILE_ONLY):JS_EVAL_TYPE_GLOBAL);
    free(input);
    if(module && !JS_IsException(v)) {
        JSModuleDef *m=JS_VALUE_GET_PTR(v);
        if(module_meta(s->ctx,m,name)<0){JS_FreeValue(s->ctx,v);v=JS_EXCEPTION;}
        else v=JS_EvalFunction(s->ctx,v);
    }
    s->current_script=NULL; /* currentScript is not visible to queued microtasks */
    int failed=JS_IsException(v);
    if(failed) clear_exception(s->ctx);
    /* A bounded initial microtask checkpoint, not a complete web event loop. */
    JSContext *ctx=NULL;
    while(!failed&&JS_IsJobPending(s->rt)) {
        if(web_script_now()>=s->soft_deadline)break;
        if(web_script_budget_expired(s)){failed=1;break;}
        int r=JS_ExecutePendingJob(s->rt,&ctx);
        if(r<0) { if(ctx) clear_exception(ctx); failed=1; }
        if(r<=0) break;
        /* Remaining microtasks are resumed by the event loop. */
    }
    if(module && !failed) {
        JSPromiseStateEnum state=JS_PromiseState(s->ctx,v);
        if(state==JS_PROMISE_REJECTED){JSValue reason=JS_PromiseResult(s->ctx,v);
            report_value(s->ctx,reason);JS_FreeValue(s->ctx,reason);failed=1;}
        else if(state==JS_PROMISE_PENDING && s->module_pending_count<WEB_JS_MODULES) {
            s->module_pending[s->module_pending_count++]=v;v=JS_UNDEFINED;
        }
    }
    JS_FreeValue(s->ctx,v);
    s->module_loading=0;s->cancel=previous_cancel;s->wake_at=0;
    if(s->loading_document){uint64_t end=web_script_now();if(end!=UINT64_MAX&&end>=start)s->initial_js_ms+=end-start;}
    if(!s->ui_turn)finish_budget(s);
    return failed?-1:0;
}

int web_script_eval_named(web_script_t *s,const char *source,size_t n,const int *cancel,const char *name) {
    return evaluate(s,source,n,cancel,name,0);
}
int web_script_eval_module(web_script_t *s,const char *source,size_t n,const int *cancel,const char *name) {
    return evaluate(s,source,n,cancel,name,1);
}
int web_script_eval(web_script_t *s,const char *source,size_t n,const int *cancel) {
    return web_script_eval_named(s,source,n,cancel,NULL);
}

/* Every task gets the same execution budget as evaluation. No network I/O
 * occurs on the JS owning thread; completion callbacks are delivered here. */
static void begin_task(web_script_t *s) {
    stack_guard(s);
    uint64_t now=web_script_now();
    reset_budget(s,now,WEB_JS_UI_HARD_MS);
    s->soft_deadline=now==UINT64_MAX?now:now+WEB_JS_UI_SLICE_MS;
}
static int checkpoint(web_script_t *s) {
    while(JS_IsJobPending(s->rt)){
        /* Yield at a safe VM boundary without treating ordinary work as a
         * timeout. The next pump resumes the very same QuickJS job queue. */
        if(web_script_now()>=s->soft_deadline)break;
        if(web_script_budget_expired(s))return -1;
        JSContext *ctx=NULL;
        int rc=JS_ExecutePendingJob(s->rt,&ctx);
        if(rc>0)s->wake_at=0;
        if(rc<0){if(ctx)clear_exception(ctx);return -1;}
        if(!rc)break;
    }
    s->job_backlog=JS_IsJobPending(s->rt)!=0;
    return s->timed_out?-1:0;
}
/* This runs only on the serialized document owner. No idle VM entries and
 * no fixed 20ms UI timer for pages with no actual work. */
int web_script_wait(web_script_t *s){
    if(!s||s->suspended)return -1;
    uint64_t now=web_script_now();
    if(now==UINT64_MAX)return 200;
    uint64_t due=s->wake_at;
    int pending=JS_IsJobPending(s->rt)||web_dynamic_pending(s)||s->module_pending_count||s->network_head;
    for(unsigned i=0;i<WEB_JS_REQUESTS&&!pending;i++)pending=s->network[i].active;
    if(pending&&due>now)due=now;
    if(due==UINT64_MAX)return -1;
    if(due<s->next_pump)due=s->next_pump;
    if(due<=now)return 0;
    uint64_t delta=due-now;return delta>2147483647u?2147483647:(int)delta;
}
int web_script_pump(web_script_t *s) {
    if(!s||s->suspended||web_script_wait(s)!=0)return 0;
    uint64_t now=web_script_now();
    if(now!=UINT64_MAX&&now<s->next_pump)return 0;
    s->next_pump=now==UINT64_MAX?0:now+WEB_JS_PUMP_INTERVAL;
    begin_task(s);s->ui_turn=1;
    int rc=0;
    /* A microtask checkpoint precedes the next task source. Pending jobs
     * survive the soft slice; the GUI gets a chance to render/input. */
    if(checkpoint(s))rc=-1;
    if(!s->job_backlog&&!s->timed_out&&web_script_now()<s->soft_deadline){
        unsigned source=s->task_source++%3;
        if(source==0&&web_dynamic_pending(s))web_dynamic_pump(s);
        else if(source==1&&(s->network_head||s->network[0].active||s->network[1].active||s->network[2].active||s->network[3].active))web_api_network_poll(s);
        else {
        JSValue v=JS_Call(s->ctx,s->pump,JS_UNDEFINED,0,NULL);
        if(JS_IsException(v)){clear_exception(s->ctx);rc=-1;s->wake_at=now+200;}
        else if(JS_IsNull(v)||JS_IsUndefined(v))s->wake_at=UINT64_MAX;
        else {
            double due=0;
            if(JS_ToFloat64(s->ctx,&due,v)||!(due>=0&&due<9007199254740991.0)){
                s->wake_at=now+200;rc=-1;
            }else s->wake_at=(uint64_t)due;
        }
        JS_FreeValue(s->ctx,v);
        }
    }
    if(!s->timed_out&&checkpoint(s))rc=-1;
    if(!s->timed_out&&web_script_now()<s->soft_deadline)poll_modules(s);
    s->ui_turn=0;finish_budget(s);
    if(!s->timed_out&&s->job_backlog){
        uint64_t end=web_script_now();if(end!=UINT64_MAX)s->next_pump=end+1;
    }
    if(s->timed_out){
        /* Back off even when GUI events continuously wake the app. */
        now=web_script_now();if(now!=UINT64_MAX){s->next_pump=now+200;s->wake_at=now+200;}
        rc=-1;
    }
    return rc;
}
int web_script_dispatch(web_script_t *s,lxb_dom_node_t *node,const char *type) {
    if(!s||!node||s->suspended||(s->cancel&&__atomic_load_n(s->cancel,__ATOMIC_ACQUIRE)))return 0;
    int nested=s->ui_turn;
    if(!nested)begin_task(s);
    if(web_script_budget_expired(s))return 0;
    JSValue args[2]={web_dom_wrap(s->ctx,node),JS_NewString(s->ctx,type)};
    int prevented=0;
    if(!JS_IsException(args[0])&&!JS_IsException(args[1])){
        JSValue v=JS_Call(s->ctx,s->dispatch,JS_UNDEFINED,2,args);
        if(JS_IsException(v))clear_exception(s->ctx);
        else prevented=JS_ToBool(s->ctx,v)==0;
        JS_FreeValue(s->ctx,v);
    }else clear_exception(s->ctx);
    JS_FreeValue(s->ctx,args[0]);JS_FreeValue(s->ctx,args[1]);
    if(!web_script_budget_expired(s))checkpoint(s);
    if(!nested)finish_budget(s);
    s->wake_at=0;
    return prevented;
}
