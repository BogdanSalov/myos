/* QuickJS core only: no std/os modules or native module loader. */
#include "script.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

uint64_t web_script_now(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC,&ts)) return UINT64_MAX;
    return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}
static int interrupt(JSRuntime *rt,void *opaque) {
    (void)rt;
    web_script_t *s=opaque;
    return (s->cancel && __atomic_load_n(s->cancel,__ATOMIC_ACQUIRE)) || web_script_now()>=s->deadline;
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
    size_t len=0;const char *message=JS_ToCStringLen(ctx,&len,e);
    if(message){web_script_report(JS_GetContextOpaque(ctx),"error",message,len);JS_FreeCString(ctx,message);}
    else {JSValue nested=JS_GetException(ctx);JS_FreeValue(ctx,nested);
        web_script_report(JS_GetContextOpaque(ctx),"error","JavaScript exception",20);}
    JS_FreeValue(ctx,e);
}
web_script_t *web_script_create(lxb_html_document_t *dom,const char *base) {
    web_script_t *s=calloc(1,sizeof(*s));
    if(!s) return NULL;
    s->pump=JS_UNDEFINED; s->dispatch=JS_UNDEFINED; s->viewport=1024;
    s->base=base?strdup(base):NULL;
    if(base && !s->base) goto fail;
    s->dom=dom; s->deadline=UINT64_MAX; s->rt=JS_NewRuntime();
    if(!s->rt) goto fail;
    JS_SetMemoryLimit(s->rt,32u*1024u*1024u);
    JS_SetMaxStackSize(s->rt,64u*1024u);
    JS_SetCanBlock(s->rt,0);
    JS_SetInterruptHandler(s->rt,interrupt,s);
    s->ctx=JS_NewContext(s->rt);
    if(!s->ctx) goto fail;
    JS_SetContextOpaque(s->ctx,s);
    if(web_dom_install(s) || web_api_install(s)) goto fail;
    return s;
fail:
    web_script_destroy(s); return NULL;
}
void web_script_destroy(web_script_t *s) {
    if(!s) return;
    if(s->rt) JS_UpdateStackTop(s->rt);
    if(s->ctx) {
        web_api_destroy(s);
        for(size_t i=0;i<s->count;i++) JS_FreeValue(s->ctx,s->wrappers[i].value);
        JS_FreeContext(s->ctx);
    }
    if(s->rt) JS_FreeRuntime(s->rt);
    free(s->base); free(s);
}
int web_script_eval_named(web_script_t *s,const char *source,size_t n,const int *cancel,const char *name) {
    if(!s || !source || n>WEB_RESOURCE_BODY_MAX) return -1;
    if(cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE)) return -1;
    uint64_t start=web_script_now();
    if(start==UINT64_MAX) return -1;
    char *input=malloc(n+1);
    if(!input) return -1;
    memcpy(input,source,n); input[n]=0;
    JS_UpdateStackTop(s->rt);
    s->deadline=start+200; s->cancel=cancel;
    JSValue v=JS_Eval(s->ctx,input,n,name?name:"document-script.js",JS_EVAL_TYPE_GLOBAL);
    free(input);
    int failed=JS_IsException(v);
    if(failed) clear_exception(s->ctx);
    JS_FreeValue(s->ctx,v);
    /* A bounded initial microtask checkpoint, not a complete web event loop. */
    JSContext *ctx=NULL;
    for(unsigned i=0;i<64 && !failed;i++) {
        if(interrupt(s->rt,s)) { failed=1; break; }
        int r=JS_ExecutePendingJob(s->rt,&ctx);
        if(r<0) { if(ctx) clear_exception(ctx); failed=1; }
        if(r<=0) break;
        if(i==63) failed=1;
    }
    s->cancel=NULL;
    return failed?-1:0;
}

int web_script_eval(web_script_t *s,const char *source,size_t n,const int *cancel) {
    return web_script_eval_named(s,source,n,cancel,NULL);
}

/* Every task gets the same execution budget as evaluation. No network I/O
 * occurs on the JS owning thread; completion callbacks are delivered here. */
static void begin_task(web_script_t *s) {
    JS_UpdateStackTop(s->rt);
    uint64_t now=web_script_now();
    s->deadline=now==UINT64_MAX?now:now+50;
}
static int checkpoint(web_script_t *s) {
    for(unsigned i=0;i<64;i++) {
        if(interrupt(s->rt,s)) return -1;
        JSContext *ctx=NULL;
        int rc=JS_ExecutePendingJob(s->rt,&ctx);
        if(rc<0) { if(ctx) clear_exception(ctx); return -1; }
        if(!rc) return 0;
    }
    return 0;
}
int web_script_pump(web_script_t *s) {
    if(!s) return 0;
    begin_task(s);
    web_api_network_poll(s);
    JSValue v=JS_Call(s->ctx,s->pump,JS_UNDEFINED,0,NULL);
    int rc=JS_IsException(v)?-1:0;
    if(rc) clear_exception(s->ctx);
    JS_FreeValue(s->ctx,v);
    if(checkpoint(s)) rc=-1;
    return rc;
}
int web_script_dispatch(web_script_t *s,lxb_dom_node_t *node,const char *type) {
    if(!s || !node) return 0;
    begin_task(s);
    JSValue args[2]={web_dom_wrap(s->ctx,node),JS_NewString(s->ctx,type)};
    int prevented=0;
    if(!JS_IsException(args[0]) && !JS_IsException(args[1])) {
        JSValue v=JS_Call(s->ctx,s->dispatch,JS_UNDEFINED,2,args);
        if(JS_IsException(v)) clear_exception(s->ctx);
        else prevented=JS_ToBool(s->ctx,v)==0;
        JS_FreeValue(s->ctx,v);
    } else clear_exception(s->ctx);
    JS_FreeValue(s->ctx,args[0]); JS_FreeValue(s->ctx,args[1]);
    checkpoint(s);
    return prevented;
}
