#ifndef WEB_SCRIPT_CORE_H
#define WEB_SCRIPT_CORE_H
/* Between the files of script/. One runtime serves a tab with all its
 * frames; every page has a context of its own in it. The prelude (js/)
 * gets the functions of these files as the object N and gives back the
 * hooks that C calls. */
#include "../page/page.h"
#include <quickjs/quickjs.h>

typedef struct { JSRuntime *rt; int refs,depth,stopped; double deadline; web_view_t *view; web_script_t *all,*entered[64]; struct web_wasm *wasm; /* wasm.c */ } web_heap_t; /* entered: whose scripts are on the stack, from outside */
#define WEB_HOOKS(X) X(fire) X(mouse) X(key) X(input) X(named) X(focus) X(submit) X(inline) X(report) X(rejected) X(frame) X(observe) X(mutated) X(reactions) X(dom_error) X(message) X(window) X(port)
enum {
#define X(n) HOOK_##n,
    WEB_HOOKS(X)
#undef X
    HOOK_COUNT };
typedef struct { uint32_t id,nesting; double due,every; JSValue fn,args; } web_timer_t;
typedef struct web_reaction { struct web_reaction *next; web_node_t *node; int what; char *name,*old,*now; } web_reaction_t;
typedef struct web_mapped { char *from,*to; } web_mapped_t;
typedef struct web_scope { struct web_scope *next; char *prefix; web_mapped_t *list; size_t count,capacity; } web_scope_t;
enum { PROTO_ELEMENT=LXB_TAG__LAST_ENTRY, PROTO_HTML, PROTO_UNKNOWN, PROTO_SVG, PROTO_TEXT, PROTO_COMMENT, PROTO_DOCUMENT, PROTO_FRAGMENT, PROTO_SHADOW, PROTO_DOCTYPE, PROTO_CDATA, PROTO_PI, PROTO_NODELIST, PROTO_COLLECTION, PROTO_OPTIONS, PROTO_ELEMENTS, PROTO_RADIO, PROTO_SVG_ROOT, PROTO_SVG_GRAPHICS, PROTO_NAMED, PROTO_COUNT };
struct web_script {
    web_page_t *page; web_heap_t *heap; JSContext *ctx; web_script_t *next; JSValue hook[HOOK_COUNT],proto[PROTO_COUNT],current;
    web_timer_t *timers; size_t timer_count,timer_capacity; uint32_t timer_id,nesting; uint8_t wants_frame,wants_observe,observes,watches,reacting,ready;
    uint16_t listening[256]; struct web_client *workers; /* ports.c */ web_reaction_t *reactions,**last_reaction;
    web_module_t *modules; struct web_graph *graphs; struct web_run { struct web_run *next; uint32_t id; web_module_fn done; void *ctx; } *runs; uint32_t run_id,inline_id; web_scope_t *map;
    struct { JSValue promise,reason; } *rejections; size_t rejection_count,rejection_capacity;
    struct web_selector { char *text; css_selector_t *list; } selectors[256]; web_arena_t arena;
    struct web_call *calls; /* requests on the way, net.c */ struct web_wire *wires; /* sockets */ int busy; struct web_after *afters; JSValue svg,wasm_errors[3]; /* lower-case tags of SVG -> prototypes */
    web_arena_t computed; web_map_t computed_styles; uint32_t computed_ticks; /* styles of elements without a box */
};
#define MAYBE_UNUSED __attribute__((unused))
#define WEB_FN(name) JSValue name(MAYBE_UNUSED JSContext *c,MAYBE_UNUSED JSValueConst self,MAYBE_UNUSED int n,MAYBE_UNUSED JSValueConst *a)
#define WEB_SCRIPT(c) web_script_t *s=JS_GetContextOpaque(c);if(!s)return JS_ThrowTypeError(c,"The page is gone");web_page_t *p=s->page;(void)p
#define ARG(i) ((i)<n?a[i]:JS_UNDEFINED)
void web_script_enter(web_script_t *); void web_script_leave(web_script_t *);
JSValue web_call_hook(web_script_t *,int hook,int n,JSValue *a); /* takes the arguments; errors are reported */
JSValue web_dom_error(JSContext *,const char *name,const char *format,...) __attribute__((format(printf,3,4))); /* throws a DOMException */
void web_report(web_script_t *); /* the exception that is set */
static inline const char *web_str(JSContext *c,JSValueConst v,size_t *n){return JS_ToCStringLen(c,n,v);}
char *web_js_dup(JSContext *,JSValueConst); /* malloc; NULL: an exception is set */
static inline JSValue web_js_str(JSContext *c,const char *s){return s?JS_NewString(c,s):JS_NULL;}
static inline JSValue web_take_str(JSContext *c,char *s){JSValue v=web_js_str(c,s);free(s);return v;} /* NULL: null */
double web_num(JSContext *,JSValueConst,double other);
uint8_t *web_bytes(JSContext *,JSValueConst,size_t *n); /* of an ArrayBuffer or a view of one; NULL: it is none (no exception) */
JSValue web_buffer(JSContext *,const void *,size_t); /* an ArrayBuffer with a copy */
/* dom.c */
int web_dom_init(JSRuntime *);
JSValue web_wrap(JSContext *,web_node_t *); /* null for NULL */
web_node_t *web_node_of(JSValueConst); /* NULL: it is none */
void web_reactions(web_script_t *);
void web_listen(web_script_t *,const char *type,int delta);
css_selector_t *web_selector(web_script_t *,const char *,size_t); /* NULL: not valid */
/* What each file gives to N. */
void web_add_dom(JSContext *,JSValue); void web_add_cssom(JSContext *,JSValue); void web_add_native(JSContext *,JSValue); void web_add_net(JSContext *,JSValue); void web_add_canvas(JSContext *,JSValue); void web_add_gl(JSContext *,JSValue); void web_add_keys(JSContext *,JSValue);
void web_add_ports(JSContext *,JSValue);
void web_ports_free(web_script_t *); uint32_t web_port_make(web_script_t *); void web_port_tell(web_engine_t *,uint32_t id,const char *text); void web_port_end(web_engine_t *,uint32_t id); /* messages of C: H.port gets the text */
int web_script_interrupted(JSRuntime *,void *heap); void web_wasm_init(web_heap_t *); void web_wasm_free(web_heap_t *); void web_add_wasm(JSContext *,JSValue); void web_add_media(JSContext *,JSValue);
void web_add_db(JSContext *,JSValue); void web_db_leave(web_script_t *); uint8_t *web_value_write(JSContext *,JSValueConst,size_t *n); /* numbers, text, lists and ArrayBuffers; malloc; NULL: an exception is set */ JSValue web_value_read(JSContext *,const uint8_t *,size_t);
void web_net_free(web_script_t *); void web_blobs_free(web_script_t *); void web_afters_free(web_script_t *);
/* canvas.c, for WebGL */
struct web_gl; int web_canvas_gl(JSContext *,JSValueConst canvas,struct web_gl *); int web_canvas_ready(JSContext *,JSValueConst canvas,int drawing); /* 0: an exception */
web_image_t *web_canvas_source(JSContext *,web_page_t *,JSValueConst,web_image_t *hold,int *bad); /* the picture of an element or a context; NULL: nothing there. bad: what the page may not read */
/* storage.c; session: 1 for sessionStorage. Values are malloc; set: value NULL removes, 0: no room. */
char *web_store_get(web_page_t *,int session,const char *key); int web_store_set(web_page_t *,int session,const char *key,const char *value); char *web_store_key(web_page_t *,int session,int i); int web_store_count(web_page_t *,int session); void web_store_clear(web_page_t *,int session);
void web_cssom_free(web_script_t *);
#define WEB_LIST(c,to,list) JS_SetPropertyFunctionList(c,to,list,(int)(sizeof(list)/sizeof(*(list))))
extern const char web_prelude_start[],web_prelude_end[];
#endif
