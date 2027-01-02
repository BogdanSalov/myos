/* WebAssembly for scripts: modules, memories, tables, globals, instances and
 * functions as objects over wasm/. Their interfaces are js/wasm.js; an
 * object here is the inside of one there. Interface: core.h.
 *
 * References inside WebAssembly: a function is the address of its
 * wasm_func_t, a value of JavaScript its number in `refs`, which keeps it
 * until the outermost call returns. Tables and globals keep the values. */
#include "core.h"
#include "../wasm/wasm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FN(name) static WEB_FN(name)
#define STACK_SLOTS (1u<<20)
struct web_wasm { wasm_machine_t m; JSContext *c; web_heap_t *heap; wasm_slot_t *top; JSValue *refs; size_t ref_count,ref_capacity; };
typedef struct { wasm_memory_t m; int refs; } memory_t; /* its object and the ArrayBuffer over it */
enum { MODULE, MEMORY, TABLE, GLOBAL, INSTANCE };
/* keep: of a table for each element, of a global its value, of a memory the ArrayBuffer, of an instance all it uses */
typedef struct { int kind; void *x; JSValue *keep; size_t keep_count,keep_capacity; } thing_t;
static JSClassID thing_class,func_class;
#define OBJECT(p) JS_MKPTR(JS_TAG_OBJECT,(p))

/* ---- life ---- */
static void memory_drop(memory_t *m){if(!__atomic_sub_fetch(&m->refs,1,__ATOMIC_ACQ_REL)){free(m->m.v);free(m);}}
static void thing_free(JSRuntime *rt,JSValue v){
    thing_t *t=JS_GetOpaque(v,thing_class);if(!t)return;
    for(size_t i=0;i<t->keep_count;i++)JS_FreeValueRT(rt,t->keep[i]);
    free(t->keep);
    if(t->kind==MODULE)wasm_module_free(t->x);
    else if(t->kind==MEMORY&&t->x)memory_drop(t->x);
    else if(t->kind==TABLE&&t->x){free(((wasm_table_t *)t->x)->v);free(t->x);}
    else if(t->kind==INSTANCE&&t->x){wasm_instance_t *o=t->x;wasm_module_free(o->module);free(o->funcs);free(o->own);free(o->tables);free(o->globals);free(o->dropped_elems);free(o->dropped_datas);free(o);}
    else if(t->kind==GLOBAL)free(t->x);
    free(t);
}
static void thing_mark(JSRuntime *rt,JSValueConst v,JS_MarkFunc *f){thing_t *t=JS_GetOpaque(v,thing_class);if(t)for(size_t i=0;i<t->keep_count;i++)JS_MarkValue(rt,t->keep[i],f);}
/* A function that scripts see: it keeps its instance, and the instance keeps it, so there is one object for each. */
typedef struct { wasm_func_t *f; JSValue instance; } shown_t;
static void func_free(JSRuntime *rt,JSValue v){shown_t *k=JS_GetOpaque(v,func_class);if(k){JS_FreeValueRT(rt,k->instance);free(k);}} /* the instance may be gone already */
static void func_mark(JSRuntime *rt,JSValueConst v,JS_MarkFunc *f){shown_t *k=JS_GetOpaque(v,func_class);if(k)JS_MarkValue(rt,k->instance,f);}
static wasm_func_t *func_of(JSValueConst v){shown_t *k=JS_GetOpaque(v,func_class);return k?k->f:NULL;}
static JSValue func_call(JSContext *c,JSValueConst fn,JSValueConst self,int n,JSValueConst *a,int flags);
static JSValue thing_new(JSContext *c,int kind,void *x){
    thing_t *t=calloc(1,sizeof(*t));JSValue v=t?JS_NewObjectClass(c,(int)thing_class):JS_ThrowOutOfMemory(c);if(JS_IsException(v)){free(t);return v;}
    t->kind=kind;t->x=x;JS_SetOpaque(v,t);return v;
}
static void *thing_of(JSValueConst v,int kind){thing_t *t=JS_GetOpaque(v,thing_class);return t&&t->kind==kind?t->x:NULL;}
static int keep(thing_t *t,JSValue v){if(WEB_GROW(t->keep,t->keep_capacity,t->keep_count+1))return 1;t->keep[t->keep_count++]=v;return 0;}
/* ---- values ---- */
static uint64_t hold(struct web_wasm *w,JSValue v){if(WEB_GROW(w->refs,w->ref_capacity,w->ref_count+1)){JS_FreeValue(w->c,v);return 0;}w->refs[w->ref_count++]=v;return w->ref_count;}
static JSValue ref_js(struct web_wasm *w,wasm_slot_t v){return v.l&&v.l<=w->ref_count?JS_DupValue(w->c,w->refs[v.l-1]):JS_NULL;}
static JSValue func_js(JSContext *c,wasm_func_t *k){
    if(!k)return JS_NULL;
    if(k->object)return JS_DupValue(c,OBJECT(k->object));
    JSValue g=JS_GetGlobalObject(c),f=JS_GetPropertyStr(c,g,"Function"),p=JS_GetPropertyStr(c,f,"prototype"),v=JS_NewObjectProtoClass(c,p,func_class);JS_FreeValue(c,g);JS_FreeValue(c,f);JS_FreeValue(c,p);if(JS_IsException(v))return v;
    wasm_instance_t *o=k->inst;uint32_t i=0;while(i<o->module->func_count&&o->funcs[i]!=k)i++;
    char name[16];snprintf(name,sizeof(name),"%u",i);JS_DefinePropertyValueStr(c,v,"name",JS_NewString(c,name),JS_PROP_CONFIGURABLE);JS_DefinePropertyValueStr(c,v,"length",JS_NewInt32(c,(int)k->type->params),JS_PROP_CONFIGURABLE);
    shown_t *s=malloc(sizeof(*s));if(!s){JS_FreeValue(c,v);return JS_ThrowOutOfMemory(c);}
    *s=(shown_t){k,JS_DupValue(c,OBJECT(o->owner))};k->object=JS_VALUE_GET_PTR(v);JS_SetOpaque(v,s);keep(JS_GetOpaque(OBJECT(o->owner),thing_class),JS_DupValue(c,v));return v;
}
static int to_wasm(struct web_wasm *w,JSContext *c,uint8_t type,JSValueConst v,wasm_slot_t *o){
    double d;o->l=0;
    switch(type){
    case WASM_I32:return JS_ToInt32(c,&o->s,v);case WASM_I64:return JS_ToBigInt64(c,&o->sl,v);
    case WASM_F32:if(JS_ToFloat64(c,&d,v))return 1;o->f=(float)d;return 0;case WASM_F64:return JS_ToFloat64(c,&o->d,v);
    case WASM_EXTERN:if(!JS_IsNull(v))o->l=hold(w,JS_DupValue(c,v));return 0;
    default:if(JS_IsNull(v))return 0;if(!(o->p=func_of(v))){JS_ThrowTypeError(c,"The value is not a function of WebAssembly");return 1;}return 0;
    }
}
static JSValue from_wasm(struct web_wasm *w,JSContext *c,uint8_t type,wasm_slot_t v){
    switch(type){case WASM_I32:return JS_NewInt32(c,v.s);case WASM_I64:return JS_NewBigInt64(c,v.sl);case WASM_F32:return JS_NewFloat64(c,v.f);case WASM_F64:return JS_NewFloat64(c,v.d);case WASM_EXTERN:return ref_js(w,v);default:return func_js(c,v.p);}
}
static JSValue throw_as(JSContext *c,int kind,const char *text){ /* 0 CompileError, 1 LinkError, 2 RuntimeError */
    web_script_t *s=JS_GetContextOpaque(c);JSValue t=JS_NewString(c,text),e=s?JS_CallConstructor(c,s->wasm_errors[kind],1,&t):JS_ThrowTypeError(c,"%s",text);JS_FreeValue(c,t);return JS_IsException(e)?e:JS_Throw(c,e);
}
static JSValue trap(JSContext *c,int t){
    if(t==WASM_THREW)return JS_EXCEPTION;
    if(t==WASM_STACK)return JS_ThrowRangeError(c,"%s",wasm_trap_text(t));
    if(t==WASM_STOPPED){JS_ThrowInternalError(c,"interrupted");JS_SetUncatchableException(c,1);return JS_EXCEPTION;}
    return throw_as(c,2,wasm_trap_text(t));
}
/* ---- what the machine asks ---- */
static struct web_wasm *of(wasm_machine_t *m){return m->ctx;}
static int call_host(wasm_machine_t *m,wasm_func_t *k,wasm_slot_t *at){
    struct web_wasm *w=of(m);JSContext *c=w->c;const wasm_type_t *t=k->type;JSValue v[16],*a=t->params>16?malloc(t->params*sizeof(*a)):v;int bad=0;if(!a){JS_ThrowOutOfMemory(c);return 1;}
    for(uint32_t i=0;i<t->params;i++)a[i]=from_wasm(w,c,t->t[i],at[i]);
    wasm_slot_t *was=w->top;w->top=at+t->params;JSValue r=JS_Call(c,OBJECT(k->host),JS_UNDEFINED,(int)t->params,a);w->top=was;w->c=c;
    for(uint32_t i=0;i<t->params;i++)JS_FreeValue(c,a[i]);
    if(a!=v)free(a);
    if(JS_IsException(r))return 1;
    if(t->results==1)bad=to_wasm(w,c,t->t[t->params],r,at);
    else if(t->results){
        JSValue g=JS_GetGlobalObject(c),A=JS_GetPropertyStr(c,g,"Array"),l;JSAtom from=JS_NewAtom(c,"from");l=JS_Invoke(c,A,from,1,&r);JS_FreeAtom(c,from);JS_FreeValue(c,g);JS_FreeValue(c,A);uint32_t n=0;
        if(JS_IsException(l))bad=1;else{JSValue k2=JS_GetPropertyStr(c,l,"length");JS_ToUint32(c,&n,k2);if(n!=t->results){JS_ThrowTypeError(c,"The function returned %u values instead of %u",n,t->results);bad=1;}}
        for(uint32_t i=0;!bad&&i<n;i++){JSValue x=JS_GetPropertyUint32(c,l,i);bad=to_wasm(w,c,t->t[t->params+i],x,&at[i]);JS_FreeValue(c,x);}
        JS_FreeValue(c,l);
    }
    JS_FreeValue(c,r);return bad;
}
static int stop(wasm_machine_t *m){return web_script_interrupted(JS_GetRuntime(of(m)->c),of(m)->heap);}
static void moved(wasm_machine_t *m,wasm_memory_t *k){thing_t *t=k->owner?JS_GetOpaque(OBJECT(k->owner),thing_class):NULL;if(t&&t->keep_count){JSValue b=t->keep[--t->keep_count];JS_DetachArrayBuffer(of(m)->c,b);JS_FreeValue(of(m)->c,b);}}
/* The value a table or global keeps for a reference, and back. */
static JSValue keeper(struct web_wasm *w,uint8_t type,wasm_slot_t v){if(type==WASM_EXTERN)return ref_js(w,v);wasm_func_t *k=v.p;return k?JS_DupValue(w->c,OBJECT(k->inst->owner)):JS_NULL;}
static void table_get(wasm_machine_t *m,wasm_table_t *t,uint64_t i,wasm_slot_t *o){struct web_wasm *w=of(m);thing_t *k=JS_GetOpaque(OBJECT(t->owner),thing_class);*o=t->v[i];if(!o->l)return;uint64_t r=hold(w,JS_DupValue(w->c,k->keep[i]));if(t->type==WASM_EXTERN)o->l=r;}
static void table_set(wasm_machine_t *m,wasm_table_t *t,uint64_t i,wasm_slot_t v){
    struct web_wasm *w=of(m);thing_t *k=JS_GetOpaque(OBJECT(t->owner),thing_class);if(WEB_GROW(k->keep,k->keep_capacity,t->count))return;
    while(k->keep_count<t->count)k->keep[k->keep_count++]=JS_NULL;
    JSValue old=k->keep[i];k->keep[i]=keeper(w,t->type,v);t->v[i]=v;JS_FreeValue(w->c,old);
}
static void global_get(wasm_machine_t *m,wasm_global_t *g,wasm_slot_t *o){struct web_wasm *w=of(m);*o=g->v;if(!o->l)return;thing_t *k=JS_GetOpaque(OBJECT(g->owner),thing_class);uint64_t r=hold(w,JS_DupValue(w->c,k->keep[0]));if(g->type==WASM_EXTERN)o->l=r;}
static void global_set(wasm_machine_t *m,wasm_global_t *g,wasm_slot_t v){struct web_wasm *w=of(m);thing_t *k=JS_GetOpaque(OBJECT(g->owner),thing_class);JSValue old=k->keep_count?k->keep[0]:JS_NULL,now=keeper(w,g->type,v);if(k->keep_count)k->keep[0]=now;else keep(k,now);g->v=v;JS_FreeValue(w->c,old);}
static struct web_wasm *machine(JSContext *c){
    web_script_t *s=JS_GetContextOpaque(c);if(!s)return NULL;
    struct web_wasm *w=s->heap->wasm;if(!w->m.stack){if(!(w->m.stack=malloc(STACK_SLOTS*sizeof(wasm_slot_t))))return NULL;w->m.end=w->m.stack+STACK_SLOTS;w->top=w->m.stack;}
    w->c=c;return w;
}
static void release(struct web_wasm *w,size_t to){while(w->ref_count>to)JS_FreeValue(w->c,w->refs[--w->ref_count]);}
#define MACHINE struct web_wasm *w=machine(c);if(!w)return JS_ThrowTypeError(c,"The page is gone");size_t mark=w->ref_count
static JSValue func_call(JSContext *c,JSValueConst fn,JSValueConst self,int n,JSValueConst *a,int flags){
    (void)self;if(flags&JS_CALL_FLAG_CONSTRUCTOR)return JS_ThrowTypeError(c,"The function is not a constructor");
    wasm_func_t *k=func_of(fn);JSContext *was=NULL;{web_script_t *s=JS_GetContextOpaque(c);if(s)was=s->heap->wasm->c;}
    MACHINE;const wasm_type_t *t=k->type;wasm_slot_t v[16],*l=t->params>16?malloc(t->params*sizeof(*l)):v;if(!l)return JS_ThrowOutOfMemory(c);
    int bad=0;for(uint32_t i=0;i<t->params&&!bad;i++)bad=to_wasm(w,c,t->t[i],ARG((int)i),&l[i]);
    wasm_slot_t *at=w->top;if(!bad&&at+t->params+t->results+16>w->m.end){JS_ThrowRangeError(c,"%s",wasm_trap_text(WASM_STACK));bad=1;}
    if(!bad)memcpy(at,l,t->params*sizeof(*at));
    if(l!=v)free(l);
    w->c=c;JSValue r=JS_UNDEFINED;int end=bad?WASM_THREW:wasm_run(&w->m,k,at);w->c=c;w->top=at;
    if(end)r=trap(c,end);else if(t->results==1)r=from_wasm(w,c,t->t[t->params],at[0]);else if(t->results){r=JS_NewArray(c);for(uint32_t i=0;i<t->results;i++)JS_SetPropertyUint32(c,r,i,from_wasm(w,c,t->t[t->params+i],at[i]));}
    release(w,mark);if(was)w->c=was;
    return r;
}
/* ---- for wasm.js ---- */
static const char *const kinds[]={"function","table","memory","global"};
static const char *type_text(uint8_t t){return t==WASM_I32?"i32":t==WASM_I64?"i64":t==WASM_F32?"f32":t==WASM_F64?"f64":t==WASM_EXTERN?"externref":"anyfunc";}
static uint8_t type_named(JSContext *c,JSValueConst v){const char *t=JS_ToCString(c,v);uint8_t r=0;if(t)r=!strcmp(t,"i32")?WASM_I32:!strcmp(t,"i64")?WASM_I64:!strcmp(t,"f32")?WASM_F32:!strcmp(t,"f64")?WASM_F64:!strcmp(t,"externref")?WASM_EXTERN:!strcmp(t,"anyfunc")||!strcmp(t,"funcref")?WASM_FUNC:0;JS_FreeCString(c,t);return r;} /* 0: no type */
static JSValue name_js(JSContext *c,wasm_name_t n){return JS_NewStringLen(c,(const char *)n.v,n.n);}
FN(errors){WEB_SCRIPT(c);for(int i=0;i<3;i++){JS_FreeValue(c,s->wasm_errors[i]);s->wasm_errors[i]=JS_DupValue(c,ARG(i));}return JS_UNDEFINED;}
static int allowed(web_page_t *p){web_csp_ask_t q={0};return web_csp_allow(&p->csp,CSP_WASM,p->url,&q);}
FN(module_new){ /* (bytes, only check) */
    WEB_SCRIPT(c);size_t k;uint8_t *b=web_bytes(c,ARG(0),&k);char e[200]="";if(!b)return JS_ThrowTypeError(c,"The argument is not bytes");
    int check=JS_ToBool(c,ARG(1))>0;if(!check&&!allowed(p))return throw_as(c,0,"The policy of the page doesn't allow WebAssembly");
    wasm_module_t *m=wasm_compile(b,k,e,sizeof(e));if(check){wasm_module_free(m);return JS_NewBool(c,m!=NULL);}
    return m?thing_new(c,MODULE,m):throw_as(c,0,e);
}
FN(module_bytes){(void)self;wasm_module_t *m=thing_of(ARG(0),MODULE);return m?web_buffer(c,m->bytes,m->size):JS_UNDEFINED;}
FN(module_list){ /* (module, imports) -> [module, name, kind...] or [name, kind...] */
    (void)self;wasm_module_t *m=thing_of(ARG(0),MODULE);if(!m)return JS_UNDEFINED;
    JSValue r=JS_NewArray(c);uint32_t k=0;
    if(JS_ToBool(c,ARG(1))>0)for(uint32_t i=0;i<m->import_count;i++){JS_SetPropertyUint32(c,r,k++,name_js(c,m->imports[i].module));JS_SetPropertyUint32(c,r,k++,name_js(c,m->imports[i].name));JS_SetPropertyUint32(c,r,k++,JS_NewString(c,kinds[m->imports[i].kind]));}
    else for(uint32_t i=0;i<m->export_count;i++){JS_SetPropertyUint32(c,r,k++,name_js(c,m->exports[i].name));JS_SetPropertyUint32(c,r,k++,JS_NewString(c,kinds[m->exports[i].kind]));}
    return r;
}
FN(module_custom){(void)self;wasm_module_t *m=thing_of(ARG(0),MODULE);size_t k;const char *t=web_str(c,ARG(1),&k);if(!m||!t){JS_FreeCString(c,t);return JS_EXCEPTION;}JSValue r=JS_NewArray(c);uint32_t o=0;for(uint32_t i=0;i<m->custom_count;i++)if(m->custom[i].name.n==k&&!memcmp(m->custom[i].name.v,t,k))JS_SetPropertyUint32(c,r,o++,web_buffer(c,m->custom[i].body.v,m->custom[i].body.n));JS_FreeCString(c,t);return r;}
static JSValue memory_new(JSContext *c,uint64_t pages,uint64_t max){
    memory_t *m=calloc(1,sizeof(*m));if(!m||pages>WASM_MOST_PAGES||(pages&&!(m->m.v=calloc(pages,WASM_PAGE)))){free(m);return JS_ThrowRangeError(c,"There is no memory for %llu pages",(unsigned long long)pages);}
    m->m.pages=pages;m->m.max=max;m->refs=1;JSValue v=thing_new(c,MEMORY,m);if(!JS_IsException(v))m->m.owner=JS_VALUE_GET_PTR(v);return v;
}
#define SIZE(i,none) ({double d_=web_num(c,ARG(i),-1);d_<0?(none):(uint64_t)d_;})
FN(memory_make){(void)self;return memory_new(c,SIZE(0,0),SIZE(1,WASM_NO_MAX));} /* (pages, most or undefined) */
static void buffer_gone(JSRuntime *rt,void *x,void *v){(void)rt;(void)v;memory_drop(x);}
FN(memory_buffer){
    (void)self;memory_t *m=thing_of(ARG(0),MEMORY);if(!m)return JS_UNDEFINED;thing_t *t=JS_GetOpaque(ARG(0),thing_class);if(t->keep_count)return JS_DupValue(c,t->keep[0]);
    static uint8_t none[8];__atomic_add_fetch(&m->refs,1,__ATOMIC_ACQ_REL);JSValue b=JS_NewArrayBuffer(c,m->m.v?m->m.v:none,m->m.pages*WASM_PAGE,buffer_gone,m,0);if(JS_IsException(b))memory_drop(m);else keep(t,JS_DupValue(c,b));return b;
}
FN(memory_grow){MACHINE;(void)mark;(void)self;memory_t *m=thing_of(ARG(0),MEMORY);if(!m)return JS_UNDEFINED;uint64_t k=SIZE(1,0);int64_t r=wasm_memory_grow(&w->m,&m->m,k);if(r>=0&&!k)moved(&w->m,&m->m);return JS_NewInt64(c,r);} /* -1: it can't; also with 0 the ArrayBuffer is a new one */
static JSValue table_new(JSContext *c,struct web_wasm *w,uint8_t type,uint64_t n,uint64_t max,wasm_slot_t v){
    wasm_table_t *t=calloc(1,sizeof(*t));if(!t)return JS_ThrowOutOfMemory(c);
    t->type=type;t->max=max;JSValue o=thing_new(c,TABLE,t);if(JS_IsException(o)){free(t);return o;}
    t->owner=JS_VALUE_GET_PTR(o);if(wasm_table_grow(&w->m,t,n,v)<0){JS_FreeValue(c,o);return JS_ThrowRangeError(c,"There is no memory for the table");}return o;
}
FN(table_make){MACHINE;(void)self;uint8_t t=type_named(c,ARG(0));wasm_slot_t v={0};if(to_wasm(w,c,t,ARG(3),&v))return JS_EXCEPTION;JSValue r=table_new(c,w,t,SIZE(1,0),SIZE(2,WASM_NO_MAX),v);release(w,mark);return r;} /* (type, size, most, value) */
FN(table_length){(void)self;wasm_table_t *t=thing_of(ARG(0),TABLE);return t?JS_NewInt64(c,(int64_t)t->count):JS_UNDEFINED;}
FN(table_read){MACHINE;(void)self;wasm_table_t *t=thing_of(ARG(0),TABLE);uint64_t i=SIZE(1,UINT64_MAX);if(!t||i>=t->count)return JS_ThrowRangeError(c,"%s",wasm_trap_text(WASM_TABLE_BOUNDS));wasm_slot_t v;table_get(&w->m,t,i,&v);JSValue r=from_wasm(w,c,t->type,v);release(w,mark);return r;}
FN(table_write){MACHINE;(void)self;wasm_table_t *t=thing_of(ARG(0),TABLE);uint64_t i=SIZE(1,UINT64_MAX);wasm_slot_t v;if(!t||to_wasm(w,c,t->type,ARG(2),&v))return JS_EXCEPTION;if(i>=t->count)return JS_ThrowRangeError(c,"%s",wasm_trap_text(WASM_TABLE_BOUNDS));table_set(&w->m,t,i,v);release(w,mark);return JS_UNDEFINED;}
FN(table_more){MACHINE;(void)self;wasm_table_t *t=thing_of(ARG(0),TABLE);wasm_slot_t v;if(!t||to_wasm(w,c,t->type,ARG(2),&v))return JS_EXCEPTION;int64_t r=wasm_table_grow(&w->m,t,SIZE(1,0),v);release(w,mark);return JS_NewInt64(c,r);}
FN(table_type){(void)self;wasm_table_t *t=thing_of(ARG(0),TABLE);return t?JS_NewString(c,type_text(t->type)):JS_UNDEFINED;}
static JSValue global_new(JSContext *c,struct web_wasm *w,uint8_t type,int change,wasm_slot_t v){
    wasm_global_t *g=calloc(1,sizeof(*g));if(!g)return JS_ThrowOutOfMemory(c);
    g->type=type;g->mutable_=(uint8_t)change;JSValue o=thing_new(c,GLOBAL,g);if(JS_IsException(o)){free(g);return o;}
    g->owner=JS_VALUE_GET_PTR(o);if(type==WASM_EXTERN||type==WASM_FUNC)global_set(&w->m,g,v);else g->v=v;return o;
}
FN(global_make){MACHINE;(void)self;uint8_t t=type_named(c,ARG(0));wasm_slot_t v={0};if(!JS_IsUndefined(ARG(2))&&to_wasm(w,c,t,ARG(2),&v))return JS_EXCEPTION;JSValue r=global_new(c,w,t,JS_ToBool(c,ARG(1))>0,v);release(w,mark);return r;} /* (type, changes, value) */
FN(global_read){MACHINE;(void)self;wasm_global_t *g=thing_of(ARG(0),GLOBAL);if(!g)return JS_UNDEFINED;wasm_slot_t v;if(g->type==WASM_EXTERN||g->type==WASM_FUNC)global_get(&w->m,g,&v);else v=g->v;JSValue r=from_wasm(w,c,g->type,v);release(w,mark);return r;}
FN(global_write){MACHINE;(void)self;wasm_global_t *g=thing_of(ARG(0),GLOBAL);if(!g)return JS_UNDEFINED;if(!g->mutable_)return JS_ThrowTypeError(c,"The global doesn't change");wasm_slot_t v;if(to_wasm(w,c,g->type,ARG(1),&v))return JS_EXCEPTION;if(g->type==WASM_EXTERN||g->type==WASM_FUNC)global_set(&w->m,g,v);else g->v=v;release(w,mark);return JS_UNDEFINED;}
/* ---- instances ---- */
static JSValue link_error(JSContext *c,uint32_t i,const wasm_import_t *k,const char *why){char t[300];snprintf(t,sizeof(t),"WebAssembly.Instance(): Import #%u \"%.*s\" \"%.*s\": %s",i,(int)(k->module.n>60?60:k->module.n),k->module.v,(int)(k->name.n>60?60:k->name.n),k->name.v,why);return throw_as(c,1,t);}
static int fits(const wasm_limits_t *want,uint64_t size,uint64_t max){return size>=want->min&&(want->max==WASM_NO_MAX||max<=want->max);}
FN(instance_new){ /* (module, list with a value for each import) */
    MACHINE;(void)self;wasm_module_t *m=thing_of(ARG(0),MODULE);if(!m)return JS_ThrowTypeError(c,"The argument is not a module");
    wasm_instance_t *o=calloc(1,sizeof(*o));if(!o)return JS_ThrowOutOfMemory(c);
    JSValue me=thing_new(c,INSTANCE,o);if(JS_IsException(me)){free(o);return me;}thing_t *t=JS_GetOpaque(me,thing_class);o->owner=JS_VALUE_GET_PTR(me);o->module=m;__atomic_add_fetch(&m->refs,1,__ATOMIC_ACQ_REL);
#define LIST(v,n) (o->v=calloc((size_t)(n)+1,sizeof(*o->v)))
    if(!LIST(funcs,m->func_count)||!LIST(own,m->func_count)||!LIST(tables,m->table_count)||!LIST(globals,m->global_count)||!LIST(dropped_elems,m->elem_count)||!LIST(dropped_datas,m->data_count)){JS_FreeValue(c,me);return JS_ThrowOutOfMemory(c);}
    JSValue r=JS_UNDEFINED;
    for(uint32_t i=0;i<m->import_count&&!JS_IsException(r);i++){
        const wasm_import_t *k=&m->imports[i];JSValue v=JS_GetPropertyUint32(c,ARG(1),i);keep(t,v);
        if(k->kind==WASM_KIND_FUNC){
            if(!JS_IsFunction(c,v)){r=link_error(c,i,k,"function import requires a callable");break;}
            wasm_func_t *f=func_of(v);if(f){if(f->type!=m->funcs[k->index])r=link_error(c,i,k,"imported function does not match the expected type");o->funcs[k->index]=f;}
            else{f=&o->own[k->index];*f=(wasm_func_t){m->funcs[k->index],o,NULL,JS_VALUE_GET_PTR(v),NULL};o->funcs[k->index]=f;}
        }else if(k->kind==WASM_KIND_MEMORY){memory_t *q=thing_of(v,MEMORY);if(!q)r=link_error(c,i,k,"memory import must be a WebAssembly.Memory object");else if(!fits(&m->memory,q->m.pages,q->m.max))r=link_error(c,i,k,"the memory has another size");else o->memory=&q->m;}
        else if(k->kind==WASM_KIND_TABLE){wasm_table_t *q=thing_of(v,TABLE);const wasm_limits_t *l=&m->tables[k->index];if(!q)r=link_error(c,i,k,"table import requires a WebAssembly.Table");else if(q->type!=l->type||!fits(l,q->count,q->max))r=link_error(c,i,k,"the table has another type or size");else o->tables[k->index]=q;}
        else{
            const wasm_global_type_t *g=&m->globals[k->index];wasm_global_t *q=thing_of(v,GLOBAL);
            if(q){if(q->type!=g->type||q->mutable_!=g->mutable_)r=link_error(c,i,k,"imported global does not match the expected type");else o->globals[k->index]=q;continue;}
            wasm_slot_t x;int ok=g->mutable_?0:g->type==WASM_I64?JS_IsBigInt(c,v):g->type==WASM_EXTERN?1:g->type==WASM_FUNC?JS_IsNull(v)||func_of(v)!=NULL:JS_IsNumber(v);
            if(!ok)r=link_error(c,i,k,g->mutable_?"imported mutable global must be a WebAssembly.Global object":"global import must be a number, valid Wasm reference, or WebAssembly.Global object");
            else if(to_wasm(w,c,g->type,v,&x))r=JS_EXCEPTION;else{JSValue h=global_new(c,w,g->type,0,x);keep(t,h);o->globals[k->index]=thing_of(h,GLOBAL);}
        }
    }
    if(JS_IsException(r))goto out;
    for(uint32_t i=m->func_imports;i<m->func_count;i++){o->own[i]=(wasm_func_t){m->funcs[i],o,&m->code[i-m->func_imports],NULL,NULL};o->funcs[i]=&o->own[i];}
    if(m->memory_count&&!m->memory_imports){JSValue h=memory_new(c,m->memory.min,m->memory.max);if(JS_IsException(h)){r=h;goto out;}keep(t,h);o->memory=&((memory_t *)thing_of(h,MEMORY))->m;}
    for(uint32_t i=m->global_imports;i<m->global_count;i++){const wasm_global_type_t *g=&m->globals[i];JSValue h=global_new(c,w,g->type,g->mutable_,wasm_eval(&w->m,o,g->init));if(JS_IsException(h)){r=h;goto out;}keep(t,h);o->globals[i]=thing_of(h,GLOBAL);}
    for(uint32_t i=m->table_imports;i<m->table_count;i++){JSValue h=table_new(c,w,m->tables[i].type,m->tables[i].min,m->tables[i].max,(wasm_slot_t){0});if(JS_IsException(h)){r=h;goto out;}keep(t,h);o->tables[i]=thing_of(h,TABLE);}
    int end=WASM_OK;
    for(uint32_t i=0;i<m->elem_count&&!end;i++)if(m->elems[i].mode!=1){if(!m->elems[i].mode)end=wasm_table_init(&w->m,o,m->elems[i].table,i,wasm_eval(&w->m,o,m->elems[i].offset).i,0,m->elems[i].count);o->dropped_elems[i]=1;}
    for(uint32_t i=0;i<m->data_count&&!end;i++)if(!m->datas[i].passive){end=wasm_memory_init(o,i,wasm_eval(&w->m,o,m->datas[i].offset).i,0,m->datas[i].n);o->dropped_datas[i]=1;}
    if(!end&&m->start>=0){wasm_slot_t *at=w->top;if(at+16>w->m.end)end=WASM_STACK;else end=wasm_run(&w->m,o->funcs[m->start],at);w->c=c;w->top=at;}
    if(end)r=trap(c,end);
out:
    release(w,mark);if(JS_IsException(r)){JS_FreeValue(c,me);return r;}
    return me;
}
FN(instance_exports){ /* -> [name, kind, value...]; functions are functions, the rest objects of this file */
    (void)self;wasm_instance_t *o=thing_of(ARG(0),INSTANCE);if(!o)return JS_UNDEFINED;JSValue r=JS_NewArray(c);uint32_t k=0;
    for(uint32_t i=0;i<o->module->export_count;i++){
        const wasm_export_t *e=&o->module->exports[i];JS_SetPropertyUint32(c,r,k++,name_js(c,e->name));JS_SetPropertyUint32(c,r,k++,JS_NewString(c,kinds[e->kind]));
        JS_SetPropertyUint32(c,r,k++,e->kind==WASM_KIND_FUNC?func_js(c,o->funcs[e->index]):JS_DupValue(c,OBJECT(e->kind==WASM_KIND_MEMORY?o->memory->owner:e->kind==WASM_KIND_TABLE?o->tables[e->index]->owner:o->globals[e->index]->owner)));
    }
    return r;
}
void web_wasm_init(web_heap_t *h){
    JS_NewClassID(&thing_class);JS_NewClassID(&func_class);JSClassDef t={"Wasm",.finalizer=thing_free,.gc_mark=thing_mark},f={"Function",.finalizer=func_free,.gc_mark=func_mark,.call=func_call};JS_NewClass(h->rt,thing_class,&t);JS_NewClass(h->rt,func_class,&f);
    struct web_wasm *w=h->wasm=calloc(1,sizeof(*w));if(w){w->heap=h;w->m=(wasm_machine_t){.ctx=w,.call=call_host,.moved=moved,.stop=stop,.table_get=table_get,.table_set=table_set,.global_get=global_get,.global_set=global_set};}
}
void web_wasm_free(web_heap_t *h){if(h->wasm){free(h->wasm->m.stack);free(h->wasm->refs);free(h->wasm);}}
static const JSCFunctionListEntry own[]={JS_CFUNC_DEF("wasmErrors",3,errors),JS_CFUNC_DEF("wasmModule",2,module_new),JS_CFUNC_DEF("wasmBytes",1,module_bytes),JS_CFUNC_DEF("wasmList",2,module_list),JS_CFUNC_DEF("wasmCustom",2,module_custom),JS_CFUNC_DEF("wasmMemory",2,memory_make),JS_CFUNC_DEF("wasmBuffer",1,memory_buffer),JS_CFUNC_DEF("wasmGrow",2,memory_grow),
    JS_CFUNC_DEF("wasmTable",4,table_make),JS_CFUNC_DEF("wasmLength",1,table_length),JS_CFUNC_DEF("wasmGet",2,table_read),JS_CFUNC_DEF("wasmSet",3,table_write),JS_CFUNC_DEF("wasmMore",3,table_more),JS_CFUNC_DEF("wasmType",1,table_type),JS_CFUNC_DEF("wasmGlobal",3,global_make),JS_CFUNC_DEF("wasmValue",1,global_read),JS_CFUNC_DEF("wasmSetValue",2,global_write),JS_CFUNC_DEF("wasmInstance",2,instance_new),JS_CFUNC_DEF("wasmExports",1,instance_exports)};
void web_add_wasm(JSContext *c,JSValue to){WEB_LIST(c,to,own);}
