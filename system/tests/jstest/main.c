#include <quickjs/quickjs.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

static int interrupt(JSRuntime *rt,void *opaque) {
    (void)rt;
    unsigned *ticks=opaque;
    return ++*ticks>10;
}
int main(void) {
    JSRuntime *rt=JS_NewRuntime();
    if(!rt) return 1;
    JS_SetMemoryLimit(rt,16u*1024u*1024u);
    JS_SetMaxStackSize(rt,64u*1024u);
    JSContext *ctx=JS_NewContext(rt);
    if(!ctx) { JS_FreeRuntime(rt); return 1; }
    const char *src="JSON.stringify([1,2,3].map(x=>x*2))";
    JSValue v=JS_Eval(ctx,src,strlen(src),"test.js",JS_EVAL_TYPE_GLOBAL);
    const char *s=JS_ToCString(ctx,v);
    int ok=s && !strcmp(s,"[2,4,6]");
    if(s) JS_FreeCString(ctx,s);
    JS_FreeValue(ctx,v);
    unsigned ticks=0;
    JS_SetInterruptHandler(rt,interrupt,&ticks);
    src="for(;;) {}";
    v=JS_Eval(ctx,src,strlen(src),"interrupt.js",JS_EVAL_TYPE_GLOBAL);
    ok=ok && JS_IsException(v);
    if(JS_IsException(v)) { JSValue e=JS_GetException(ctx); JS_FreeValue(ctx,e); }
    JS_FreeValue(ctx,v);
    JS_FreeContext(ctx); JS_FreeRuntime(rt);
    puts(ok?"jstest: OK":"jstest: FAILED");
    return ok?0:1;
}
