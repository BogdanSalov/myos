/* A small, live DOM bridge. Every wrapper references a Lexbor node owned
 * by the document; detached nodes stay alive until the document is destroyed. */
#include "script.h"
#include "../style/cascade.h"
#include <lexbor/dom/interfaces/document.h>
#include <lexbor/dom/interfaces/element.h>
#include <lexbor/html/interfaces/element.h>
#include <lexbor/css/css.h>
#include <lexbor/selectors/selectors.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static JSClassID node_class;
static pthread_once_t class_once=PTHREAD_ONCE_INIT;
static void class_id(void) { JS_NewClassID(&node_class); }
static web_script_t *state(JSContext *ctx) { return JS_GetContextOpaque(ctx); }
static lxb_dom_node_t *node(JSContext *ctx,JSValueConst self) {
    return JS_GetOpaque2(ctx,self,node_class);
}
JSValue web_dom_wrap(JSContext *ctx,lxb_dom_node_t *n) {
    if(!n) return JS_NULL;
    web_script_t *s=state(ctx);
    for(size_t i=0;i<s->count;i++) if(s->wrappers[i].node==n) return JS_DupValue(ctx,s->wrappers[i].value);
    if(s->count==WEB_JS_WRAPPERS) return JS_ThrowRangeError(ctx,"DOM wrapper budget");
    JSValue v=JS_NewObjectClass(ctx,node_class);
    if(JS_IsException(v)) return v;
    JS_SetOpaque(v,n);
    s->wrappers[s->count++]=(web_js_wrapper_t){n,JS_DupValue(ctx,v)};
    return v;
}
static int mutation(JSContext *ctx,size_t bytes) {
    web_script_t *s=state(ctx);
    if(s->mutations>=1024 || bytes>32768 || bytes>262144-s->bytes) {
        JS_ThrowRangeError(ctx,"DOM mutation budget"); return -1;
    }
    s->mutations++; s->bytes+=bytes; return 0;
}
static int structural(lxb_dom_node_t *n) {
    return n->type==LXB_DOM_NODE_TYPE_DOCUMENT || n->local_name==LXB_TAG_HTML ||
           n->local_name==LXB_TAG_HEAD || n->local_name==LXB_TAG_BODY;
}
static JSValue body(JSContext *ctx,JSValueConst self) {
    if(!node(ctx,self)) return JS_EXCEPTION;
    return web_dom_wrap(ctx,lxb_dom_interface_node(lxb_html_document_body_element(state(ctx)->dom)));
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
static JSValue node_type(JSContext *ctx,JSValueConst self) {
    lxb_dom_node_t *n=node(ctx,self); return n?JS_NewInt32(ctx,n->type):JS_EXCEPTION;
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
    if(mutation(ctx,len)) { JS_FreeCString(ctx,v); return JS_EXCEPTION; }
    /* Lexbor may destroy existing children; detach first to keep JS handles valid. */
    if(n->type==LXB_DOM_NODE_TYPE_ELEMENT) while(n->first_child) lxb_dom_node_remove(n->first_child);
    lxb_status_t rc=lxb_dom_node_text_content_set(n,(const lxb_char_t *)v,len);
    JS_FreeCString(ctx,v);
    return rc==LXB_STATUS_OK?JS_UNDEFINED:JS_ThrowInternalError(ctx,"textContent failed");
}
static JSValue set_html(JSContext *ctx,JSValueConst self,JSValueConst value) {
    lxb_dom_node_t *n=node(ctx,self); if(!n) return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT || n->ns!=LXB_NS_HTML || n->local_name==LXB_TAG_HTML)
        return JS_ThrowTypeError(ctx,"unsupported innerHTML target");
    size_t len=0; const char *v=JS_ToCStringLen(ctx,&len,value); if(!v) return JS_EXCEPTION;
    if(mutation(ctx,len)) { JS_FreeCString(ctx,v); return JS_EXCEPTION; }
    lxb_dom_node_t *fragment=lxb_html_document_parse_fragment(state(ctx)->dom,lxb_dom_interface_element(n),(const lxb_char_t *)v,len);
    JS_FreeCString(ctx,v);
    if(!fragment) return JS_ThrowInternalError(ctx,"fragment parse failed");
    while(n->first_child) lxb_dom_node_remove(n->first_child);
    while(fragment->first_child) {
        lxb_dom_node_t *ch=fragment->first_child;
        lxb_dom_node_remove(ch); lxb_dom_node_insert_child(n,ch);
    }
    lxb_dom_node_destroy(fragment);
    return JS_UNDEFINED;
}
static JSValue make_node(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv,int text) {
    if(!node(ctx,self)) return JS_EXCEPTION;
    if(argc<1) return JS_ThrowTypeError(ctx,"missing argument");
    size_t len=0; const char *v=JS_ToCStringLen(ctx,&len,argv[0]); if(!v) return JS_EXCEPTION;
    if((!text && (!len || len>128 || memchr(v,0,len))) || mutation(ctx,len)) {
        JS_FreeCString(ctx,v); return JS_ThrowRangeError(ctx,"invalid node or mutation budget");
    }
    lxb_dom_document_t *doc=&state(ctx)->dom->dom_document;
    lxb_dom_node_t *n=text?lxb_dom_interface_node(lxb_dom_document_create_text_node(doc,(const lxb_char_t *)v,len)):
        lxb_dom_interface_node(lxb_dom_document_create_element(doc,(const lxb_char_t *)v,len,NULL));
    JS_FreeCString(ctx,v);
    return n?web_dom_wrap(ctx,n):JS_ThrowInternalError(ctx,"node creation failed");
}
static JSValue create_element(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    return make_node(ctx,self,argc,argv,0);
}
static JSValue create_text(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    return make_node(ctx,self,argc,argv,1);
}
static JSValue change_child(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv,int remove) {
    lxb_dom_node_t *n=node(ctx,self); if(!n) return JS_EXCEPTION;
    if(argc<1) return JS_ThrowTypeError(ctx,"missing child");
    lxb_dom_node_t *child=node(ctx,argv[0]); if(!child) return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT || structural(child))
        return JS_ThrowTypeError(ctx,"cannot modify document structure");
    if(mutation(ctx,0)) return JS_EXCEPTION;
    lxb_dom_exception_code_t rc=remove?lxb_dom_node_remove_child(n,child):lxb_dom_node_append_child(n,child);
    return rc==LXB_DOM_EXCEPTION_OK?JS_DupValue(ctx,argv[0]):JS_ThrowTypeError(ctx,"invalid child operation");
}
static JSValue append_child(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    return change_child(ctx,self,argc,argv,0);
}
static JSValue remove_child(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    return change_child(ctx,self,argc,argv,1);
}
static JSValue attribute(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv,int op) {
    lxb_dom_node_t *n=node(ctx,self); if(!n) return JS_EXCEPTION;
    if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT || argc<(op==1?2:1)) return JS_ThrowTypeError(ctx,"invalid attribute operation");
    size_t len=0; const char *name=JS_ToCStringLen(ctx,&len,argv[0]); if(!name) return JS_EXCEPTION;
    if(!len || len>128 || memchr(name,0,len)) { JS_FreeCString(ctx,name); return JS_ThrowTypeError(ctx,"invalid attribute name"); }
    lxb_dom_element_t *el=lxb_dom_interface_element(n);
    JSValue out=JS_UNDEFINED;
    if(op==0) {
        size_t nval=0; const lxb_char_t *v=lxb_dom_element_get_attribute(el,(const lxb_char_t *)name,len,&nval);
        out=v?JS_NewStringLen(ctx,(const char *)v,nval):JS_NULL;
    } else if(op==1) {
        size_t nval=0; const char *v=JS_ToCStringLen(ctx,&nval,argv[1]);
        if(!v) out=JS_EXCEPTION;
        else {
            if(nval>32768 || mutation(ctx,len+nval)) out=JS_ThrowRangeError(ctx,"attribute budget");
            else if(!lxb_dom_element_set_attribute(el,(const lxb_char_t *)name,len,(const lxb_char_t *)v,nval))
                out=JS_ThrowInternalError(ctx,"attribute update failed");
            JS_FreeCString(ctx,v);
        }
    } else {
        if(mutation(ctx,len)) out=JS_EXCEPTION;
        else lxb_dom_element_remove_attribute(el,(const lxb_char_t *)name,len);
    }
    JS_FreeCString(ctx,name); return out;
}
static JSValue get_attr(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) { return attribute(ctx,self,argc,argv,0); }
static JSValue set_attr(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) { return attribute(ctx,self,argc,argv,1); }
static JSValue remove_attr(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) { return attribute(ctx,self,argc,argv,2); }
static JSValue by_id(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    lxb_dom_node_t *root=node(ctx,self); if(!root) return JS_EXCEPTION;
    if(argc<1 || ++state(ctx)->queries>512) return JS_ThrowRangeError(ctx,"DOM query budget");
    size_t len=0; const char *id=JS_ToCStringLen(ctx,&len,argv[0]); if(!id) return JS_EXCEPTION;
    lxb_dom_node_t *n=root->first_child,*found=NULL;
    unsigned visited=0;
    while(n && ++visited<=32768) {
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
typedef struct { lxb_dom_node_t *nodes[512]; unsigned count; } found_t;
static lxb_status_t found(lxb_dom_node_t *n,lxb_css_selector_specificity_t spec,void *ctx) {
    (void)spec;
    found_t *f=ctx;
    if(f->count<512) f->nodes[f->count++]=n;
    return LXB_STATUS_OK;
}
static JSValue query(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv,int all) {
    lxb_dom_node_t *root=node(ctx,self); if(!root) return JS_EXCEPTION;
    if(argc<1 || ++state(ctx)->queries>512) return JS_ThrowRangeError(ctx,"DOM query budget");
    size_t len=0; const char *v=JS_ToCStringLen(ctx,&len,argv[0]); if(!v) return JS_EXCEPTION;
    lxb_css_parser_t *p=NULL; lxb_css_memory_t *m=NULL; lxb_selectors_t *selectors=NULL;
    found_t f={0}; JSValue out=JS_NULL; int ok=0;
    if(len>256 || !len) goto done;
    p=lxb_css_parser_create(); m=lxb_css_memory_create(); selectors=lxb_selectors_create();
    if(!p || !m || !selectors || lxb_css_memory_init(m,128)!=LXB_STATUS_OK ||
       lxb_css_parser_init(p,NULL)!=LXB_STATUS_OK || lxb_selectors_init(selectors)!=LXB_STATUS_OK) goto done;
    p->memory=m;
    lxb_css_selector_list_t *list=lxb_css_selectors_parse(p,(const lxb_char_t *)v,len);
    if(!web_selector_supported(list)) goto done;
    lxb_selectors_opt_set(selectors,LXB_SELECTORS_OPT_MATCH_FIRST);
    if(lxb_selectors_find(selectors,root,list,found,&f)!=LXB_STATUS_OK) goto done;
    ok=1;
done:
    if(selectors) lxb_selectors_destroy(selectors,true);
    if(p) lxb_css_parser_destroy(p,true);
    if(m) lxb_css_memory_destroy(m,true);
    JS_FreeCString(ctx,v);
    if(!ok) return JS_ThrowTypeError(ctx,"invalid or unsupported selector");
    if(!all) return web_dom_wrap(ctx,f.count?f.nodes[0]:NULL);
    out=JS_NewArray(ctx);
    if(JS_IsException(out)) return out;
    for(unsigned i=0;i<f.count;i++) {
        JSValue val=web_dom_wrap(ctx,f.nodes[i]);
        if(JS_IsException(val) || JS_SetPropertyUint32(ctx,out,i,val)<0) { JS_FreeValue(ctx,out); return JS_EXCEPTION; }
    }
    return out;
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
    for(n=n->first_child;n && i<512 && visited++<32768;n=n->next) {
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;
        JSValue v=web_dom_wrap(ctx,n);
        if(JS_IsException(v)||JS_SetPropertyUint32(ctx,out,i++,v)<0){JS_FreeValue(ctx,out);return JS_EXCEPTION;}
    }
    return out;
}
static JSValue query_one(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) { return query(ctx,self,argc,argv,0); }
static JSValue query_all(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) { return query(ctx,self,argc,argv,1); }

static const JSCFunctionListEntry methods[]={
    JS_CGETSET_DEF("body",body,NULL), JS_CGETSET_DEF("documentElement",root,NULL),
    JS_CGETSET_DEF("title",title,NULL), JS_CGETSET_DEF("nodeType",node_type,NULL),
    JS_CGETSET_DEF("parentElement",parent_element,NULL), JS_CGETSET_DEF("children",children,NULL),
    JS_CGETSET_DEF("firstElementChild",first_element,NULL), JS_CGETSET_DEF("nextElementSibling",next_element,NULL),
    JS_CGETSET_DEF("parentNode",parent,NULL), JS_CGETSET_DEF("firstChild",first_child,NULL),
    JS_CGETSET_DEF("nextSibling",next_sibling,NULL), JS_CGETSET_DEF("textContent",get_text,set_text),
    JS_CGETSET_DEF("innerHTML",NULL,set_html),
    JS_CFUNC_DEF("getElementById",1,by_id), JS_CFUNC_DEF("querySelector",1,query_one),
    JS_CFUNC_DEF("querySelectorAll",1,query_all), JS_CFUNC_DEF("createElement",1,create_element),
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
    /* Do not expose blocking Atomics or shared memory before web isolation. */
    if(JS_SetPropertyStr(ctx,global,"Atomics",JS_UNDEFINED)<0 ||
       JS_SetPropertyStr(ctx,global,"SharedArrayBuffer",JS_UNDEFINED)<0) goto done;
    rc=0;
done:
    JS_FreeValue(ctx,global); return rc;
}
