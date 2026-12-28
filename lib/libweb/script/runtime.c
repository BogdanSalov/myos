/* QuickJS core only: no std/os modules or native module loader. */
#include "script.h"
#include <stdlib.h>
#include <string.h>

static uint64_t now_ms(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC,&ts)) return UINT64_MAX;
    return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}
static int interrupt(JSRuntime *rt,void *opaque) {
    (void)rt;
    web_script_t *s=opaque;
    return (s->cancel && __atomic_load_n(s->cancel,__ATOMIC_ACQUIRE)) || now_ms()>=s->deadline;
}
static void clear_exception(JSContext *ctx) {
    JSValue e=JS_GetException(ctx); JS_FreeValue(ctx,e);
}
web_script_t *web_script_create(lxb_html_document_t *dom) {
    web_script_t *s=calloc(1,sizeof(*s));
    if(!s) return NULL;
    s->dom=dom; s->deadline=UINT64_MAX; s->rt=JS_NewRuntime();
    if(!s->rt) goto fail;
    JS_SetMemoryLimit(s->rt,32u*1024u*1024u);
    JS_SetMaxStackSize(s->rt,64u*1024u);
    JS_SetCanBlock(s->rt,0);
    JS_SetInterruptHandler(s->rt,interrupt,s);
    s->ctx=JS_NewContext(s->rt);
    if(!s->ctx) goto fail;
    JS_SetContextOpaque(s->ctx,s);
    if(web_dom_install(s)) goto fail;
    return s;
fail:
    web_script_destroy(s); return NULL;
}
void web_script_destroy(web_script_t *s) {
    if(!s) return;
    if(s->rt) JS_UpdateStackTop(s->rt);
    if(s->ctx) {
        for(size_t i=0;i<s->count;i++) JS_FreeValue(s->ctx,s->wrappers[i].value);
        JS_FreeContext(s->ctx);
    }
    if(s->rt) JS_FreeRuntime(s->rt);
    free(s);
}
int web_script_eval(web_script_t *s,const char *source,size_t n,const int *cancel) {
    if(!s || !source || n>WEB_RESOURCE_BODY_MAX) return -1;
    if(cancel && __atomic_load_n(cancel,__ATOMIC_ACQUIRE)) return -1;
    uint64_t start=now_ms();
    if(start==UINT64_MAX) return -1;
    char *input=malloc(n+1);
    if(!input) return -1;
    memcpy(input,source,n); input[n]=0;
    JS_UpdateStackTop(s->rt);
    s->deadline=start+200; s->cancel=cancel;
    JSValue v=JS_Eval(s->ctx,input,n,"document-script.js",JS_EVAL_TYPE_GLOBAL);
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
