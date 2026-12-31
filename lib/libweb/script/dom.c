/* A small, live DOM bridge. Every wrapper references a Lexbor node owned
 * by the document; detached nodes stay alive until the document is destroyed. */
#include "script.h"
#include "../html/document.h"
#include "../style/cascade.h"
#include <lexbor/dom/interfaces/document.h>
#include <lexbor/dom/interfaces/element.h>
#include <lexbor/html/interfaces/element.h>
#include <lexbor/html/serialize.h>
#include <lexbor/dom/interfaces/attr.h>
#include <lexbor/dom/interfaces/character_data.h>
#include <lexbor/css/css.h>
#include <lexbor/selectors/selectors.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static JSClassID node_class;
static pthread_once_t class_once=PTHREAD_ONCE_INIT;
static void class_id(void) { JS_NewClassID(&node_class); }
static web_script_t *state(JSContext *ctx) { return JS_GetContextOpaque(ctx); }
static lxb_dom_node_t *node(JSContext *ctx,JSValueConst self) {
    return JS_GetOpaque2(ctx,self,node_class);
}
/* Indices are shared with the bootstrap's private prototype table. */
static unsigned interface_index(lxb_dom_node_t *n){
    if(n->type==LXB_DOM_NODE_TYPE_DOCUMENT)return 0;
    if(n->type==LXB_DOM_NODE_TYPE_TEXT)return 1;
    if(n->type==LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT)return 2;
    if(n->type==LXB_DOM_NODE_TYPE_COMMENT)return 3;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return 4;
    if(n->ns==LXB_NS_SVG)return 31;
    if(n->ns!=LXB_NS_HTML)return 5;
    switch(n->local_name){
    case LXB_TAG_IMG:return 7;case LXB_TAG_SCRIPT:return 8;case LXB_TAG_A:return 9;
    case LXB_TAG_INPUT:return 10;case LXB_TAG_FORM:return 11;case LXB_TAG_BUTTON:return 12;
    case LXB_TAG_TEXTAREA:return 13;case LXB_TAG_SELECT:return 14;case LXB_TAG_OPTION:return 15;
    case LXB_TAG_DIV:return 16;case LXB_TAG_SPAN:return 17;case LXB_TAG_LINK:return 18;
    case LXB_TAG_STYLE:return 19;case LXB_TAG_BODY:return 20;case LXB_TAG_HEAD:return 21;
    case LXB_TAG_HTML:return 22;case LXB_TAG_TABLE:return 23;case LXB_TAG_TR:return 24;
    case LXB_TAG_TD:case LXB_TAG_TH:return 25;
    case LXB_TAG_P:return 26;case LXB_TAG_UL:return 27;case LXB_TAG_OL:return 28;
    case LXB_TAG_LI:return 29;case LXB_TAG_LABEL:return 30;
    default:return 6;
    }
}
static int typed_prototype(JSContext *ctx,JSValueConst value,lxb_dom_node_t *n){
    web_script_t *s=state(ctx);
    if(JS_IsUndefined(s->dom_types))return 0;
    JSValue proto=JS_GetPropertyUint32(ctx,s->dom_types,interface_index(n));
    if(JS_IsException(proto))return -1;
    int rc=JS_SetPrototype(ctx,value,proto);JS_FreeValue(ctx,proto);return rc;
}
static JSValue install_types(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;web_script_t *s=state(ctx);
    if(argc!=1||!JS_IsUndefined(s->dom_types))return JS_ThrowTypeError(ctx,"invalid interface registration");
    s->dom_types=JS_DupValue(ctx,argv[0]);
    for(size_t i=0;i<s->wrapper_capacity;i++)if(s->wrappers[i].node&&typed_prototype(ctx,s->wrappers[i].value,s->wrappers[i].node)<0)return JS_EXCEPTION;
    return JS_UNDEFINED;
}
/* Keep wrapper identity and expandos, charging the growing cache to
 * QuickJS's allocator rather than limiting the lifetime number of nodes. */
static size_t wrapper_slot(web_js_wrapper_t *table,size_t cap,lxb_dom_node_t *n){
    uintptr_t k=(uintptr_t)n>>4;
    k^=k>>17;k*=0x9e3779b97f4a7c15ULL;k^=k>>29;
    size_t i=(size_t)k&(cap-1);
    while(table[i].node&&table[i].node!=n)i=(i+1)&(cap-1);
    return i;
}
static int wrapper_grow(JSContext *ctx,web_script_t *s){
    size_t cap=s->wrapper_capacity?s->wrapper_capacity*2:128;
    if(cap<s->wrapper_capacity||cap>SIZE_MAX/sizeof(web_js_wrapper_t)){JS_ThrowOutOfMemory(ctx);return -1;}
    web_js_wrapper_t *next=js_mallocz(ctx,cap*sizeof(*next));
    if(!next)return -1;
    for(size_t i=0;i<s->wrapper_capacity;i++)if(s->wrappers[i].node)
        next[wrapper_slot(next,cap,s->wrappers[i].node)]=s->wrappers[i];
    js_free(ctx,s->wrappers);s->wrappers=next;s->wrapper_capacity=cap;return 0;
}
JSValue web_dom_wrap(JSContext *ctx,lxb_dom_node_t *n) {
    if(!n)return JS_NULL;
    web_script_t *s=state(ctx);
    if(s->wrapper_capacity){
        size_t i=wrapper_slot(s->wrappers,s->wrapper_capacity,n);
        if(s->wrappers[i].node)return JS_DupValue(ctx,s->wrappers[i].value);
    }
    if(!s->wrapper_capacity||s->count>=s->wrapper_capacity/2)
        if(wrapper_grow(ctx,s))return JS_EXCEPTION;
    JSValue v=JS_NewObjectClass(ctx,node_class);
    if(JS_IsException(v))return v;
    JS_SetOpaque(v,n);
    if(typed_prototype(ctx,v,n)<0){JS_FreeValue(ctx,v);return JS_EXCEPTION;}
    size_t i=wrapper_slot(s->wrappers,s->wrapper_capacity,n);
    s->wrappers[i]=(web_js_wrapper_t){n,JS_DupValue(ctx,v)};s->count++;
    return v;
}
/* Native Lexbor allocations live outside the JS allocator. Conservatively
 * charge allocated nodes and content until the document arena is freed.
 * Pure tree moves and reads consume time, not a lifetime count quota. */
#define DOM_NATIVE_BUDGET (32u*1024u*1024u)
static int dom_allocate(JSContext *ctx,size_t bytes){
    web_script_t *s=state(ctx);
    if(bytes>DOM_NATIVE_BUDGET-s->dom_allocated){JS_ThrowOutOfMemory(ctx);return -1;}
    s->dom_allocated+=bytes;return 0;
}
static int mutation(JSContext *ctx,size_t bytes) {
    web_script_t *s=state(ctx);
    if(web_script_budget_expired(s)){JS_ThrowRangeError(ctx,"DOM execution budget");return -1;}
    if(bytes>WEB_RESOURCE_BODY_MAX){JS_ThrowRangeError(ctx,"DOM input too large");return -1;}
    s->mutations++;s->dom_revision++;return 0;
}
static JSValue dom_revision(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;(void)argc;(void)argv;return JS_NewFloat64(ctx,(double)state(ctx)->dom_revision);
}
/* Detached node creation consumes the DOM allocation budget but does not
 * dirty a displayed document. */
static int attached(web_script_t *s,lxb_dom_node_t *n) {
    for(unsigned depth=0;n&&depth<32768;depth++,n=n->parent)
        if(n==lxb_dom_interface_node(s->dom))return 1;
    return 0;
}
static void invalidate(JSContext *ctx,lxb_dom_node_t *n) {
    web_script_t *s=state(ctx);if(attached(s,n))s->render_revision++;
}
static int structural(lxb_dom_node_t *n) {
    return n->type==LXB_DOM_NODE_TYPE_DOCUMENT || n->local_name==LXB_TAG_HTML ||
           n->local_name==LXB_TAG_HEAD || n->local_name==LXB_TAG_BODY;
}
static JSValue body(JSContext *ctx,JSValueConst self) {
    if(!node(ctx,self)) return JS_EXCEPTION;
    return web_dom_wrap(ctx,lxb_dom_interface_node(lxb_html_document_body_element(state(ctx)->dom)));
}
static JSValue head(JSContext *ctx,JSValueConst self) {
    if(!node(ctx,self))return JS_EXCEPTION;
    return web_dom_wrap(ctx,lxb_dom_interface_node(lxb_html_document_head_element(state(ctx)->dom)));
}
static JSValue root(JSContext *ctx,JSValueConst self) {
    if(!node(ctx,self)) return JS_EXCEPTION;
    return web_dom_wrap(ctx,lxb_dom_interface_node(state(ctx)->dom->dom_document.element));
}
static JSValue parent(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self); return n?web_dom_wrap(ctx,n->parent):JS_EXCEPTION;
}
static JSValue first_child(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self); return n?web_dom_wrap(ctx,n->first_child):JS_EXCEPTION;
}
static JSValue next_sibling(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self); return n?web_dom_wrap(ctx,n->next):JS_EXCEPTION;
}
static JSValue last_child(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);return n?web_dom_wrap(ctx,n->last_child):JS_EXCEPTION;
}
static JSValue previous_sibling(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);return n?web_dom_wrap(ctx,n->prev):JS_EXCEPTION;
}
static JSValue owner_document(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    return n->type==LXB_DOM_NODE_TYPE_DOCUMENT?JS_NULL:web_dom_wrap(ctx,lxb_dom_interface_node(state(ctx)->dom));
}
static JSValue node_name(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    size_t len=0;const lxb_char_t *v=lxb_dom_node_name(n,&len);
    return v?JS_NewStringLen(ctx,(const char *)v,len):JS_NULL;
}
static JSValue tag_name(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    return n->type==LXB_DOM_NODE_TYPE_ELEMENT?node_name(ctx,self):JS_UNDEFINED;
}
static JSValue local_name(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return JS_UNDEFINED;
    size_t len=0;const lxb_char_t *v=lxb_dom_element_local_name(lxb_dom_interface_element(n),&len);
    return v?JS_NewStringLen(ctx,(const char *)v,len):JS_NULL;
}
static JSValue namespace_uri(JSContext *ctx,JSValueConst self){
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return JS_NULL;
    const char *uri=n->ns==LXB_NS_HTML?"http://www.w3.org/1999/xhtml":
        n->ns==LXB_NS_SVG?"http://www.w3.org/2000/svg":
        n->ns==LXB_NS_MATH?"http://www.w3.org/1998/Math/MathML":NULL;
    return uri?JS_NewString(ctx,uri):JS_NULL;
}
static JSValue node_type(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self); return n?JS_NewInt32(ctx,n->type):JS_EXCEPTION;
}
static JSValue current_script(JSContext *ctx,JSValueConst self){
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    return n->type==LXB_DOM_NODE_TYPE_DOCUMENT?web_dom_wrap(ctx,state(ctx)->current_script):JS_UNDEFINED;
}
static JSValue title(JSContext *ctx,JSValueConst self) {
    if(!node(ctx,self)) return JS_EXCEPTION;
    size_t len=0;
    const lxb_char_t *v=lxb_html_document_title(state(ctx)->dom,&len);
    return JS_NewStringLen(ctx,v?(const char *)v:"",v?len:0);
}
static JSValue get_text(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self); if(!n) return JS_EXCEPTION;
    size_t len=0; lxb_char_t *v=lxb_dom_node_text_content(n,&len);
    if(!v) return JS_NULL;
    JSValue out=len>WEB_RESOURCE_BODY_MAX?JS_ThrowRangeError(ctx,"textContent too large"):JS_NewStringLen(ctx,(const char *)v,len);
    lxb_dom_document_destroy_text(n->owner_document,v); return out;
}
static JSValue set_text(JSContext *ctx,JSValueConst self,JSValueConst value) {
    lxb_dom_node_t *n=node(ctx,self); if(!n) return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT && n->type!=LXB_DOM_NODE_TYPE_TEXT)
        return JS_ThrowTypeError(ctx,"unsupported textContent target");
    if(n->local_name==LXB_TAG_HTML) return JS_ThrowTypeError(ctx,"cannot replace document root");
    size_t len=0; const char *v=JS_ToCStringLen(ctx,&len,value); if(!v) return JS_EXCEPTION;
    if(mutation(ctx,len)||dom_allocate(ctx,len+128)) { JS_FreeCString(ctx,v); return JS_EXCEPTION; }
    /* Lexbor may destroy existing children; detach first to keep JS handles valid. */
    if(n->type==LXB_DOM_NODE_TYPE_ELEMENT) while(n->first_child) lxb_dom_node_remove(n->first_child);
    lxb_status_t rc=lxb_dom_node_text_content_set(n,(const lxb_char_t *)v,len);
    JS_FreeCString(ctx,v);
    if(rc==LXB_STATUS_OK){invalidate(ctx,n);web_dynamic_scan(state(ctx));}
    return rc==LXB_STATUS_OK?JS_UNDEFINED:JS_ThrowInternalError(ctx,"textContent failed");
}
static JSValue set_html(JSContext *ctx,JSValueConst self,JSValueConst value) {
    lxb_dom_node_t *n=node(ctx,self); if(!n) return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT || n->ns!=LXB_NS_HTML || n->local_name==LXB_TAG_HTML)
        return JS_ThrowTypeError(ctx,"unsupported innerHTML target");
    size_t len=0; const char *v=JS_ToCStringLen(ctx,&len,value); if(!v) return JS_EXCEPTION;
    if(mutation(ctx,len)||dom_allocate(ctx,len*24+256)) { JS_FreeCString(ctx,v); return JS_EXCEPTION; }
    lxb_dom_node_t *fragment=lxb_html_document_parse_fragment(state(ctx)->dom,lxb_dom_interface_element(n),(const lxb_char_t *)v,len);
    JS_FreeCString(ctx,v);
    if(!fragment) return JS_ThrowInternalError(ctx,"fragment parse failed");
    while(n->first_child) lxb_dom_node_remove(n->first_child);
    while(fragment->first_child) {
        lxb_dom_node_t *ch=fragment->first_child;
        lxb_dom_node_remove(ch); lxb_dom_node_insert_child(n,ch);
    }
    lxb_dom_node_destroy(fragment);
    invalidate(ctx,n);web_dynamic_scan(state(ctx));
    return JS_UNDEFINED;
}
typedef struct {char *buf;size_t length;} html_output_t;
static lxb_status_t serialize_html(const lxb_char_t *bytes,size_t len,void *opaque) {
    html_output_t *o=opaque;
    if(len>32768-o->length)return LXB_STATUS_ERROR;
    memcpy(o->buf+o->length,bytes,len);o->length+=len;return LXB_STATUS_OK;
}
static JSValue get_html(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return JS_UNDEFINED;
    html_output_t o={.buf=malloc(32768)};
    if(!o.buf)return JS_ThrowOutOfMemory(ctx);
    int ok=1;
    for(lxb_dom_node_t *ch=n->first_child;ch;ch=ch->next)
        if(lxb_html_serialize_tree_cb(ch,serialize_html,&o)!=LXB_STATUS_OK){ok=0;break;}
    JSValue result=ok?JS_NewStringLen(ctx,o.buf,o.length):JS_ThrowRangeError(ctx,"innerHTML read budget");
    free(o.buf);return result;
}
static JSValue create_fragment(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)argc;(void)argv;
    if(!node(ctx,self) || mutation(ctx,0)||dom_allocate(ctx,256))return JS_EXCEPTION;
    lxb_dom_document_fragment_t *f=lxb_dom_document_create_document_fragment(&state(ctx)->dom->dom_document);
    return f?web_dom_wrap(ctx,lxb_dom_interface_node(f)):JS_ThrowOutOfMemory(ctx);
}
static JSValue make_node(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv,int text) {
    if(!node(ctx,self)) return JS_EXCEPTION;
    if(argc<1) return JS_ThrowTypeError(ctx,"missing argument");
    size_t len=0; const char *v=JS_ToCStringLen(ctx,&len,argv[0]); if(!v) return JS_EXCEPTION;
    if((!text && (!len || len>128 || memchr(v,0,len))) || mutation(ctx,len)||dom_allocate(ctx,len+256)) {
        JS_FreeCString(ctx,v); return JS_ThrowRangeError(ctx,"invalid node or mutation budget");
    }
    lxb_dom_document_t *doc=&state(ctx)->dom->dom_document;
    lxb_dom_node_t *n=text?lxb_dom_interface_node(lxb_dom_document_create_text_node(doc,(const lxb_char_t *)v,len)):
        lxb_dom_interface_node(lxb_dom_document_create_element(doc,(const lxb_char_t *)v,len,NULL));
    JS_FreeCString(ctx,v);
    if(n&&!text)web_dynamic_register(state(ctx),n);
    return n?web_dom_wrap(ctx,n):JS_ThrowInternalError(ctx,"node creation failed");
}
static JSValue create_element(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    return make_node(ctx,self,argc,argv,0);
}
static JSValue create_element_ns(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    if(!node(ctx,self))return JS_EXCEPTION;
    if(argc<2)return JS_ThrowTypeError(ctx,"namespace and name required");
    size_t nl=0,len=0;const char *ns=JS_ToCStringLen(ctx,&nl,argv[0]);if(!ns)return JS_EXCEPTION;
    const char *name=JS_ToCStringLen(ctx,&len,argv[1]);
    if(!name){JS_FreeCString(ctx,ns);return JS_EXCEPTION;}
    lxb_dom_node_t *n=NULL;
    int supported=!strcmp(ns,"http://www.w3.org/1999/xhtml")||!strcmp(ns,"http://www.w3.org/2000/svg")||!strcmp(ns,"http://www.w3.org/1998/Math/MathML");
    if(supported&&nl==strlen(ns)&&len&&len<=128&&!memchr(name,0,len)&&!memchr(name,':',len)&&!mutation(ctx,len)&&!dom_allocate(ctx,len+256)){
        lxb_dom_element_t *el=lxb_dom_element_create(&state(ctx)->dom->dom_document,(const lxb_char_t *)name,len,
            (const lxb_char_t *)ns,nl,NULL,0,NULL,0,false);
        if(el)n=lxb_dom_interface_node(el);
    }
    JS_FreeCString(ctx,name);JS_FreeCString(ctx,ns);
    if(!n)return JS_ThrowTypeError(ctx,"unsupported namespace or invalid qualified name");
    web_dynamic_register(state(ctx),n);return web_dom_wrap(ctx,n);
}
static JSValue create_text(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    return make_node(ctx,self,argc,argv,1);
}
static JSValue create_comment(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    if(!node(ctx,self))return JS_EXCEPTION;
    if(!argc)return JS_ThrowTypeError(ctx,"comment text required");
    size_t len=0;const char *v=JS_ToCStringLen(ctx,&len,argv[0]);if(!v)return JS_EXCEPTION;
    if(mutation(ctx,len)||dom_allocate(ctx,len+256)){JS_FreeCString(ctx,v);return JS_EXCEPTION;}
    lxb_dom_node_t *n=lxb_dom_interface_node(lxb_dom_document_create_comment(&state(ctx)->dom->dom_document,(const lxb_char_t *)v,len));
    JS_FreeCString(ctx,v);return n?web_dom_wrap(ctx,n):JS_ThrowInternalError(ctx,"comment allocation failed");
}
static int clone_budget(lxb_dom_node_t *n,unsigned depth,unsigned *count,size_t *bytes,int deep){
    if(depth>64||++*count>512)return -1;
    if(n->type==LXB_DOM_NODE_TYPE_TEXT||n->type==LXB_DOM_NODE_TYPE_COMMENT){
        size_t len=((lxb_dom_character_data_t *)n)->data.length;
        if(len>32768-*bytes)return -1;*bytes+=len;
    }else if(n->type==LXB_DOM_NODE_TYPE_ELEMENT){
        for(lxb_dom_attr_t *a=lxb_dom_element_first_attribute(lxb_dom_interface_element(n));a;a=a->next){
            size_t len=0;lxb_dom_attr_value(a,&len);
            if(len>32768-*bytes||++*count>512)return -1;*bytes+=len;
        }
    }
    if(deep)for(lxb_dom_node_t *c=n->first_child;c;c=c->next)if(clone_budget(c,depth+1,count,bytes,1))return -1;
    return 0;
}
static JSValue clone_node(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    if(structural(n))return JS_ThrowTypeError(ctx,"document structure cannot be cloned");
    int deep=argc?JS_ToBool(ctx,argv[0]):0;if(deep<0)return JS_EXCEPTION;
    unsigned count=0;size_t bytes=0;
    if(clone_budget(n,0,&count,&bytes,deep)||mutation(ctx,bytes)||dom_allocate(ctx,bytes+count*256u))return JS_ThrowRangeError(ctx,"clone budget");
    lxb_dom_node_t *copy=lxb_dom_node_clone(n,deep);
    return copy?web_dom_wrap(ctx,copy):JS_ThrowInternalError(ctx,"clone failed");
}
static JSValue change_child(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv,int remove) {
    lxb_dom_node_t *n=node(ctx,self); if(!n) return JS_EXCEPTION;
    if(argc<1) return JS_ThrowTypeError(ctx,"missing child");
    lxb_dom_node_t *child=node(ctx,argv[0]); if(!child) return JS_EXCEPTION;
    if((n->type!=LXB_DOM_NODE_TYPE_ELEMENT && n->type!=LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT) || structural(child))
        return JS_ThrowTypeError(ctx,"cannot modify document structure");
    if(mutation(ctx,0)) return JS_EXCEPTION;
    int was_attached=attached(state(ctx),child);
    lxb_dom_exception_code_t rc=remove?lxb_dom_node_remove_child(n,child):lxb_dom_node_append_child(n,child);
    if(rc==LXB_DOM_EXCEPTION_OK){if(was_attached||attached(state(ctx),n))state(ctx)->render_revision++;if(!remove)web_dynamic_scan(state(ctx));}
    return rc==LXB_DOM_EXCEPTION_OK?JS_DupValue(ctx,argv[0]):JS_ThrowTypeError(ctx,"invalid child operation");
}
static JSValue append_child(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    return change_child(ctx,self,argc,argv,0);
}
static JSValue remove_child(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    return change_child(ctx,self,argc,argv,1);
}
static JSValue insert_before(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    if(argc<2)return JS_ThrowTypeError(ctx,"two arguments required");
    lxb_dom_node_t *child=node(ctx,argv[0]);if(!child)return JS_EXCEPTION;
    lxb_dom_node_t *before=NULL;
    if(!JS_IsNull(argv[1])){before=node(ctx,argv[1]);if(!before)return JS_EXCEPTION;}
    if((n->type!=LXB_DOM_NODE_TYPE_ELEMENT && n->type!=LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT) || structural(child))
        return JS_ThrowTypeError(ctx,"cannot modify document structure");
    if(mutation(ctx,0))return JS_EXCEPTION;
    int was_attached=attached(state(ctx),child);
    if(lxb_dom_node_insert_before_spec(n,child,before)!=LXB_DOM_EXCEPTION_OK)return JS_ThrowTypeError(ctx,"invalid insertion");
    if(was_attached||attached(state(ctx),n))state(ctx)->render_revision++;
    web_dynamic_scan(state(ctx));return JS_DupValue(ctx,argv[0]);
}
static JSValue replace_child(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    if(argc<2)return JS_ThrowTypeError(ctx,"two arguments required");
    lxb_dom_node_t *child=node(ctx,argv[0]);if(!child)return JS_EXCEPTION;
    lxb_dom_node_t *old=node(ctx,argv[1]);if(!old)return JS_EXCEPTION;
    if((n->type!=LXB_DOM_NODE_TYPE_ELEMENT&&n->type!=LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT)||structural(child)||structural(old))
        return JS_ThrowTypeError(ctx,"cannot modify document structure");
    if(mutation(ctx,0))return JS_EXCEPTION;
    int was_attached=attached(state(ctx),child);
    if(lxb_dom_node_replace_child(n,child,old)!=LXB_DOM_EXCEPTION_OK)return JS_ThrowTypeError(ctx,"invalid replacement");
    if(was_attached||attached(state(ctx),n))state(ctx)->render_revision++;
    web_dynamic_scan(state(ctx));return JS_DupValue(ctx,argv[1]);
}
static JSValue root_node(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)argc;(void)argv;lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    unsigned depth=0;while(n->parent&&depth++<32768)n=n->parent;
    return web_dom_wrap(ctx,n);
}
static JSValue is_connected(JSContext *ctx,JSValueConst self){
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    for(unsigned i=0;n&&i<32768;i++,n=n->parent)
        if(n==lxb_dom_interface_node(state(ctx)->dom))return JS_TRUE;
    return JS_FALSE;
}
static JSValue has_children(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)argc;(void)argv;lxb_dom_node_t *n=node(ctx,self);
    return n?JS_NewBool(ctx,n->first_child!=NULL):JS_EXCEPTION;
}
static JSValue contains_node(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    if(argc<1 || JS_IsNull(argv[0]))return JS_FALSE;
    lxb_dom_node_t *other=node(ctx,argv[0]);if(!other)return JS_EXCEPTION;
    for(unsigned i=0;other && i<32768;i++,other=other->parent)if(other==n)return JS_TRUE;
    return JS_FALSE;
}
static JSValue attribute(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv,int op) {
    lxb_dom_node_t *n=node(ctx,self); if(!n) return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT || argc<(op==1?2:1)) return JS_ThrowTypeError(ctx,"invalid attribute operation");
    size_t len=0; const char *name=JS_ToCStringLen(ctx,&len,argv[0]); if(!name) return JS_EXCEPTION;
    if(!len || len>128 || memchr(name,0,len)) { JS_FreeCString(ctx,name); return JS_ThrowTypeError(ctx,"invalid attribute name"); }
    lxb_dom_element_t *el=lxb_dom_interface_element(n);
    JSValue out=JS_UNDEFINED;int changed=0;
    if(op==0) {
        size_t nval=0; const lxb_char_t *v=lxb_dom_element_get_attribute(el,(const lxb_char_t *)name,len,&nval);
        out=v?JS_NewStringLen(ctx,(const char *)v,nval):JS_NULL;
    } else if(op==1) {
        size_t nval=0; const char *v=JS_ToCStringLen(ctx,&nval,argv[1]);
        if(!v) out=JS_EXCEPTION;
        else {
            if(nval>WEB_RESOURCE_BODY_MAX || mutation(ctx,len+nval)) out=JS_ThrowRangeError(ctx,"attribute budget");
            else {
                size_t old_len=0;const lxb_char_t *old=lxb_dom_element_get_attribute(el,(const lxb_char_t *)name,len,&old_len);
                changed=!old||old_len!=nval||memcmp(old,v,nval);
                if(changed&&dom_allocate(ctx,len+nval+128))out=JS_EXCEPTION;
                else if(changed&&!lxb_dom_element_set_attribute(el,(const lxb_char_t *)name,len,(const lxb_char_t *)v,nval))
                    out=JS_ThrowInternalError(ctx,"attribute update failed");
            }
            JS_FreeCString(ctx,v);
        }
    } else {
        if(mutation(ctx,len)) out=JS_EXCEPTION;
        else if(lxb_dom_element_has_attribute(el,(const lxb_char_t *)name,len)){changed=1;lxb_dom_element_remove_attribute(el,(const lxb_char_t *)name,len);}
    }
    JS_FreeCString(ctx,name);
    if(op&&changed&&!JS_IsException(out)){invalidate(ctx,n);web_dynamic_scan(state(ctx));}
    return out;
}
static JSValue get_attr(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) { return attribute(ctx,self,argc,argv,0); }
static JSValue set_attr(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) { return attribute(ctx,self,argc,argv,1); }
static JSValue remove_attr(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) { return attribute(ctx,self,argc,argv,2); }
static JSValue attribute_names(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)argc;(void)argv;lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return JS_ThrowTypeError(ctx,"element required");
    JSValue out=JS_NewArray(ctx);if(JS_IsException(out))return out;
    unsigned i=0;
    for(lxb_dom_attr_t *a=lxb_dom_element_first_attribute(lxb_dom_interface_element(n));a&&i<512;a=a->next) {
        size_t len=0;const lxb_char_t *name=lxb_dom_attr_qualified_name(a,&len);
        if(!name)continue;
        JSValue v=JS_NewStringLen(ctx,(const char *)name,len);
        if(JS_IsException(v)||JS_SetPropertyUint32(ctx,out,i++,v)<0){JS_FreeValue(ctx,out);return JS_EXCEPTION;}
    }
    return out;
}
static JSValue by_id(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    lxb_dom_node_t *root=node(ctx,self); if(!root) return JS_EXCEPTION;
    if(web_script_budget_expired(state(ctx))||argc<1) return JS_ThrowRangeError(ctx,"DOM query budget");
    size_t len=0; const char *id=JS_ToCStringLen(ctx,&len,argv[0]); if(!id) return JS_EXCEPTION;
    lxb_dom_node_t *n=root->first_child,*found=NULL;
    unsigned visited=0;
    while(n) {
        if((++visited&127u)==0&&web_script_budget_expired(state(ctx))){JS_FreeCString(ctx,id);return JS_ThrowRangeError(ctx,"DOM execution budget");}
        if(n->type==LXB_DOM_NODE_TYPE_ELEMENT) {
            size_t k=0; const lxb_char_t *v=lxb_dom_element_get_attribute(lxb_dom_interface_element(n),(const lxb_char_t *)"id",2,&k);
            if(v && k==len && !memcmp(v,id,k)) { found=n; break; }
        }
        if(n->first_child) { n=n->first_child; continue; }
        while(n!=root && !n->next) n=n->parent;
        n=n==root?NULL:n->next;
    }
    JS_FreeCString(ctx,id); return web_dom_wrap(ctx,found);
}
typedef struct { JSContext *ctx; JSValue array; lxb_dom_node_t *first,*last; unsigned count; int all,error; } found_t;
static lxb_status_t found(lxb_dom_node_t *n,lxb_css_selector_specificity_t spec,void *ctx) {
    (void)spec;found_t *f=ctx;
    if(web_script_budget_expired(state(f->ctx))){f->error=1;return LXB_STATUS_ERROR;}
    if(f->last==n)return LXB_STATUS_OK;
    f->last=n;if(!f->first)f->first=n;
    if(f->all==1){
        JSValue v=web_dom_wrap(f->ctx,n);
        if(JS_IsException(v)||JS_SetPropertyUint32(f->ctx,f->array,f->count++,v)<0){f->error=2;return LXB_STATUS_ERROR;}
    }
    return LXB_STATUS_OK;
}
static JSValue query(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv,int all) {
    lxb_dom_node_t *root=node(ctx,self);if(!root)return JS_EXCEPTION;
    if(argc<1||web_script_budget_expired(state(ctx)))return JS_ThrowRangeError(ctx,"DOM query budget");
    size_t len=0;const char *v=JS_ToCStringLen(ctx,&len,argv[0]);if(!v)return JS_EXCEPTION;
    lxb_css_parser_t *p=NULL;lxb_css_memory_t *m=NULL;lxb_selectors_t *selectors=NULL;
    found_t f={.ctx=ctx,.all=all,.array=JS_UNDEFINED};int ok=0;
    if(all==1){f.array=JS_NewArray(ctx);if(JS_IsException(f.array)){JS_FreeCString(ctx,v);return JS_EXCEPTION;}}
    if(len>4096||!len||memchr(v,0,len))goto done;
    p=lxb_css_parser_create();m=lxb_css_memory_create();selectors=lxb_selectors_create();
    if(!p||!m||!selectors||lxb_css_memory_init(m,128)!=LXB_STATUS_OK||
       lxb_css_parser_init(p,NULL)!=LXB_STATUS_OK||lxb_selectors_init(selectors)!=LXB_STATUS_OK)goto done;
    p->memory=m;
    lxb_css_selector_list_t *list=lxb_css_selectors_parse(p,(const lxb_char_t *)v,len);
    if(!web_selector_supported(list))goto done;
    lxb_selectors_opt_set(selectors,LXB_SELECTORS_OPT_MATCH_FIRST);
    if(all==2){
        if(root->type!=LXB_DOM_NODE_TYPE_ELEMENT||lxb_selectors_match_node(selectors,root,list,found,&f)!=LXB_STATUS_OK)goto done;
    }else if(lxb_selectors_find(selectors,root,list,found,&f)!=LXB_STATUS_OK)goto done;
    ok=1;
done:
    if(selectors)lxb_selectors_destroy(selectors,true);
    if(p)lxb_css_parser_destroy(p,true);
    if(m)lxb_css_memory_destroy(m,true);
    JS_FreeCString(ctx,v);
    if(!ok||f.error){JS_FreeValue(ctx,f.array);if(f.error==2)return JS_EXCEPTION;if(f.error==1)return JS_ThrowRangeError(ctx,"DOM execution budget");return JS_ThrowTypeError(ctx,"invalid or unsupported selector");}
    if(all==2)return JS_NewBool(ctx,f.first!=NULL);
    if(!all)return web_dom_wrap(ctx,f.first);
    return f.array;
}
static JSValue has_attr(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    JSValue v=get_attr(ctx,self,argc,argv);
    if(JS_IsException(v))return v;
    int present=!JS_IsNull(v);JS_FreeValue(ctx,v);return JS_NewBool(ctx,present);
}
static JSValue parent_element(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    return web_dom_wrap(ctx,n->parent && n->parent->type==LXB_DOM_NODE_TYPE_ELEMENT?n->parent:NULL);
}
static JSValue first_element(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    for(n=n->first_child;n && n->type!=LXB_DOM_NODE_TYPE_ELEMENT;n=n->next){}
    return web_dom_wrap(ctx,n);
}
static JSValue next_element(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    for(n=n->next;n && n->type!=LXB_DOM_NODE_TYPE_ELEMENT;n=n->next){}
    return web_dom_wrap(ctx,n);
}
static JSValue children(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    JSValue out=JS_NewArray(ctx);if(JS_IsException(out))return out;
    unsigned i=0,visited=0;
    for(n=n->first_child;n;n=n->next) {
        if((++visited&127u)==0&&web_script_budget_expired(state(ctx))){JS_FreeValue(ctx,out);return JS_ThrowRangeError(ctx,"DOM execution budget");}
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;
        JSValue v=web_dom_wrap(ctx,n);
        if(JS_IsException(v)||JS_SetPropertyUint32(ctx,out,i++,v)<0){JS_FreeValue(ctx,out);return JS_EXCEPTION;}
    }
    return out;
}
static JSValue child_nodes(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self);if(!n)return JS_EXCEPTION;
    JSValue out=JS_NewArray(ctx);if(JS_IsException(out))return out;
    unsigned i=0;
    for(n=n->first_child;n;n=n->next) {
        if((i&127u)==0&&web_script_budget_expired(state(ctx))){JS_FreeValue(ctx,out);return JS_ThrowRangeError(ctx,"DOM execution budget");}
        JSValue v=web_dom_wrap(ctx,n);
        if(JS_IsException(v)||JS_SetPropertyUint32(ctx,out,i++,v)<0){JS_FreeValue(ctx,out);return JS_EXCEPTION;}
    }
    return out;
}
static JSValue query_one(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) { return query(ctx,self,argc,argv,0); }
static JSValue query_all(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) { return query(ctx,self,argc,argv,1); }
static JSValue matches_selector(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){return query(ctx,self,argc,argv,2);}

static JSValue css_supports(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self;
    if(argc<2)return JS_FALSE;
    size_t nl=0,vl=0;
    const char *name=JS_ToCStringLen(ctx,&nl,argv[0]);
    if(!name)return JS_EXCEPTION;
    const char *value=JS_ToCStringLen(ctx,&vl,argv[1]);
    if(!value){JS_FreeCString(ctx,name);return JS_EXCEPTION;}
    int ok=nl<=63 && vl<=512 && !memchr(name,0,nl) && !memchr(value,0,vl) && web_css_supports(name,value);
    JS_FreeCString(ctx,name);JS_FreeCString(ctx,value);return JS_NewBool(ctx,ok);
}
static JSValue css_media(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self;
    if(argc<1)return JS_FALSE;
    size_t len=0;const char *q=JS_ToCStringLen(ctx,&len,argv[0]);
    if(!q)return JS_EXCEPTION;
    int ok=!memchr(q,0,len) && web_css_media(q,len,state(ctx)->viewport);
    JS_FreeCString(ctx,q);return JS_NewBool(ctx,ok);
}
static JSValue image_info(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;if(argc!=1)return JS_ThrowTypeError(ctx,"image required");
    lxb_dom_node_t *n=node(ctx,argv[0]);if(!n)return JS_EXCEPTION;
    int w=0,h=0;int complete=web_image_intrinsic(state(ctx),n,&w,&h);
    JSValue a=JS_NewArray(ctx);if(JS_IsException(a))return a;
    if(JS_SetPropertyUint32(ctx,a,0,JS_NewInt32(ctx,w))<0||
       JS_SetPropertyUint32(ctx,a,1,JS_NewInt32(ctx,h))<0||
       JS_SetPropertyUint32(ctx,a,2,JS_NewBool(ctx,complete))<0){JS_FreeValue(ctx,a);return JS_EXCEPTION;}
    return a;
}
static JSValue viewport_width(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self;(void)argc;(void)argv;
    return JS_NewInt32(ctx,state(ctx)->viewport);
}
static int put_style(JSContext *ctx,JSValue obj,const char *name,const char *value) {
    return JS_SetPropertyStr(ctx,obj,name,JS_NewString(ctx,value));
}
static int put_px(JSContext *ctx,JSValue obj,const char *name,int value) {
    char b[32];snprintf(b,sizeof(b),"%dpx",value);return put_style(ctx,obj,name,b);
}
static int put_color(JSContext *ctx,JSValue obj,const char *name,uint32_t value) {
    char b[48];
    if(value==WEB_TRANSPARENT)return put_style(ctx,obj,name,"rgba(0, 0, 0, 0)");
    snprintf(b,sizeof(b),"rgb(%u, %u, %u)",(unsigned)((value>>16)&255),(unsigned)((value>>8)&255),(unsigned)(value&255));
    return put_style(ctx,obj,name,b);
}
static JSValue computed_style(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self;
    if(argc<1)return JS_ThrowTypeError(ctx,"element required");
    lxb_dom_node_t *n=node(ctx,argv[0]);
    if(!n)return JS_EXCEPTION;
    web_script_t *s=state(ctx);
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return JS_ThrowTypeError(ctx,"element required");
    if(web_script_budget_expired(s))return JS_ThrowRangeError(ctx,"computed style budget");
    web_style_t style;
    if(web_document_computed_script(s,n,&style))
        return JS_ThrowInternalError(ctx,"style resolution failed");
    JSValue o=JS_NewObject(ctx);
    if(JS_IsException(o))return o;
    static const char *const displays[]={"inline","inline","block","none","flex","grid","contents","inline-block","inline-flex","inline-grid"};
    static const char *const aligns[]={"left","center","right"};
    static const char *const positions[]={"static","relative","absolute","fixed","sticky"};
    static const char *const margins[]={"margin-top","margin-right","margin-bottom","margin-left"};
    static const char *const paddings[]={"padding-top","padding-right","padding-bottom","padding-left"};
    if(put_style(ctx,o,"display",displays[style.display])<0 ||
       put_style(ctx,o,"text-align",aligns[style.align])<0 ||
       put_style(ctx,o,"position",positions[style.box.position])<0 ||
       put_style(ctx,o,"white-space",style.whitespace==WEB_SPACE_PRESERVE?"pre-wrap":style.whitespace==WEB_SPACE_PRE_LINE?"pre-line":style.whitespace==WEB_SPACE_PRE?"pre":style.whitespace==WEB_SPACE_NOWRAP?"nowrap":"normal")<0 ||
       put_px(ctx,o,"min-height",style.box.min_height)<0 ||
       put_style(ctx,o,"overflow-x",style.box.overflow_x==3?"scroll":style.box.overflow_x==2?"auto":style.box.overflow_x?"hidden":"visible")<0 ||
       put_style(ctx,o,"overflow-y",style.box.overflow_y==3?"scroll":style.box.overflow_y==2?"auto":style.box.overflow_y?"hidden":"visible")<0 ||
       put_style(ctx,o,"text-overflow",style.box.text_ellipsis?"ellipsis":"clip")<0 ||
       put_style(ctx,o,"visibility",style.hidden?"hidden":"visible")<0 ||
       put_style(ctx,o,"pointer-events",style.pointer_none?"none":"auto")<0 ||
       put_style(ctx,o,"text-transform",style.transform==1?"uppercase":style.transform==2?"lowercase":style.transform==3?"capitalize":"none")<0 ||
       put_px(ctx,o,"line-height",style.line_height?style.line_height:16*style.scale)<0 ||
       put_px(ctx,o,"text-indent",style.text_indent)<0 ||
       put_color(ctx,o,"text-decoration-color",style.decoration_color_set?style.decoration_color:style.color)<0 ||
       put_style(ctx,o,"object-fit",style.box.object_fit==2?"contain":style.box.object_fit==3?"cover":style.box.object_fit==4?"none":style.box.object_fit==5?"scale-down":"fill")<0 ||
       put_px(ctx,o,"row-gap",style.box.row_gap_set?style.box.row_gap:style.box.gap)<0 ||
       put_px(ctx,o,"column-gap",style.box.column_gap_set?style.box.column_gap:style.box.gap)<0 ||
       put_style(ctx,o,"box-sizing",style.box.border_box?"border-box":"content-box")<0 ||
       put_color(ctx,o,"color",style.color)<0 || put_color(ctx,o,"background-color",style.background)<0 ||
       put_px(ctx,o,"font-size",style.font_px?style.font_px:12*style.scale)<0 ||
       put_style(ctx,o,"font-family",style.font_family[0]?style.font_family:"sans-serif")<0 ||
       put_style(ctx,o,"font-style",style.font_italic?"italic":"normal")<0 || put_px(ctx,o,"border-radius",style.box.radius)<0 ||
       put_px(ctx,o,"gap",style.box.gap)<0)goto fail;
    char number[32];snprintf(number,sizeof(number),"%d",style.box.z_index);
    if(put_style(ctx,o,"z-index",style.box.z_set?number:"auto")<0)goto fail;
    snprintf(number,sizeof(number),"%d",style.font_weight?style.font_weight:400);
    if(put_style(ctx,o,"font-weight",number)<0)goto fail;
    for(unsigned i=0;i<4;i++) {
        if((style.box.auto_margin&(1u<<i)?put_style(ctx,o,margins[i],"auto"):put_px(ctx,o,margins[i],style.box.margin[i]))<0 ||
           put_px(ctx,o,paddings[i],style.box.padding[i])<0)goto fail;
    }
    return o;
fail:
    JS_FreeValue(ctx,o);return JS_EXCEPTION;
}
/* JS and native widgets share document-owned form state. Unlike the
 * value/checked attributes, these are current values, not reset defaults. */
static web_control_t *form_state(JSContext *ctx,JSValueConst self){
    lxb_dom_node_t *n=node(ctx,self);if(!n)return NULL;
    return web_form_node(state(ctx)->document,n);
}
static JSValue form_value(JSContext *ctx,JSValueConst self){
    web_control_t *c=form_state(ctx,self);
    if(!c)return JS_UNDEFINED;
    if(c->kind!=WEB_FORM_TEXT&&c->kind!=WEB_FORM_PASSWORD&&c->kind!=WEB_FORM_SELECT)return JS_UNDEFINED;
    return JS_NewString(ctx,c->value?c->value:"");
}
static JSValue form_value_set(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    if(!argc)return JS_FALSE;JSValueConst val=argv[0];
    web_control_t *c=form_state(ctx,self);
    if(!c)return JS_FALSE;
    if(c->kind!=WEB_FORM_TEXT&&c->kind!=WEB_FORM_PASSWORD&&c->kind!=WEB_FORM_SELECT)return JS_FALSE;
    size_t len=0;const char *s=JS_ToCStringLen(ctx,&len,val);if(!s)return JS_EXCEPTION;
    if(len>WEB_FORM_VALUE_MAX||memchr(s,0,len)){
        JS_FreeCString(ctx,s);
        return JS_ThrowRangeError(ctx,"form value exceeds native storage limit or contains NUL");
    }
    /* Reassigning an identical value must not consume the mutation budget.
     * Keep the original exception from mutation() instead of masking it. */
    if(c->kind!=WEB_FORM_SELECT&&c->value&&!strcmp(c->value,s)){JS_FreeCString(ctx,s);return JS_TRUE;}
    if(mutation(ctx,len)){JS_FreeCString(ctx,s);return JS_EXCEPTION;}
    int changed;
    if(c->kind==WEB_FORM_SELECT){
        int selected=-1;for(unsigned i=0;i<c->option_count;i++)if(!strcmp(c->option_values[i],s)){selected=(int)i;break;}
        changed=selected!=c->selected;
        if(changed&&web_form_update_selection(c,selected))changed=-1;
    }else changed=web_form_update_script_value(c,s,len);
    JS_FreeCString(ctx,s);
    if(changed<0)return JS_ThrowInternalError(ctx,"cannot update form value");
    if(changed)invalidate(ctx,c->node);
    return JS_TRUE;
}
static JSValue form_checked(JSContext *ctx,JSValueConst self){
    web_control_t *c=form_state(ctx,self);return c&&(c->kind==WEB_FORM_CHECKBOX||c->kind==WEB_FORM_RADIO)?JS_NewBool(ctx,c->checked):JS_UNDEFINED;
}
static JSValue form_checked_set(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    if(!argc)return JS_FALSE;JSValueConst val=argv[0];
    web_control_t *c=form_state(ctx,self);
    if(!c||(c->kind!=WEB_FORM_CHECKBOX&&c->kind!=WEB_FORM_RADIO))return JS_FALSE;
    int checked=JS_ToBool(ctx,val);if(checked<0||mutation(ctx,0))return JS_EXCEPTION;
    if(c->checked==checked)return JS_TRUE;
    if(web_form_update_node(state(ctx)->document,c,NULL,checked))return JS_FALSE;
    invalidate(ctx,c->node);return JS_TRUE;
}
static JSValue form_selected(JSContext *ctx,JSValueConst self){
    web_control_t *c=form_state(ctx,self);return JS_NewInt32(ctx,c&&c->kind==WEB_FORM_SELECT?c->selected:-1);
}
static JSValue form_selected_set(JSContext *ctx,JSValueConst self,JSValueConst val){
    web_control_t *c=form_state(ctx,self);int32_t index;
    if(JS_ToInt32(ctx,&index,val)||mutation(ctx,0))return JS_EXCEPTION;
    if(c&&c->kind==WEB_FORM_SELECT){
        if(index<0||(unsigned)index>=c->option_count)index=-1;
        if(c->selected==index)return JS_UNDEFINED;
        if(web_form_update_selection(c,index))return JS_ThrowInternalError(ctx,"selection failed");
        invalidate(ctx,c->node);
    }
    return JS_UNDEFINED;
}
static JSValue geometry(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self;web_script_t *s=state(ctx);
    double rect[4]={0},clipped[4]={0};int present=0;
    if(argc&&!JS_IsNull(argv[0])&&!JS_IsUndefined(argv[0])){
        lxb_dom_node_t *n=node(ctx,argv[0]);if(!n)return JS_EXCEPTION;
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return JS_ThrowTypeError(ctx,"element required");
        /* A valid element remains queryable when a bounded layout snapshot
         * cannot be produced in this turn. Do not abort feature probes. */
        if(web_document_geometry(s,n,rect,clipped,&present)){
            memset(rect,0,sizeof(rect));memset(clipped,0,sizeof(clipped));present=0;
        }
    }
    JSValue out=JS_NewArray(ctx);if(JS_IsException(out))return out;
    double values[11]={rect[0],rect[1],rect[2],rect[3],clipped[0],clipped[1],clipped[2],clipped[3],present,s->viewport,
        s->document&&s->document->viewport_height>0?s->document->viewport_height:768};
    for(unsigned i=0;i<11;i++)if(JS_SetPropertyUint32(ctx,out,i,JS_NewFloat64(ctx,values[i]))<0){JS_FreeValue(ctx,out);return JS_EXCEPTION;}
    return out;
}
static JSValue compat_mode(JSContext *ctx,JSValueConst self){
    if(!node(ctx,self))return JS_EXCEPTION;
    return JS_NewString(ctx,state(ctx)->dom->dom_document.compat_mode==LXB_DOM_DOCUMENT_CMODE_QUIRKS?"BackCompat":"CSS1Compat");
}
static JSValue window_metrics(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;(void)argc;(void)argv;
    web_script_t *s=state(ctx);web_document_t *d=s->document;
    web_window_metrics_t m=d?d->window:(web_window_metrics_t){0};
    int w=s->viewport,h=d&&d->viewport_height>0?d->viewport_height:768;
    double v[]={w,h,m.outer_width>0?m.outer_width:w,m.outer_height>0?m.outer_height:h,
        m.screen_x,m.screen_y,m.screen_width,m.screen_height,m.avail_width,m.avail_height,
        m.color_depth,m.device_pixel_ratio>0?m.device_pixel_ratio:1,
        0,d?d->page_scroll/(double)(d->page_zoom>0?d->page_zoom:1):0};
    JSValue out=JS_NewArray(ctx);if(JS_IsException(out))return out;
    for(unsigned i=0;i<sizeof(v)/sizeof(*v);i++)if(JS_SetPropertyUint32(ctx,out,i,JS_NewFloat64(ctx,v[i]))<0){JS_FreeValue(ctx,out);return JS_EXCEPTION;}
    return out;
}
static JSValue box_metrics(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;if(!argc)return JS_ThrowTypeError(ctx,"element required");
    lxb_dom_node_t *n=node(ctx,argv[0]);if(!n)return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return JS_ThrowTypeError(ctx,"element required");
    double v[12]={0};lxb_dom_node_t *parent=NULL;
    if(web_document_box_metrics(state(ctx),n,v,&parent)){memset(v,0,sizeof(v));parent=NULL;}
    JSValue out=JS_NewArray(ctx);if(JS_IsException(out))return out;
    for(unsigned i=0;i<12;i++)if(JS_SetPropertyUint32(ctx,out,i,JS_NewFloat64(ctx,v[i]))<0){JS_FreeValue(ctx,out);return JS_EXCEPTION;}
    if(JS_SetPropertyUint32(ctx,out,12,web_dom_wrap(ctx,parent))<0){JS_FreeValue(ctx,out);return JS_EXCEPTION;}
    return out;
}
static JSValue request_scroll(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;web_document_t *d=state(ctx)->document;
    if(!d||argc<3)return JS_UNDEFINED;
    lxb_dom_node_t *n=NULL;
    if(!JS_IsNull(argv[0])){n=node(ctx,argv[0]);if(!n)return JS_EXCEPTION;}
    int32_t axis=0;double value=0;
    if(JS_ToInt32(ctx,&axis,argv[1])||JS_ToFloat64(ctx,&value,argv[2]))return JS_EXCEPTION;
    if(axis!=0&&axis!=1)return JS_UNDEFINED;
    int v=value>0?(value>1000000?1000000:(int)value):0;
    unsigned i=0;
    for(;i<d->scroll_request_count;i++)if(d->scroll_requests[i].node==n&&d->scroll_requests[i].axis==axis)break;
    if(i==32)return JS_UNDEFINED;
    if(i==d->scroll_request_count)d->scroll_request_count++;
    d->scroll_requests[i].node=n;d->scroll_requests[i].axis=axis;d->scroll_requests[i].value=v;
    return JS_UNDEFINED;
}
static const JSCFunctionListEntry methods[]={
    JS_CGETSET_DEF("compatMode",compat_mode,NULL), JS_CGETSET_DEF("body",body,NULL), JS_CGETSET_DEF("head",head,NULL), JS_CGETSET_DEF("documentElement",root,NULL),
    JS_CGETSET_DEF("namespaceURI",namespace_uri,NULL), JS_CGETSET_DEF("nodeName",node_name,NULL), JS_CGETSET_DEF("tagName",tag_name,NULL), JS_CGETSET_DEF("localName",local_name,NULL),
    JS_CGETSET_DEF("ownerDocument",owner_document,NULL), JS_CGETSET_DEF("lastChild",last_child,NULL),
    JS_CGETSET_DEF("previousSibling",previous_sibling,NULL), JS_CGETSET_DEF("childNodes",child_nodes,NULL),
    JS_CGETSET_DEF("currentScript",current_script,NULL), JS_CGETSET_DEF("title",title,NULL), JS_CGETSET_DEF("nodeType",node_type,NULL),
    JS_CGETSET_DEF("parentElement",parent_element,NULL), JS_CGETSET_DEF("children",children,NULL),
    JS_CGETSET_DEF("firstElementChild",first_element,NULL), JS_CGETSET_DEF("nextElementSibling",next_element,NULL),
    JS_CGETSET_DEF("parentNode",parent,NULL), JS_CGETSET_DEF("firstChild",first_child,NULL),
    JS_CGETSET_DEF("nextSibling",next_sibling,NULL), JS_CGETSET_DEF("textContent",get_text,set_text),
    JS_CGETSET_DEF("innerHTML",get_html,set_html),
    JS_CGETSET_DEF("__formValue",form_value,NULL), JS_CFUNC_DEF("__setFormValue",1,form_value_set),
    JS_CGETSET_DEF("__formChecked",form_checked,NULL), JS_CFUNC_DEF("__setFormChecked",1,form_checked_set),
    JS_CGETSET_DEF("__formSelected",form_selected,form_selected_set),
    JS_CFUNC_DEF("createDocumentFragment",0,create_fragment), JS_CFUNC_DEF("insertBefore",2,insert_before),
    JS_CGETSET_DEF("isConnected",is_connected,NULL), JS_CFUNC_DEF("getRootNode",0,root_node),
    JS_CFUNC_DEF("replaceChild",2,replace_child), JS_CFUNC_DEF("matches",1,matches_selector),
    JS_CFUNC_DEF("contains",1,contains_node), JS_CFUNC_DEF("hasChildNodes",0,has_children),
    JS_CFUNC_DEF("getAttributeNames",0,attribute_names),
    JS_CFUNC_DEF("getElementById",1,by_id), JS_CFUNC_DEF("querySelector",1,query_one),
    JS_CFUNC_DEF("querySelectorAll",1,query_all), JS_CFUNC_DEF("createElement",1,create_element),
    JS_CFUNC_DEF("createElementNS",2,create_element_ns), JS_CFUNC_DEF("cloneNode",1,clone_node), JS_CFUNC_DEF("createComment",1,create_comment),
    JS_CFUNC_DEF("createTextNode",1,create_text), JS_CFUNC_DEF("appendChild",1,append_child),
    JS_CFUNC_DEF("removeChild",1,remove_child), JS_CFUNC_DEF("getAttribute",1,get_attr),
    JS_CFUNC_DEF("hasAttribute",1,has_attr), JS_CFUNC_DEF("setAttribute",2,set_attr), JS_CFUNC_DEF("removeAttribute",1,remove_attr)
};
int web_dom_install(web_script_t *s) {
    pthread_once(&class_once,class_id);
    JSClassDef def={.class_name="DOMNode"};
    if(JS_NewClass(s->rt,node_class,&def)<0) return -1;
    JSContext *ctx=s->ctx;
    JSValue proto=JS_NewObject(ctx);
    if(JS_IsException(proto)) return -1;
    if(JS_SetPropertyFunctionList(ctx,proto,methods,sizeof(methods)/sizeof(methods[0]))<0) { JS_FreeValue(ctx,proto); return -1; }
    JS_SetClassProto(ctx,node_class,proto);
    JSValue global=JS_GetGlobalObject(ctx);
    JSValue document=web_dom_wrap(ctx,lxb_dom_interface_node(s->dom));
    int rc=-1;
    if(JS_IsException(document)) goto done;
    if(JS_SetPropertyStr(ctx,global,"document",document)<0 ||
       JS_SetPropertyStr(ctx,global,"window",JS_DupValue(ctx,global))<0 ||
       JS_SetPropertyStr(ctx,global,"self",JS_DupValue(ctx,global))<0) goto done;
    if(JS_SetPropertyStr(ctx,global,"__webDOMRevision",JS_NewCFunction(ctx,dom_revision,"domRevision",0))<0 ||
       JS_SetPropertyStr(ctx,global,"__webInstallTypes",JS_NewCFunction(ctx,install_types,"installTypes",1))<0 ||
       JS_SetPropertyStr(ctx,global,"__webImageInfo",JS_NewCFunction(ctx,image_info,"imageInfo",1))<0 ||
       JS_SetPropertyStr(ctx,global,"__webCSSSupports",JS_NewCFunction(ctx,css_supports,"supports",2))<0 ||
       JS_SetPropertyStr(ctx,global,"__webCSSMedia",JS_NewCFunction(ctx,css_media,"media",1))<0 ||
       JS_SetPropertyStr(ctx,global,"__webViewport",JS_NewCFunction(ctx,viewport_width,"viewport",0))<0 ||
       JS_SetPropertyStr(ctx,global,"__webGeometry",JS_NewCFunction(ctx,geometry,"geometry",1))<0 ||
       JS_SetPropertyStr(ctx,global,"__webWindowMetrics",JS_NewCFunction(ctx,window_metrics,"windowMetrics",0))<0 ||
       JS_SetPropertyStr(ctx,global,"__webBoxMetrics",JS_NewCFunction(ctx,box_metrics,"boxMetrics",1))<0 ||
       JS_SetPropertyStr(ctx,global,"__webScroll",JS_NewCFunction(ctx,request_scroll,"scroll",3))<0 ||
       JS_SetPropertyStr(ctx,global,"__webComputedStyle",JS_NewCFunction(ctx,computed_style,"computed",1))<0)goto done;
    /* Do not expose blocking Atomics or shared memory before web isolation. */
    if(JS_SetPropertyStr(ctx,global,"Atomics",JS_UNDEFINED)<0 ||
       JS_SetPropertyStr(ctx,global,"SharedArrayBuffer",JS_UNDEFINED)<0) goto done;
    rc=0;
done:
    JS_FreeValue(ctx,global); return rc;
}
