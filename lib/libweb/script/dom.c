/* Nodes as objects of scripts: the tree, attributes, text, lists that follow
 * the document, selectors and places. The rest of the DOM is js/dom.js.
 * Interface: core.h. */
#include "core.h"
#include <lexbor/html/interfaces/template_element.h>
#include <lexbor/html/serialize.h>
#include <lexbor/dom/interfaces/document_type.h>
#include <lexbor/dom/interfaces/document_fragment.h>
#include <lexbor/dom/interfaces/processing_instruction.h>
#include <lexbor/ns/ns.h>
#include <lexbor/tag/tag.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

lxb_status_t lxb_dom_element_qualified_name_set(lxb_dom_element_t *,const lxb_char_t *prefix,size_t,const lxb_char_t *name,size_t); /* exported, but in no header */
enum { LIST_STATIC, LIST_KIDS, LIST_NODES, LIST_TAG, LIST_CLASS, LIST_NAME, LIST_LINKS, LIST_ANCHORS, LIST_IMAGES, LIST_FORMS, LIST_SCRIPTS, LIST_EMBEDS, LIST_OPTIONS, LIST_SELECTED, LIST_ELEMENTS, LIST_ROWS, LIST_CELLS, LIST_BODIES, LIST_AREAS, LIST_RADIO };
typedef struct { int kind; JSValue root; char *name; size_t length; uint32_t version; web_node_t **v; size_t count,capacity; lxb_tag_id_t tag; web_node_t *last; size_t last_at; } list_t;
static JSClassID node_class,list_class,named_class;

/* ---- nodes and their objects ---- */
web_node_t *web_node_of(JSValueConst v){return JS_GetOpaque(v,node_class);}
static web_page_t *page_of(const web_node_t *n){return n->type==LXB_DOM_NODE_TYPE_DOCUMENT?((const lxb_dom_document_t *)n)->user:n->owner_document->user;}
static int is_element(const web_node_t *n){return n&&n->type==LXB_DOM_NODE_TYPE_ELEMENT;}
static int is_text(const web_node_t *n){return n->type==LXB_DOM_NODE_TYPE_TEXT||n->type==LXB_DOM_NODE_TYPE_CDATA_SECTION||n->type==LXB_DOM_NODE_TYPE_COMMENT||n->type==LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION;}
static int proto_of(const web_node_t *n){
    switch((int)n->type){
    case LXB_DOM_NODE_TYPE_ELEMENT:break;
    case LXB_DOM_NODE_TYPE_TEXT:return PROTO_TEXT;
    case LXB_DOM_NODE_TYPE_CDATA_SECTION:return PROTO_CDATA;
    case LXB_DOM_NODE_TYPE_COMMENT:return PROTO_COMMENT;
    case LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION:return PROTO_PI;
    case LXB_DOM_NODE_TYPE_DOCUMENT:return PROTO_DOCUMENT;
    case LXB_DOM_NODE_TYPE_DOCUMENT_TYPE:return PROTO_DOCTYPE;
    default:return web_extra_of(n)&&web_extra_of(n)->host?PROTO_SHADOW:PROTO_FRAGMENT;
    }
    if(n->ns==LXB_NS_SVG)return PROTO_SVG;
    if(n->ns!=LXB_NS_HTML)return PROTO_ELEMENT;
    if(n->local_name<LXB_TAG__LAST_ENTRY)return (int)n->local_name;
    size_t k;const char *t=(const char *)lxb_dom_element_local_name((lxb_dom_element_t *)(uintptr_t)n,&k);return t&&memchr(t,'-',k)?PROTO_HTML:PROTO_UNKNOWN;
}
JSValue web_wrap(JSContext *c,web_node_t *n){
    if(!n)return JS_NULL;
    web_extra_t *e=web_extra(n);if(!e)return JS_ThrowOutOfMemory(c);
    if(e->wrapper)return JS_DupValue(c,JS_MKPTR(JS_TAG_OBJECT,e->wrapper));
    web_script_t *s=page_of(n)->script;if(!s)return JS_NULL;
    int k=proto_of(n);if(JS_IsUndefined(s->proto[k]))k=n->ns==LXB_NS_HTML&&k<PROTO_ELEMENT?PROTO_HTML:k==PROTO_SVG_ROOT||k==PROTO_SVG_GRAPHICS?PROTO_SVG:PROTO_ELEMENT;
    JSValue proto=JS_DupValue(s->ctx,s->proto[k]);
    if(k==PROTO_SVG&&JS_IsObject(s->svg)){ /* by the name of the tag */
        size_t z;const char *t=(const char *)lxb_dom_element_local_name((lxb_dom_element_t *)n,&z);char low[40];if(z<sizeof(low)){for(size_t i=0;i<z;i++)low[i]=(char)(t[i]>='A'&&t[i]<='Z'?t[i]+32:t[i]);low[z]=0;JSValue o=JS_GetPropertyStr(s->ctx,s->svg,low);if(JS_IsObject(o)){JS_FreeValue(s->ctx,proto);proto=o;}else JS_FreeValue(s->ctx,o);}
    }
    JSValue v=JS_NewObjectProtoClass(s->ctx,proto,node_class);JS_FreeValue(s->ctx,proto);if(JS_IsException(v))return v;
    JS_SetOpaque(v,n);e->wrapper=JS_VALUE_GET_PTR(v);return JS_DupValue(c,v);
}
static JSValue illegal(JSContext *c){return JS_ThrowTypeError(c,"Illegal invocation");}
#define ME web_node_t *me=web_node_of(self);if(!me)return illegal(c);WEB_SCRIPT(c);p=page_of(me)
#define ELEMENT ME;if(!is_element(me))return illegal(c);lxb_dom_element_t *el=(lxb_dom_element_t *)me;(void)el
#define GET(name) static JSValue name(JSContext *c,JSValueConst self)
#define SET(name) static JSValue name(JSContext *c,JSValueConst self,JSValueConst v)
#define FN(name) static WEB_FN(name)
#define BOOL(x) JS_NewBool(c,(x)!=0)
#define NUM(x) JS_NewFloat64(c,(double)(x))
#define DONE(r) do{web_reactions(s);return (r);}while(0)
static JSValue text_value(JSContext *c,const lexbor_str_t *t){return t&&t->data?JS_NewStringLen(c,(const char *)t->data,t->length):JS_NewString(c,"");}

/* ---- the tree ---- */
static web_node_t *next_element(web_node_t *n){while(n&&n->type!=LXB_DOM_NODE_TYPE_ELEMENT)n=n->next;return n;}
static web_node_t *prev_element(web_node_t *n){while(n&&n->type!=LXB_DOM_NODE_TYPE_ELEMENT)n=n->prev;return n;}
GET(get_type){ME;return JS_NewInt32(c,(int)me->type);}
GET(get_name){
    ME;size_t k;const lxb_char_t *t;
    if(me->type==LXB_DOM_NODE_TYPE_ELEMENT&&me->ns!=LXB_NS_HTML)t=lxb_dom_element_qualified_name((lxb_dom_element_t *)me,&k);else t=lxb_dom_node_name(me,&k);
    return t?JS_NewStringLen(c,(const char *)t,k):JS_NewString(c,"");
}
GET(get_parent){ME;return web_wrap(c,me->parent);}
GET(get_parent_element){ME;return web_wrap(c,is_element(me->parent)?me->parent:NULL);}
GET(get_first){ME;return web_wrap(c,me->first_child);}
GET(get_last){ME;return web_wrap(c,me->last_child);}
GET(get_next){ME;return web_wrap(c,me->next);}
GET(get_prev){ME;return web_wrap(c,me->prev);}
GET(get_first_element){ME;return web_wrap(c,next_element(me->first_child));}
GET(get_last_element){ME;return web_wrap(c,prev_element(me->last_child));}
GET(get_next_element){ME;return web_wrap(c,next_element(me->next));}
GET(get_prev_element){ME;return web_wrap(c,prev_element(me->prev));}
GET(get_element_count){ME;int k=0;for(web_node_t *e=next_element(me->first_child);e;e=next_element(e->next))k++;return JS_NewInt32(c,k);}
GET(get_document){ME;return me->type==LXB_DOM_NODE_TYPE_DOCUMENT?JS_NULL:web_wrap(c,(web_node_t *)me->owner_document);}
GET(get_connected){ME;if(web_connected(p,me))return JS_TRUE;web_node_t *r=me;for(;;){while(r->parent)r=r->parent;web_extra_t *e=web_extra_of(r);if(!e||!e->host)break;r=e->host;}return BOOL(r->type==LXB_DOM_NODE_TYPE_DOCUMENT);}
GET(get_text){ME;if(me->type==LXB_DOM_NODE_TYPE_DOCUMENT||me->type==LXB_DOM_NODE_TYPE_DOCUMENT_TYPE)return JS_NULL;size_t k;char *t=web_text(me,&k);JSValue r=t?JS_NewStringLen(c,t,k):JS_ThrowOutOfMemory(c);free(t);return r;}
GET(get_data){ME;return is_text(me)?text_value(c,&((lxb_dom_character_data_t *)me)->data):JS_NULL;}
static void text_set(web_page_t *p,web_node_t *me,const char *t,size_t k){
    lxb_dom_character_data_t *d=(lxb_dom_character_data_t *)me;char *old=web_script_watches(p)?strndup((const char *)d->data.data,d->data.length):NULL;
    lxb_dom_character_data_replace(d,(const lxb_char_t *)t,k,0,d->data.length);d->data.length=k;if(d->data.data)d->data.data[k]=0;
    web_page_text_changed(p,me);if(old)web_script_changed(p,me,2,NULL,old,NULL,NULL,NULL,NULL);
    free(old);
}
SET(set_data){ME;if(!is_text(me))return JS_UNDEFINED;size_t k;const char *t=JS_IsNull(v)?strdup(""):web_str(c,v,&k);if(!t)return JS_EXCEPTION;if(JS_IsNull(v)){text_set(p,me,"",0);free((char *)(uintptr_t)t);return JS_UNDEFINED;}text_set(p,me,t,k);JS_FreeCString(c,t);DONE(JS_UNDEFINED);}
SET(set_text){
    ME;if(is_text(me))return set_data(c,self,v);
    if(me->type==LXB_DOM_NODE_TYPE_DOCUMENT||me->type==LXB_DOM_NODE_TYPE_DOCUMENT_TYPE)return JS_UNDEFINED;
    size_t k=0;const char *t=JS_IsNull(v)?NULL:web_str(c,v,&k);if(!t&&!JS_IsNull(v))return JS_EXCEPTION;
    while(me->first_child)web_remove(p,me->first_child);
    if(k)web_insert(p,me,(web_node_t *)lxb_dom_document_create_text_node(me->owner_document,(const lxb_char_t *)t,k),NULL);
    JS_FreeCString(c,t);DONE(JS_UNDEFINED);
}
static int holds(const web_node_t *up,const web_node_t *n){for(;n;n=n->parent)if(n==up)return 1;return 0;}
static int insert(JSContext *c,web_node_t *parent,web_node_t *n,web_node_t *before){ /* <0: an exception */
    web_page_t *p=page_of(parent);
    if(page_of(n)!=p){web_dom_error(c,"NotSupportedError","The node belongs to another document");return -1;}
    if(parent->type!=LXB_DOM_NODE_TYPE_ELEMENT&&parent->type!=LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT&&parent->type!=LXB_DOM_NODE_TYPE_DOCUMENT){web_dom_error(c,"HierarchyRequestError","This node can't have children");return -1;}
    int host=0;for(const web_node_t *k=parent;k&&!host;){if(k==n)host=1;const web_extra_t *e=web_extra_of(k);k=k->parent?k->parent:e?e->host:NULL;}
    if(host||n->type==LXB_DOM_NODE_TYPE_DOCUMENT){web_dom_error(c,"HierarchyRequestError","The new child contains the parent");return -1;}
    if(parent->type==LXB_DOM_NODE_TYPE_DOCUMENT&&n->type==LXB_DOM_NODE_TYPE_TEXT){web_dom_error(c,"HierarchyRequestError","Text can't stand in the document itself");return -1;}
    if(before&&before->parent!=parent){web_dom_error(c,"NotFoundError","The node before which to insert is not a child of this node");return -1;}
    if(before==n)before=n->next;
    if(n->type==LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT){
        /* All of them first: a script among them may take out the others. */
        size_t count=0;for(web_node_t *k=n->first_child;k;k=k->next)count++;
        if(!count)return 0;
        web_node_t **list=malloc(count*sizeof(*list));if(!list)return -1;
        count=0;for(web_node_t *k=n->first_child;k;k=k->next)list[count++]=k;
        for(size_t i=0;i<count;i++)lxb_dom_node_remove_wo_events(list[i]);
        for(size_t i=0;i<count;i++)if(!list[i]->parent)web_insert(p,parent,list[i],before&&before->parent==parent?before:NULL);
        free(list);return 0;
    }
    if(n->parent)web_remove(p,n);
    if(parent->type==LXB_DOM_NODE_TYPE_DOCUMENT&&is_element(n)&&!((lxb_dom_document_t *)parent)->element)((lxb_dom_document_t *)parent)->element=(lxb_dom_element_t *)n;
    web_insert(p,parent,n,before);return 0;
}
#define NODE_ARG(i,name) web_node_t *name=web_node_of(ARG(i));if(!name)return JS_ThrowTypeError(c,"The argument is not a node")
FN(append_child){ME;NODE_ARG(0,k);if(insert(c,me,k,NULL)<0)return JS_EXCEPTION;DONE(JS_DupValue(c,a[0]));}
FN(insert_before){ME;NODE_ARG(0,k);web_node_t *b=web_node_of(ARG(1));if(insert(c,me,k,b)<0)return JS_EXCEPTION;DONE(JS_DupValue(c,a[0]));}
FN(remove_child){ME;NODE_ARG(0,k);if(k->parent!=me)return web_dom_error(c,"NotFoundError","The node to be removed is not a child of this node");web_remove(p,k);DONE(JS_DupValue(c,a[0]));}
FN(replace_child){ME;NODE_ARG(0,k);NODE_ARG(1,o);if(o->parent!=me)return web_dom_error(c,"NotFoundError","The node to be replaced is not a child of this node");if(k==o)return JS_DupValue(c,a[1]);web_node_t *b=o->next==k?k->next:o->next;if(holds(k,me))return web_dom_error(c,"HierarchyRequestError","The new child contains the parent");web_remove(p,o);if(insert(c,me,k,b&&b->parent==me?b:NULL)<0)return JS_EXCEPTION;DONE(JS_DupValue(c,a[1]));}
FN(remove_self){ME;if(me->parent)web_remove(p,me);DONE(JS_UNDEFINED);}
FN(contains){ME;web_node_t *k=web_node_of(ARG(0));return BOOL(k&&holds(me,k));}
FN(has_children){ME;return BOOL(me->first_child);}
FN(get_root){ME;int all=0;if(JS_IsObject(ARG(0))){JSValue v=JS_GetPropertyStr(c,a[0],"composed");all=JS_ToBool(c,v)>0;JS_FreeValue(c,v);}web_node_t *r=me;for(;;){while(r->parent)r=r->parent;web_extra_t *e=web_extra_of(r);if(!all||!e||!e->host)break;r=e->host;}return web_wrap(c,r);}
FN(compare_position){
    ME;NODE_ARG(0,k);if(k==me)return JS_NewInt32(c,0);
    const web_node_t *x[2]={me,k};int depth[2];for(int i=0;i<2;i++){depth[i]=0;for(const web_node_t *q=x[i];q->parent;q=q->parent)depth[i]++;}
    const web_node_t *u=me,*w=k,*lu=NULL,*lw=NULL;int du=depth[0],dw=depth[1];
    while(du>dw){lu=u;u=u->parent;du--;}
    while(dw>du){lw=w;w=w->parent;dw--;}
    while(u!=w){lu=u;lw=w;u=u->parent;w=w->parent;if(!u||!w)return JS_NewInt32(c,1|32|((uintptr_t)me<(uintptr_t)k?4:2));}
    if(!lu)return JS_NewInt32(c,16|4);
    if(!lw)return JS_NewInt32(c,8|2);
    for(const web_node_t *q=lu->next;q;q=q->next)if(q==lw)return JS_NewInt32(c,4);
    return JS_NewInt32(c,2);
}
static web_node_t *copy_node(web_page_t *p,lxb_dom_document_t *d,web_node_t *n,int deep){
    web_node_t *k;
    if(n->type==LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT)k=(web_node_t *)lxb_dom_document_create_document_fragment(d);
    else{k=d->clone_interface(d,n);if(!k)return NULL;k->user=NULL;k->next=k->prev=k->parent=NULL;if(!is_element(k))k->first_child=k->last_child=NULL;}
    if(!k)return NULL;
    if(n->type==LXB_DOM_NODE_TYPE_ELEMENT){
        web_extra_t *e=web_extra_of(n);if(e&&e->field&&(e->field->value||e->field->checked_set)){web_field_t *f=web_field(k);if(f){if(e->field->value)f->value=strdup(e->field->value);f->checked_set=e->field->checked_set;f->checked=e->field->checked;}}
        if(web_is(n,LXB_TAG_SCRIPT)&&e&&e->started){web_extra_t *x=web_extra(k);if(x)x->started=1;}
        if(deep&&web_is(n,LXB_TAG_TEMPLATE)){lxb_dom_document_fragment_t *from=((lxb_html_template_element_t *)n)->content,*to=((lxb_html_template_element_t *)k)->content;if(from&&to)for(web_node_t *q=((web_node_t *)from)->first_child;q;q=q->next){web_node_t *m=copy_node(p,d,q,1);if(m)lxb_dom_node_insert_child_wo_events((web_node_t *)to,m);}}
    }
    if(deep)for(web_node_t *q=n->first_child;q;q=q->next){web_node_t *m=copy_node(p,d,q,1);if(m)lxb_dom_node_insert_child_wo_events(k,m);}
    return k;
}
FN(clone_node){ME;if(me->type==LXB_DOM_NODE_TYPE_DOCUMENT)return web_dom_error(c,"NotSupportedError","A document can't be cloned");web_node_t *k=copy_node(p,me->owner_document,me,JS_ToBool(c,ARG(0))>0);return k?web_wrap(c,k):JS_ThrowOutOfMemory(c);}
FN(import_node){ME;NODE_ARG(0,k);if(me->type!=LXB_DOM_NODE_TYPE_DOCUMENT)return illegal(c);web_node_t *q=copy_node(p,(lxb_dom_document_t *)me,k,JS_ToBool(c,ARG(1))>0);return q?web_wrap(c,q):JS_ThrowOutOfMemory(c);}
FN(adopt_node){ /* a node stays in its memory: one of another page is copied */
    ME;NODE_ARG(0,k);if(me->type!=LXB_DOM_NODE_TYPE_DOCUMENT)return illegal(c);
    if(k->parent)web_remove(page_of(k),k);
    if(page_of(k)==p){for(web_node_t *q=k;q;q=web_next(q,k))q->owner_document=(lxb_dom_document_t *)me;DONE(JS_DupValue(c,a[0]));}
    web_node_t *q=copy_node(p,(lxb_dom_document_t *)me,k,1);return q?web_wrap(c,q):JS_ThrowOutOfMemory(c);
}
/* append(), before() and the like: strings become text. mode: 0 append, 1 prepend, 2 before, 3 after, 4 replaceWith, 5 replaceChildren */
static JSValue put_all(JSContext *c,JSValueConst self,int n,JSValueConst *a,int mode){
    ME;web_node_t *parent=mode<2||mode==5?me:me->parent,*before=mode==1?me->first_child:mode==2?me:mode==3||mode==4?me->next:NULL,*one=NULL;if(!parent)return JS_UNDEFINED;
    web_node_t *box=NULL;if(n!=1)box=(web_node_t *)lxb_dom_document_create_document_fragment(me->owner_document?me->owner_document:(lxb_dom_document_t *)me);
    while(before&&mode>1&&mode<5){int again=0;for(int i=0;i<n;i++)if(web_node_of(a[i])==before)again=1;if(!again)break;before=before->next;} /* one of the new ones may be the neighbour */
    for(int i=0;i<n;i++){
        web_node_t *k=web_node_of(a[i]);
        if(!k){size_t z;const char *t=web_str(c,a[i],&z);if(!t)return JS_EXCEPTION;k=(web_node_t *)lxb_dom_document_create_text_node(me->type==LXB_DOM_NODE_TYPE_DOCUMENT?(lxb_dom_document_t *)me:me->owner_document,(const lxb_char_t *)t,z);JS_FreeCString(c,t);}
        if(!box)one=k;
        else if(insert(c,box,k,NULL)<0)return JS_EXCEPTION;
    }
    if(mode==4&&one!=me&&me->parent)web_remove(p,me);
    if(mode==5)while(me->first_child)web_remove(p,me->first_child);
    if(mode==5)before=NULL;
    if((one||box)&&insert(c,parent,one?one:box,before)<0)return JS_EXCEPTION;
    DONE(JS_UNDEFINED);
}
FN(normalize){
    ME;for(web_node_t *k=web_next(me,me),*q;k;k=q){
        q=web_next(k,me);if(k->type!=LXB_DOM_NODE_TYPE_TEXT)continue;
        lxb_dom_character_data_t *d=(lxb_dom_character_data_t *)k;
        if(!d->data.length){web_remove(p,k);continue;}
        while(k->next&&k->next->type==LXB_DOM_NODE_TYPE_TEXT){lxb_dom_character_data_t *o=(lxb_dom_character_data_t *)k->next;char *t=malloc(d->data.length+o->data.length+1);if(!t)break;memcpy(t,d->data.data,d->data.length);memcpy(t+d->data.length,o->data.data,o->data.length);size_t z=d->data.length+o->data.length;text_set(p,k,t,z);free(t);web_remove(p,k->next);}
        q=web_next(k,me);
    }
    DONE(JS_UNDEFINED);
}
/* ---- attributes ---- */
static lxb_dom_attr_t *attr_find(lxb_dom_element_t *e,const char *name,size_t k){
    int html=e->node.ns==LXB_NS_HTML;
    for(lxb_dom_attr_t *t=e->first_attr;t;t=t->next){size_t z;const char *q=(const char *)lxb_dom_attr_qualified_name(t,&z);if(q&&z==k&&(html?!strncasecmp(q,name,k):!memcmp(q,name,k)))return t;}
    return NULL;
}
static JSValue attr_value(JSContext *c,lxb_dom_attr_t *t){return t?text_value(c,t->value):JS_NULL;}
FN(get_attribute){ELEMENT;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;JSValue r=attr_value(c,attr_find(el,t,k));JS_FreeCString(c,t);return r;}
FN(has_attribute){ELEMENT;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;int r=attr_find(el,t,k)!=NULL;JS_FreeCString(c,t);return BOOL(r);}
static int good_name(const char *t,size_t k){if(!k)return 0;for(size_t i=0;i<k;i++)if((unsigned char)t[i]<=' '||t[i]=='>'||t[i]=='/'||t[i]=='=')return 0;return 1;}
static void attr_set(web_page_t *p,web_node_t *me,const char *name,const char *value,size_t k){
    char low[64];size_t n=strlen(name);if(me->ns==LXB_NS_HTML&&n<sizeof(low)){for(size_t i=0;i<=n;i++)low[i]=(char)(name[i]>='A'&&name[i]<='Z'?name[i]+32:name[i]);name=low;}
    web_attr_set(p,me,name,value,k);
}
FN(set_attribute){
    ELEMENT;size_t k,z;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    if(!good_name(t,k)){JSValue r=web_dom_error(c,"InvalidCharacterError","'%.60s' is not a valid attribute name",t);JS_FreeCString(c,t);return r;}
    const char *w=web_str(c,ARG(1),&z);if(!w){JS_FreeCString(c,t);return JS_EXCEPTION;}
    attr_set(p,me,t,w,z);JS_FreeCString(c,t);JS_FreeCString(c,w);DONE(JS_UNDEFINED);
}
FN(remove_attribute){ELEMENT;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;if(attr_find(el,t,k))attr_set(p,me,t,NULL,0);JS_FreeCString(c,t);DONE(JS_UNDEFINED);}
FN(toggle_attribute){ELEMENT;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;int has=attr_find(el,t,k)!=NULL,on=n>1&&!JS_IsUndefined(a[1])?JS_ToBool(c,a[1])>0:!has;if(!good_name(t,k)){JS_FreeCString(c,t);return web_dom_error(c,"InvalidCharacterError","Not a valid attribute name");}if(on&&!has)attr_set(p,me,t,"",0);else if(!on&&has)attr_set(p,me,t,NULL,0);JS_FreeCString(c,t);DONE(BOOL(on));}
FN(attribute_names){ELEMENT;JSValue r=JS_NewArray(c);uint32_t i=0;for(lxb_dom_attr_t *t=el->first_attr;t;t=t->next){size_t k;const char *q=(const char *)lxb_dom_attr_qualified_name(t,&k);JS_SetPropertyUint32(c,r,i++,JS_NewStringLen(c,q?q:"",q?k:0));}return r;}
GET(get_id){ELEMENT;return el->attr_id?text_value(c,el->attr_id->value):JS_NewString(c,"");}
GET(get_class){ELEMENT;return el->attr_class?text_value(c,el->attr_class->value):JS_NewString(c,"");}
static JSValue set_simple(JSContext *c,JSValueConst self,JSValueConst v,int magic){ELEMENT;size_t k;const char *t=web_str(c,v,&k);if(!t)return JS_EXCEPTION;web_attr_set(p,me,magic?"class":"id",t,k);JS_FreeCString(c,t);DONE(JS_UNDEFINED);}
GET(get_tag){ELEMENT;return get_name(c,self);}
GET(get_local){ELEMENT;size_t k;const lxb_char_t *t=lxb_dom_element_local_name(el,&k);if(me->ns!=LXB_NS_HTML){t=lxb_dom_element_qualified_name(el,&k);const lxb_char_t *q=t?memchr(t,':',k):NULL;if(q){k-=(size_t)(q+1-t);t=q+1;}}return JS_NewStringLen(c,(const char *)t,t?k:0);}
GET(get_prefix){ELEMENT;size_t k;const lxb_char_t *t=me->prefix?lxb_dom_element_prefix(el,&k):NULL;return t&&k?JS_NewStringLen(c,(const char *)t,k):JS_NULL;}
GET(get_ns){ELEMENT;size_t k;const lxb_char_t *t=me->ns==LXB_NS__UNDEF||me->ns==LXB_NS__ANY?NULL:lxb_ns_by_id(me->owner_document->ns,me->ns,&k);return t?JS_NewStringLen(c,(const char *)t,k):JS_NULL;}
/* A word of class= or another list of words. mode: 0 is it there, 1 add, 2 remove, 3 toggle -> what it is now */
FN(token){
    WEB_SCRIPT(c);NODE_ARG(0,me);if(!is_element(me))return illegal(c);
    p=page_of(me);int mode=0;JS_ToInt32(c,&mode,ARG(3));size_t k,z;const char *name=JS_ToCString(c,ARG(1)),*w=web_str(c,ARG(2),&k);if(!name||!w){JS_FreeCString(c,name);JS_FreeCString(c,w);return JS_EXCEPTION;}
    const char *v=css_attr(me,name,&z);size_t at=0;int found=0;JSValue r=JS_UNDEFINED;
    if(mode){if(!k){r=web_dom_error(c,"SyntaxError","The token must not be empty");goto out;}for(size_t i=0;i<k;i++)if(strchr(" \t\n\r\f",w[i])){r=web_dom_error(c,"InvalidCharacterError","The token must not contain white space");goto out;}}
#define WHITE(x) ((x)==' '||(x)=='\t'||(x)=='\n'||(x)=='\r'||(x)=='\f')
    if(v)for(size_t i=0;i<z&&!found;){while(i<z&&WHITE(v[i]))i++;size_t b=i;while(i<z&&!WHITE(v[i]))i++;if(i-b==k&&k&&!memcmp(v+b,w,k)){found=1;at=b;}}
    if(!mode||(mode==1&&found)||(mode==2&&!found)){r=BOOL(found);goto out;}
    char *o=malloc((v?z:0)+k+2);if(!o)goto out;
    size_t u=0;
    if(found){ /* without it, and with single spaces */
        for(size_t i=0;i<z;){while(i<z&&WHITE(v[i]))i++;size_t b=i;while(i<z&&!WHITE(v[i]))i++;if(i==b||b==at||(i-b==k&&!memcmp(v+b,w,k)))continue;if(u)o[u++]=' ';memcpy(o+u,v+b,i-b);u+=i-b;}
    }else{if(v){while(z&&WHITE(v[z-1]))z--;memcpy(o,v,z);u=z;}if(u)o[u++]=' ';memcpy(o+u,w,k);u+=k;}
    web_attr_set(p,me,name,o,u);free(o);r=BOOL(!found);web_reactions(s);
out:
    JS_FreeCString(c,name);JS_FreeCString(c,w);return r;
}
/* ---- lists ---- */
static void list_free(JSRuntime *rt,JSValue v){list_t *l=JS_GetOpaque(v,list_class);if(l){JS_FreeValueRT(rt,l->root);free(l->name);free(l->v);free(l);}}
static void list_mark(JSRuntime *rt,JSValueConst v,JS_MarkFunc *f){list_t *l=JS_GetOpaque(v,list_class);if(l)JS_MarkValue(rt,l->root,f);}
static int has_word(const char *v,size_t z,const char *w,size_t k){for(size_t i=0;i<z;){while(i<z&&WHITE(v[i]))i++;size_t b=i;while(i<z&&!WHITE(v[i]))i++;if(i-b==k&&k&&!memcmp(v+b,w,k))return 1;}return 0;}
static int wanted(list_t *l,web_page_t *p,web_node_t *root,web_node_t *n){
    switch(l->kind){
    case LIST_TAG:{if(l->length==1&&*l->name=='*')return 1;if(l->tag&&n->ns==LXB_NS_HTML)return n->local_name==l->tag;size_t k;const char *t=(const char *)lxb_dom_element_qualified_name((lxb_dom_element_t *)n,&k);return t&&k==l->length&&(n->ns==LXB_NS_HTML?!strncasecmp(t,l->name,k):!memcmp(t,l->name,k));}
    case LIST_CLASS:{const lxb_dom_attr_t *t=((lxb_dom_element_t *)n)->attr_class;if(!t||!t->value)return 0;for(size_t i=0;i<l->length;){while(i<l->length&&WHITE(l->name[i]))i++;size_t b=i;while(i<l->length&&!WHITE(l->name[i]))i++;if(i>b&&!has_word((const char *)t->value->data,t->value->length,l->name+b,i-b))return 0;}return l->length>0;}
    case LIST_NAME:{size_t k;const char *t=css_attr(n,"name",&k);return t&&k==l->length&&!memcmp(t,l->name,k);}
    case LIST_LINKS:return (web_is(n,LXB_TAG_A)||web_is(n,LXB_TAG_AREA))&&web_has(n,"href");
    case LIST_ANCHORS:return web_is(n,LXB_TAG_A)&&web_has(n,"name");
    case LIST_IMAGES:return web_is(n,LXB_TAG_IMG);
    case LIST_FORMS:return web_is(n,LXB_TAG_FORM);
    case LIST_SCRIPTS:return web_is(n,LXB_TAG_SCRIPT);
    case LIST_EMBEDS:return web_is(n,LXB_TAG_EMBED);
    case LIST_OPTIONS:return web_is(n,LXB_TAG_OPTION);
    case LIST_SELECTED:return web_is(n,LXB_TAG_OPTION)&&web_option_on(n);
    case LIST_ELEMENTS:return ((web_field_kind(n)&&!web_attr_is(n,"type","image"))||web_is(n,LXB_TAG_BUTTON)||web_is(n,LXB_TAG_FIELDSET)||web_is(n,LXB_TAG_OUTPUT)||web_is(n,LXB_TAG_OBJECT)||(web_is(n,LXB_TAG_INPUT)&&!web_attr_is(n,"type","image")))&&!web_is(n,LXB_TAG_PROGRESS)&&!web_is(n,LXB_TAG_METER)&&(web_is(root,LXB_TAG_FIELDSET)?holds(root,n)&&n!=root:web_form_of(p,n)==root);
    case LIST_ROWS:return web_is(n,LXB_TAG_TR)&&(n->parent==root||(n->parent&&n->parent->parent==root&&(web_is(n->parent,LXB_TAG_TBODY)||web_is(n->parent,LXB_TAG_THEAD)||web_is(n->parent,LXB_TAG_TFOOT))));
    case LIST_CELLS:return (web_is(n,LXB_TAG_TD)||web_is(n,LXB_TAG_TH))&&n->parent==root;
    case LIST_BODIES:return web_is(n,LXB_TAG_TBODY)&&n->parent==root;
    case LIST_AREAS:return web_is(n,LXB_TAG_AREA);
    case LIST_RADIO:{size_t k;const char *t=css_attr(n,"name",&k);if(!t||k!=l->length||memcmp(t,l->name,k)){t=css_attr(n,"id",&k);if(!t||k!=l->length||memcmp(t,l->name,k))return 0;}return web_form_of(p,n)==root;}
    default:return 0;
    }
}
static void list_update(list_t *l){
    if(l->kind==LIST_STATIC)return;
    web_node_t *root=web_node_of(l->root);if(!root){l->count=0;return;}
    web_page_t *p=page_of(root);if(l->version==p->version+1&&l->kind!=LIST_SELECTED)return;
    l->version=p->version+1;l->count=0;web_node_t *top=root;
    if(l->kind==LIST_KIDS||l->kind==LIST_NODES){for(web_node_t *n=root->first_child;n;n=n->next)if((l->kind==LIST_NODES||is_element(n))&&!WEB_GROW(l->v,l->capacity,l->count+1))l->v[l->count++]=n;return;}
    if((l->kind==LIST_ELEMENTS||l->kind==LIST_RADIO)&&web_is(root,LXB_TAG_FORM)){while(top->parent)top=top->parent;} /* form= may point here from anywhere */
    for(web_node_t *n=web_next(top,top);n;n=web_next(n,top))if(is_element(n)&&wanted(l,p,root,n)&&!WEB_GROW(l->v,l->capacity,l->count+1))l->v[l->count++]=n;
}
static JSValue list_make(JSContext *c,web_script_t *s,int kind,web_node_t *root,const char *name,size_t k,int proto){
    list_t *l=calloc(1,sizeof(*l));if(!l)return JS_ThrowOutOfMemory(c);
    l->kind=kind;l->root=root?web_wrap(c,root):JS_NULL;if(name){l->name=malloc(k+1);if(l->name){memcpy(l->name,name,k);l->name[k]=0;l->length=k;}}
    if(kind==LIST_TAG&&l->name){char low[40];if(k<sizeof(low)){for(size_t i=0;i<k;i++)low[i]=(char)(name[i]>='A'&&name[i]<='Z'?name[i]+32:name[i]);l->tag=lxb_tag_id_by_name(page_of(root)->document->dom_document.tags,(const lxb_char_t *)low,k);if(l->tag==LXB_TAG__UNDEF)l->tag=0;}}
    if(root&&page_of(root)->script)s=page_of(root)->script;
    JSValue v=JS_NewObjectProtoClass(c,s->proto[proto],list_class);if(JS_IsException(v)){JS_FreeValue(c,l->root);free(l->name);free(l);return v;}
    JS_SetOpaque(v,l);return v;
}
FN(list_new){WEB_SCRIPT(c);int kind=0;JS_ToInt32(c,&kind,ARG(0));NODE_ARG(1,root);size_t k=0;const char *t=JS_IsUndefined(ARG(2))?NULL:web_str(c,a[2],&k);int proto=kind==LIST_NODES||kind==LIST_NAME?PROTO_NODELIST:kind==LIST_OPTIONS?PROTO_OPTIONS:kind==LIST_ELEMENTS?PROTO_ELEMENTS:kind==LIST_RADIO?PROTO_RADIO:PROTO_COLLECTION;JSValue r=list_make(c,s,kind,root,t,k,proto);JS_FreeCString(c,t);return r;}
FN(list_of){WEB_SCRIPT(c);JSValue v=list_make(c,s,LIST_STATIC,NULL,NULL,0,PROTO_NODELIST);if(JS_IsException(v))return v;list_t *l=JS_GetOpaque(v,list_class);for(int i=0;i<n;i++){web_node_t *k=web_node_of(a[i]);if(k&&!WEB_GROW(l->v,l->capacity,l->count+1))l->v[l->count++]=k;}return v;}
GET(list_length){list_t *l=JS_GetOpaque(self,list_class);if(!l)return illegal(c);list_update(l);return JS_NewInt32(c,(int32_t)l->count);}
FN(list_item){list_t *l=JS_GetOpaque(self,list_class);if(!l)return illegal(c);int32_t i=0;JS_ToInt32(c,&i,ARG(0));list_update(l);return i>=0&&(size_t)i<l->count?web_wrap(c,l->v[i]):JS_NULL;}
static web_node_t *list_named(list_t *l,const char *t,size_t z){
    if(!z)return NULL;
    list_update(l);for(int pass=0;pass<2;pass++)for(size_t i=0;i<l->count;i++){if(!is_element(l->v[i]))continue;size_t k;const char *v=css_attr(l->v[i],pass?"name":"id",&k);if(v&&k==z&&!memcmp(v,t,z))return l->v[i];}
    return NULL;
}
FN(list_named_item){list_t *l=JS_GetOpaque(self,list_class);if(!l)return illegal(c);size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;web_node_t *r=list_named(l,t,k);JS_FreeCString(c,t);return web_wrap(c,r);}
#define ATOM_INT 0x80000000u /* how QuickJS marks an atom that is a number */
static int list_own(JSContext *c,JSPropertyDescriptor *d,JSValueConst v,JSAtom atom){
    list_t *l=JS_GetOpaque(v,list_class);if(!l)return 0;
    web_node_t *n=NULL;int flags=JS_PROP_CONFIGURABLE;
    if(atom&ATOM_INT){uint32_t i=atom&~ATOM_INT;list_update(l);if(i>=l->count)return 0;n=l->v[i];flags|=JS_PROP_ENUMERABLE;}
    else{
        if(l->kind==LIST_STATIC||l->kind==LIST_NODES||l->kind==LIST_NAME||l->kind==LIST_RADIO)return 0;
        JSValue k=JS_AtomToValue(c,atom);if(!JS_IsString(k)){JS_FreeValue(c,k);return 0;}
        size_t z;const char *t=JS_ToCStringLen(c,&z,k);JS_FreeValue(c,k);if(!t)return -1;
        n=list_named(l,t,z);if(n){JSValue proto=JS_GetPrototype(c,v);if(JS_HasProperty(c,proto,atom)>0)n=NULL;JS_FreeValue(c,proto);}
        if(n&&l->kind==LIST_ELEMENTS&&d){ /* several with this name: a list of them */
            size_t same=0;for(size_t i=0;i<l->count;i++){size_t k2;const char *q=css_attr(l->v[i],"name",&k2);if(q&&k2==z&&!memcmp(q,t,z))same++;}
            if(same>1){web_script_t *s=JS_GetContextOpaque(c);d->flags=flags;d->getter=d->setter=JS_UNDEFINED;d->value=s?list_make(c,s,LIST_RADIO,web_node_of(l->root),t,z,PROTO_RADIO):JS_NULL;JS_FreeCString(c,t);return 1;}
        }
        JS_FreeCString(c,t);if(!n)return 0;
    }
    if(d){d->flags=flags;d->getter=d->setter=JS_UNDEFINED;d->value=web_wrap(c,n);}
    return 1;
}
static int list_names(JSContext *c,JSPropertyEnum **out,uint32_t *count,JSValueConst v){
    list_t *l=JS_GetOpaque(v,list_class);*out=NULL;*count=0;if(!l)return 0;
    list_update(l);if(!l->count)return 0;
    JSPropertyEnum *e=js_malloc(c,l->count*sizeof(*e));if(!e)return -1;
    for(size_t i=0;i<l->count;i++){e[i].is_enumerable=1;e[i].atom=JS_NewAtomUInt32(c,(uint32_t)i);}
    *out=e;*count=(uint32_t)l->count;return 0;
}
/* ---- window.name_of_a_frame_or_element: an object in the prototype chain of the window ----
 * The context is of the page that asks, and that may be another one than the window belongs to. */
static int named_own(JSContext *c,JSPropertyDescriptor *d,JSValueConst v,JSAtom atom){
    web_page_t *p=(atom&ATOM_INT)?NULL:web_page_by_serial((uint32_t)(uintptr_t)JS_GetOpaque(v,named_class));if(!p||!p->script||!p->document)return 0;
    JSValue k=JS_AtomToValue(c,atom);if(!JS_IsString(k)){JS_FreeValue(c,k);return 0;}
    size_t z;const char *t=JS_ToCStringLen(c,&z,k);JS_FreeValue(c,k);if(!t)return -1;
    JSValue r=JS_UNDEFINED;int found=0;
    for(web_page_t *f=z?p->frames:NULL;f&&!found;f=f->next_frame)if(f->frame_node&&web_attr_is(f->frame_node,"name",t)){JSValue id=JS_NewUint32(c,f->serial);r=web_call_hook(p->script,HOOK_window,1,&id);found=JS_IsObject(r);}
    web_node_t *n=found?NULL:web_by_id(p,t,z);if(n){r=web_wrap(c,n);found=1;}
    JS_FreeCString(c,t);if(!found){JS_FreeValue(c,r);return 0;}
    if(d){d->flags=JS_PROP_CONFIGURABLE|JS_PROP_WRITABLE;d->getter=d->setter=JS_UNDEFINED;d->value=r;}else JS_FreeValue(c,r);
    return 1;
}
int web_dom_init(JSRuntime *rt){
    static pthread_once_t once=PTHREAD_ONCE_INIT;static JSClassExoticMethods list_ways={.get_own_property=list_own,.get_own_property_names=list_names},named_ways={.get_own_property=named_own};
    extern void web_dom_ids(void);pthread_once(&once,web_dom_ids);
    JSClassDef node={"Node",NULL,NULL,NULL,NULL},list={"NodeList",list_free,list_mark,NULL,&list_ways},named={"WindowProperties",NULL,NULL,NULL,&named_ways};
    return JS_NewClass(rt,node_class,&node)||JS_NewClass(rt,list_class,&list)||JS_NewClass(rt,named_class,&named)?-1:0;
}
void web_dom_ids(void);
void web_dom_ids(void){JS_NewClassID(&node_class);JS_NewClassID(&list_class);JS_NewClassID(&named_class);}
/* ---- selectors ---- */
css_selector_t *web_selector(web_script_t *s,const char *t,size_t k){
    struct web_selector *o=&s->selectors[web_hash(t,k)&255];
    if(!o->text||strcmp(o->text,t)){free(o->text);o->text=strdup(t);o->list=o->text?css_parse_selector(&s->arena,t,k,NULL,0):NULL;}
    return o->list;
}
static css_state_t state_of(web_page_t *p,const web_node_t *scope){return (css_state_t){.hover=p->hover,.active=p->active,.focus=p->focus,.target=p->target,.scope=scope,.focus_visible=p->focus_visible,.budget=1000000,.control=web_field_state,.control_ctx=p};}
static int no_pseudo(const css_selector_t *l){for(const css_complex_t *x=l->first;x;x=x->next)if(x->pseudo)return 0;return 1;}
static JSValue bad_selector(JSContext *c,const char *t){JSValue r=web_dom_error(c,"SyntaxError","'%.200s' is not a valid selector",t);JS_FreeCString(c,t);return r;}
static JSValue query(JSContext *c,JSValueConst self,int n,JSValueConst *a,int all){
    ME;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    css_selector_t *l=web_selector(s,t,k);if(!l)return bad_selector(c,t);
    JSValue r=all?list_make(c,s,LIST_STATIC,NULL,NULL,0,PROTO_NODELIST):JS_NULL;list_t *o=all&&!JS_IsException(r)?JS_GetOpaque(r,list_class):NULL;
    /* "#id" alone is what most pages ask for */
    const css_complex_t *x=l->first;if(x&&!x->next&&!x->pseudo&&x->last&&x->last->type==CSS_S_ID&&!x->last->next&&!x->last->left&&me==(web_node_t *)p->document&&!all){web_node_t *i=web_by_id(p,x->last->name,x->last->length);JS_FreeCString(c,t);return web_wrap(c,i);}
    css_state_t st=state_of(p,me);
    if(no_pseudo(l))for(web_node_t *e=web_next(me,me);e;e=web_next(e,me)){
        if(e->type!=LXB_DOM_NODE_TYPE_ELEMENT||!css_match_list(l,e,&st))continue;
        if(!all){r=web_wrap(c,e);break;}
        if(o&&!WEB_GROW(o->v,o->capacity,o->count+1))o->v[o->count++]=e;
    }
    JS_FreeCString(c,t);return r;
}
FN(matches){ELEMENT;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;css_selector_t *l=web_selector(s,t,k);if(!l)return bad_selector(c,t);css_state_t st=state_of(p,me);int r=no_pseudo(l)&&css_match_list(l,me,&st);JS_FreeCString(c,t);return BOOL(r);}
FN(closest){ELEMENT;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;css_selector_t *l=web_selector(s,t,k);if(!l)return bad_selector(c,t);css_state_t st=state_of(p,me);web_node_t *e=me;while(is_element(e)&&!css_match_list(l,e,&st))e=e->parent;JS_FreeCString(c,t);return web_wrap(c,is_element(e)?e:NULL);}
FN(by_id){ME;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;web_node_t *r=NULL;if(me==(web_node_t *)p->document)r=web_by_id(p,t,k);else for(web_node_t *e=web_next(me,me);e&&!r&&k;e=web_next(e,me)){size_t z;const char *v=is_element(e)?css_attr(e,"id",&z):NULL;if(v&&z==k&&!memcmp(v,t,k))r=e;}JS_FreeCString(c,t);return web_wrap(c,r);}
/* ---- markup ---- */
static web_node_t *content_of(web_node_t *n){if(!web_is(n,LXB_TAG_TEMPLATE))return n;web_node_t *k=(web_node_t *)((lxb_html_template_element_t *)n)->content;return k?k:n;}
typedef struct { char *o; size_t used,capacity; } text_t;
static lxb_status_t text_add(const lxb_char_t *d,size_t k,void *x){text_t *t=x;if(WEB_GROW(t->o,t->capacity,t->used+k+1))return LXB_STATUS_ERROR_MEMORY_ALLOCATION;memcpy(t->o+t->used,d,k);t->used+=k;return LXB_STATUS_OK;}
static JSValue markup(JSContext *c,web_node_t *n,int whole){text_t t={0};if(whole)lxb_html_serialize_tree_cb(n,text_add,&t);else lxb_html_serialize_deep_cb(content_of(n),text_add,&t);JSValue r=JS_NewStringLen(c,t.o?t.o:"",t.used);free(t.o);return r;}
GET(get_inner){ME;return markup(c,me,0);}
GET(get_outer){ELEMENT;return markup(c,me,1);}
static web_node_t *parse(JSContext *c,web_page_t *p,web_node_t *context,JSValueConst v,int scripts){
    size_t k=0;const char *t=JS_IsNull(v)?NULL:web_str(c,v,&k);if(!t&&!JS_IsNull(v))return NULL;
    web_node_t *f=web_fragment(p,context,t?t:"",k),*box=NULL;JS_FreeCString(c,t);if(!f){JS_ThrowOutOfMemory(c);return NULL;}
    box=(web_node_t *)lxb_dom_document_create_document_fragment(&p->document->dom_document);if(!box){JS_ThrowOutOfMemory(c);return NULL;}
    while(f->first_child){web_node_t *q=f->first_child;lxb_dom_node_remove_wo_events(q);lxb_dom_node_insert_child_wo_events(box,q);}
    if(!scripts)for(web_node_t *q=box;q;q=web_next(q,box))if(web_is(q,LXB_TAG_SCRIPT)){web_extra_t *e=web_extra(q);if(e)e->started=1;}
    return box;
}
SET(set_inner){
    ME;web_node_t *to=content_of(me),*context=me;web_extra_t *e=web_extra_of(me);if(e&&e->host)context=e->host;
    web_node_t *box=parse(c,p,context,v,0);if(!box)return JS_EXCEPTION;
    while(to->first_child)web_remove(p,to->first_child);
    if(insert(c,to,box,NULL)<0)return JS_EXCEPTION;
    DONE(JS_UNDEFINED);
}
SET(set_outer){ELEMENT;web_node_t *up=me->parent;if(!up)return JS_UNDEFINED;web_node_t *box=parse(c,p,is_element(up)?up:NULL,v,0);if(!box)return JS_EXCEPTION;web_node_t *before=me->next;web_remove(p,me);if(insert(c,up,box,before)<0)return JS_EXCEPTION;DONE(JS_UNDEFINED);}
static int place_of(const char *w,web_node_t *me,web_node_t **parent,web_node_t **before){
    if(!strcasecmp(w,"beforebegin")){*parent=me->parent;*before=me;}else if(!strcasecmp(w,"afterbegin")){*parent=me;*before=me->first_child;}
    else if(!strcasecmp(w,"beforeend")){*parent=me;*before=NULL;}else if(!strcasecmp(w,"afterend")){*parent=me->parent;*before=me->next;}else return 0;
    return 1;
}
static JSValue insert_adjacent(JSContext *c,JSValueConst self,int n,JSValueConst *a,int what){ /* 0 HTML, 1 text, 2 an element */
    ELEMENT;web_node_t *up=NULL,*before=NULL,*k;const char *w=JS_ToCString(c,ARG(0));if(!w)return JS_EXCEPTION;
    int ok=place_of(w,me,&up,&before);JS_FreeCString(c,w);if(!ok)return web_dom_error(c,"SyntaxError","The position is not known");
    if(!up)return what==2?JS_NULL:web_dom_error(c,"NoModificationAllowedError","The element has no parent");
    if(what==0)k=parse(c,p,is_element(up)?up:NULL,ARG(1),0);
    else if(what==1){size_t z;const char *t=web_str(c,ARG(1),&z);if(!t)return JS_EXCEPTION;k=(web_node_t *)lxb_dom_document_create_text_node(me->owner_document,(const lxb_char_t *)t,z);JS_FreeCString(c,t);}
    else k=web_node_of(ARG(1));
    if(!k)return JS_HasException(c)?JS_EXCEPTION:JS_ThrowTypeError(c,"The argument is not an element");
    if(insert(c,up,k,before)<0)return JS_EXCEPTION;
    DONE(what==2?JS_DupValue(c,a[1]):JS_UNDEFINED);
}
FN(fragment_of){WEB_SCRIPT(c);web_node_t *k=web_node_of(ARG(0));web_node_t *box=parse(c,k?page_of(k):p,k&&is_element(k)?k:NULL,ARG(1),JS_ToBool(c,ARG(2))>0);return box?web_wrap(c,box):JS_EXCEPTION;} /* (context, text, with scripts) */
GET(get_content){ME;if(!web_is(me,LXB_TAG_TEMPLATE))return JS_UNDEFINED;return web_wrap(c,content_of(me));}
/* ---- making nodes ---- */
#define DOC ME;if(me->type!=LXB_DOM_NODE_TYPE_DOCUMENT)return illegal(c);lxb_dom_document_t *d=(lxb_dom_document_t *)me
FN(create_element){
    DOC;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    if(!good_name(t,k)||!((*t>='a'&&*t<='z')||(*t>='A'&&*t<='Z')||*t=='_'||*t==':'||(unsigned char)*t>127)){JSValue r=web_dom_error(c,"InvalidCharacterError","'%.60s' is not a valid element name",t);JS_FreeCString(c,t);return r;}
    char low[128];if(k<sizeof(low)){for(size_t i=0;i<k;i++)low[i]=(char)(t[i]>='A'&&t[i]<='Z'?t[i]+32:t[i]);low[k]=0;}
    web_node_t *e=(web_node_t *)lxb_dom_document_create_element(d,(const lxb_char_t *)(k<sizeof(low)?low:t),k,NULL);JS_FreeCString(c,t);return e?web_wrap(c,e):JS_ThrowOutOfMemory(c);
}
FN(create_element_ns){
    DOC;size_t k,z=0;const char *ns=JS_IsNull(ARG(0))||JS_IsUndefined(ARG(0))?NULL:web_str(c,a[0],&z),*t=web_str(c,ARG(1),&k);if(!t){JS_FreeCString(c,ns);return JS_EXCEPTION;}
    if(!good_name(t,k)){JS_FreeCString(c,ns);JS_FreeCString(c,t);return web_dom_error(c,"InvalidCharacterError","Not a valid element name");}
    const char *q=memchr(t,':',k),*local=q?q+1:t;size_t n2=q?k-(size_t)(q+1-t):k;
    lxb_dom_element_t *e=lxb_dom_element_create(d,(const lxb_char_t *)local,n2,ns&&z?(const lxb_char_t *)ns:NULL,z,q?(const lxb_char_t *)t:NULL,q?(size_t)(q-t):0,NULL,0,false);
    if(e&&!q&&e->node.ns!=LXB_NS_HTML)lxb_dom_element_qualified_name_set(e,NULL,0,(const lxb_char_t *)t,k); /* keeps the case of foreignObject and others */
    JS_FreeCString(c,ns);JS_FreeCString(c,t);return e?web_wrap(c,(web_node_t *)e):JS_ThrowOutOfMemory(c);
}
static JSValue create_text(JSContext *c,JSValueConst self,int n,JSValueConst *a,int kind){
    DOC;size_t k=0;const char *t=web_str(c,ARG(kind==3?1:0),&k);if(!t)return JS_EXCEPTION;web_node_t *r;
    if(kind==0)r=(web_node_t *)lxb_dom_document_create_text_node(d,(const lxb_char_t *)t,k);else if(kind==1)r=(web_node_t *)lxb_dom_document_create_comment(d,(const lxb_char_t *)t,k);
    else if(kind==2)r=(web_node_t *)lxb_dom_document_create_cdata_section(d,(const lxb_char_t *)t,k);
    else{size_t z;const char *w=web_str(c,ARG(0),&z);r=w?(web_node_t *)lxb_dom_document_create_processing_instruction(d,(const lxb_char_t *)w,z,(const lxb_char_t *)t,k):NULL;JS_FreeCString(c,w);}
    JS_FreeCString(c,t);return r?web_wrap(c,r):JS_ThrowOutOfMemory(c);
}
FN(create_fragment){DOC;return web_wrap(c,(web_node_t *)lxb_dom_document_create_document_fragment(d));}
FN(create_doctype){WEB_SCRIPT(c);size_t k[3];const char *t[3];for(int i=0;i<3;i++)t[i]=web_str(c,ARG(i),&k[i]);lxb_dom_exception_code_t code;lxb_dom_document_type_t *r=t[0]&&t[1]&&t[2]?lxb_dom_document_type_create(&p->document->dom_document,(const lxb_char_t *)t[0],k[0],(const lxb_char_t *)t[1],k[1],(const lxb_char_t *)t[2],k[2],&code):NULL;for(int i=0;i<3;i++)JS_FreeCString(c,t[i]);return r?web_wrap(c,(web_node_t *)r):web_dom_error(c,"InvalidCharacterError","Not a valid name");}
FN(doctype_info){WEB_SCRIPT(c);NODE_ARG(0,k);if(k->type!=LXB_DOM_NODE_TYPE_DOCUMENT_TYPE)return illegal(c);lxb_dom_document_type_t *t=(lxb_dom_document_type_t *)k;JSValue r=JS_NewArray(c);JS_SetPropertyUint32(c,r,0,text_value(c,&t->public_id));JS_SetPropertyUint32(c,r,1,text_value(c,&t->system_id));return r;}
/* A document of its own (DOMParser): it lives in the memory of the page. html NULL: empty. */
FN(new_document){
    WEB_SCRIPT(c);size_t k=0;const char *t=JS_IsString(ARG(0))?web_str(c,a[0],&k):NULL;lxb_html_document_t *d=lxb_html_document_interface_create(p->document);if(!d){JS_FreeCString(c,t);return JS_ThrowOutOfMemory(c);}
    lxb_dom_document_t *doc=&d->dom_document;doc->user=p;doc->node.owner_document=doc;doc->create_interface=p->create;doc->parser=NULL;
    if(t){
        int keep=p->collecting;p->collecting=0;lxb_html_document_parse(d,(const lxb_char_t *)t,k);p->collecting=(uint8_t)keep;if(doc->parser){lxb_html_parser_destroy(doc->parser);doc->parser=NULL;}
        for(web_node_t *q=&doc->node;q;q=web_next(q,&doc->node))if(web_is(q,LXB_TAG_SCRIPT)){web_extra_t *e=web_extra(q);if(e)e->started=1;}
    }
    JS_FreeCString(c,t);return web_wrap(c,(web_node_t *)d);
}
FN(attach_shadow){WEB_SCRIPT(c);NODE_ARG(0,me);web_extra_t *e=web_extra(me);if(!e)return JS_ThrowOutOfMemory(c);if(e->shadow)return web_dom_error(c,"NotSupportedError","The element has a shadow root already");web_node_t *r=web_shadow_attach(page_of(me),me);if(!r)return JS_ThrowOutOfMemory(c);page_of(me)->version++;return web_wrap(c,r);}
FN(top_layer){WEB_SCRIPT(c);NODE_ARG(0,me);int how=0;if(n<2){web_extra_t *e=web_extra_of(me);return JS_NewInt32(c,e?e->top:0);}JS_ToInt32(c,&how,a[1]);web_top_set(page_of(me),me,how);return JS_UNDEFINED;} /* (element, 1 popover, 2 modal, 0 out of it) */
FN(slot_of){WEB_SCRIPT(c);NODE_ARG(0,me);return web_wrap(c,(web_node_t *)(uintptr_t)web_slot_of(me));}
FN(shadow_of){WEB_SCRIPT(c);NODE_ARG(0,me);web_extra_t *e=web_extra_of(me);return web_wrap(c,e?e->shadow:NULL);}
FN(host_of){WEB_SCRIPT(c);NODE_ARG(0,me);web_extra_t *e=web_extra_of(me);return web_wrap(c,e?e->host:NULL);}
/* What an event passes: [object or null when it has none, target as seen there, ...] from the target up. */
FN(event_path){
    WEB_SCRIPT(c);NODE_ARG(0,me);int all=JS_ToBool(c,ARG(1))>0,every=JS_ToBool(c,ARG(2))>0;JSValue r=JS_NewArray(c);uint32_t i=0;web_node_t *target=me;
    for(web_node_t *k=me;k;){
        web_extra_t *e=web_extra_of(k);
        if(every||k==me||(e&&e->wrapper)){JS_SetPropertyUint32(c,r,i++,web_wrap(c,k));JS_SetPropertyUint32(c,r,i++,web_wrap(c,target));}
        web_node_t *up=k->parent;
        if(up){web_extra_t *h=web_extra_of(up);if(is_element(up)&&h&&h->shadow){ /* through the slot it stands in */
            for(web_node_t *q=(web_node_t *)(uintptr_t)web_slot_of(k);q;q=q->parent){web_extra_t *x=web_extra_of(q);if(every||(x&&x->wrapper)){JS_SetPropertyUint32(c,r,i++,web_wrap(c,q));JS_SetPropertyUint32(c,r,i++,web_wrap(c,target));}}
        }}
        else if(e&&e->host){if(!all&&holds(k,me))break;up=e->host;target=up;}
        k=up;
    }
    return r;
}
FN(set_proto){WEB_SCRIPT(c);JSValue k=ARG(0);int id=-1;if(JS_IsString(k)){size_t z;const char *t=web_str(c,k,&z);if(t&&p->document)id=(int)lxb_tag_id_by_name(p->document->dom_document.tags,(const lxb_char_t *)t,z);else if(t){const lxb_tag_data_t *q=lxb_tag_data_by_name(NULL,(const lxb_char_t *)t,z);id=q?(int)q->tag_id:-1;}JS_FreeCString(c,t);}else{JS_ToInt32(c,&id,k);id+=PROTO_ELEMENT;}if(id<0||id>=PROTO_COUNT)return JS_UNDEFINED;JS_FreeValue(c,s->proto[id]);s->proto[id]=JS_DupValue(c,ARG(1));return JS_UNDEFINED;}
FN(svg_names){WEB_SCRIPT(c);JS_FreeValue(c,s->svg);s->svg=JS_DupValue(c,ARG(0));return JS_UNDEFINED;} /* lower-case name of an SVG tag -> its prototype */
FN(named_object){WEB_SCRIPT(c);JSValue r=JS_NewObjectProtoClass(c,ARG(0),named_class);if(!JS_IsException(r))JS_SetOpaque(r,(void *)(uintptr_t)p->serial);return r;}
FN(listen){WEB_SCRIPT(c);int d=0;const char *t=JS_ToCString(c,ARG(0));JS_ToInt32(c,&d,ARG(1));if(t)web_listen(s,t,d);JS_FreeCString(c,t);return JS_UNDEFINED;}
FN(watch){WEB_SCRIPT(c);int bit=0;JS_ToInt32(c,&bit,ARG(0));if(JS_ToBool(c,ARG(1))>0)s->watches|=(uint8_t)bit;else s->watches&=(uint8_t)~bit;return JS_UNDEFINED;}
FN(custom){WEB_SCRIPT(c);NODE_ARG(0,k);web_extra_t *e=web_extra(k);if(e){static char yes;if(n>1)e->custom=JS_ToBool(c,a[1])>0?&yes:NULL;return BOOL(e->custom);}return JS_UNDEFINED;} /* is the element one of a defined custom element */
/* ---- places ---- */
static JSValue numbers(JSContext *c,int count,const double *v){JSValue r=JS_NewArray(c);for(int i=0;i<count;i++)JS_SetPropertyUint32(c,r,(uint32_t)i,JS_NewFloat64(c,v[i]));return r;}
FN(rect){WEB_SCRIPT(c);NODE_ARG(0,k);p=page_of(k);web_page_update(p);web_rect_t r={0};web_page_rect(p,k,&r);double v[4]={r.x,r.y,r.w,r.h};return numbers(c,4,v);}
FN(svg_box){WEB_SCRIPT(c);NODE_ARG(0,k);p=page_of(k);web_page_update(p);web_matrix_t m;float b[4];if(!web_page_svg(p,k,&m,b))return JS_NULL;double v[10]={b[0],b[1],b[2]-b[0],b[3]-b[1],m.a,m.b,m.c,m.d,m.e,m.f};return numbers(c,10,v);} /* -> x, y, width and height in itself, then the matrix to the window */
FN(size_of_box){ /* -> width and height of the content, of the border box, padding left and top: for ResizeObserver */
    WEB_SCRIPT(c);NODE_ARG(0,k);p=page_of(k);web_page_update(p);const web_box_t *b=p->tree?web_tree_box(p->tree,k):NULL;double v[6]={0};
    if(k->ns==LXB_NS_SVG&&k->local_name!=LXB_TAG_SVG){web_rect_t r={0};web_page_rect(p,k,&r);v[0]=v[2]=r.w;v[1]=v[3]=r.h;}
    else if(b&&b->inner!=BOX_INLINE){v[2]=b->w;v[3]=b->h;v[0]=fmaxf(0,b->w-b->border[1]-b->border[3]-b->padding[1]-b->padding[3]);v[1]=fmaxf(0,b->h-b->border[0]-b->border[2]-b->padding[0]-b->padding[2]);v[4]=b->padding[3];v[5]=b->padding[0];}
    return numbers(c,6,v);
}
static int cut(web_rect_t *r,const web_rect_t *by){ /* 0: they don't even touch */
    float x=fmaxf(r->x,by->x),y=fmaxf(r->y,by->y),x1=fminf(r->x+r->w,by->x+by->w),y1=fminf(r->y+r->h,by->y+by->h);if(x1<x||y1<y){*r=(web_rect_t){0};return 0;}
    *r=(web_rect_t){x,y,x1-x,y1-y};return 1;
}
FN(seen){ /* (element, root or null, top, in %, right, in %, bottom, in %, left, in %) -> place of the element, what is seen of it, the root, does it touch: for IntersectionObserver */
    WEB_SCRIPT(c);NODE_ARG(0,k);p=page_of(k);web_page_update(p);web_node_t *root=web_node_of(ARG(1));web_rect_t r={0},view={0,0,p->width,p->height},part;double v[13]={0};
    int there=web_page_rect(p,k,&r);if(root&&!web_page_rect(p,root,&view))there=0;
    float m[4];for(int i=0;i<4;i++){m[i]=(float)web_num(c,ARG(2+i*2),0);if(JS_ToBool(c,ARG(3+i*2))>0)m[i]*=(i&1?view.w:view.h)/100;}
    web_rect_t wide={view.x-m[3],view.y-m[0],view.w+m[1]+m[3],view.h+m[0]+m[2]};part=r;
    if(there){
        if(root){web_node_t *q=k->parent;while(q&&q!=root)q=q->parent;if(!q)there=0;}
        for(web_node_t *q=k->parent;q&&q!=root&&there;q=q->parent){const web_box_t *b=web_tree_box(p->tree,q);web_rect_t o;if(!b||b->is_root||q==web_page_body(p)||(!b->style->overflow_x&&!b->style->overflow_y))continue;if(web_page_rect(p,q,&o)&&!cut(&part,&o))there=0;}
        if(there&&!cut(&part,&wide))there=0;
        for(web_page_t *q=p;q->up&&q->frame_node&&there&&!root;q=q->up){web_rect_t f;if(!web_page_rect(q->up,q->frame_node,&f)){there=0;break;}web_rect_t o=part,w={0,0,q->up->width,q->up->height};o.x+=f.x;o.y+=f.y;if(!cut(&o,&w))there=0;}
    }
    if(!there)part=(web_rect_t){0};
    web_rect_t *all[3]={&r,&part,&wide};for(int i=0;i<3;i++){v[i*4]=all[i]->x;v[i*4+1]=all[i]->y;v[i*4+2]=all[i]->w;v[i*4+3]=all[i]->h;}
    v[12]=there;return numbers(c,13,v);
}
FN(rects){
    WEB_SCRIPT(c);NODE_ARG(0,k);p=page_of(k);web_page_update(p);JSValue r=JS_NewArray(c);if(!p->tree)return r;
    web_rect_t list[256],out;int count=web_tree_rects(p->tree,k,list,256);if(count>256)count=256;
    web_rect_t all;if(!count||!web_tree_rect(p->tree,k,&all)||!web_page_rect(p,k,&out))return r;
    uint32_t u=0;float sx=all.w>0?out.w/all.w:1,sy=all.h>0?out.h/all.h:1;
    for(int i=0;i<count;i++){JS_SetPropertyUint32(c,r,u++,NUM(out.x+(list[i].x-all.x)*sx));JS_SetPropertyUint32(c,r,u++,NUM(out.y+(list[i].y-all.y)*sy));JS_SetPropertyUint32(c,r,u++,NUM(list[i].w*sx));JS_SetPropertyUint32(c,r,u++,NUM(list[i].h*sy));}
    return r;
}
/* The pieces of a part of a text node: bytes are counted in UTF-16 by scripts. */
static uint32_t byte_at(const char *t,size_t n,int32_t units){size_t i=0;while(i<n&&units>0){unsigned char x=(unsigned char)t[i];size_t k=x<0x80?1:x<0xe0?2:x<0xf0?3:4;units-=k==4?2:1;i+=k;}return (uint32_t)(i>n?n:i);}
static int32_t units_at(const char *t,size_t n,uint32_t bytes){int32_t u=0;for(size_t i=0;i<n&&i<bytes;){unsigned char x=(unsigned char)t[i];size_t k=x<0x80?1:x<0xe0?2:x<0xf0?3:4;u+=k==4?2:1;i+=k;}return u;}
FN(text_rects){
    WEB_SCRIPT(c);NODE_ARG(0,k);p=page_of(k);web_page_update(p);JSValue r=JS_NewArray(c);if(!p->tree||k->type!=LXB_DOM_NODE_TYPE_TEXT)return r;
    int32_t from=0,to=0;JS_ToInt32(c,&from,ARG(1));JS_ToInt32(c,&to,ARG(2));
    uint32_t u=0;web_range_rects_t o={0};const lexbor_str_t *t=&((lxb_dom_character_data_t *)k)->data;web_page_text_rects(p,k,byte_at((const char *)t->data,t->length,from),byte_at((const char *)t->data,t->length,to),&o);
    for(size_t i=0;i<o.count;i++){JS_SetPropertyUint32(c,r,u++,NUM(o.v[i].x));JS_SetPropertyUint32(c,r,u++,NUM(o.v[i].y));JS_SetPropertyUint32(c,r,u++,NUM(o.v[i].w));JS_SetPropertyUint32(c,r,u++,NUM(o.v[i].h));}
    free(o.v);return r;
}
static web_node_t *offset_parent(web_page_t *p,web_node_t *n,const web_box_t *b){
    if(!b||n==web_page_root(p)||n==web_page_body(p)||b->style->position==CSS_FIXED)return NULL;
    for(web_node_t *k=n->parent;k;k=k->parent){if(k==web_page_body(p))return k;const web_box_t *q=web_tree_box(p->tree,k);if(q&&(q->style->position!=CSS_STATIC||(b->style->position==CSS_STATIC&&(web_is(k,LXB_TAG_TD)||web_is(k,LXB_TAG_TH)||web_is(k,LXB_TAG_TABLE)))))return k;}
    return NULL;
}
FN(offset_parent_of){WEB_SCRIPT(c);NODE_ARG(0,k);p=page_of(k);web_page_update(p);return p->tree?web_wrap(c,offset_parent(p,k,web_tree_box(p->tree,k))):JS_NULL;}
enum { BOX_OFFSET_TOP, BOX_OFFSET_LEFT, BOX_OFFSET_WIDTH, BOX_OFFSET_HEIGHT, BOX_CLIENT_TOP, BOX_CLIENT_LEFT, BOX_CLIENT_WIDTH, BOX_CLIENT_HEIGHT, BOX_SCROLL_TOP, BOX_SCROLL_LEFT, BOX_SCROLL_WIDTH, BOX_SCROLL_HEIGHT };
static JSValue get_box(JSContext *c,JSValueConst self,int what){
    ELEMENT;web_page_update(p);if(!p->tree)return JS_NewInt32(c,0);
    const web_box_t *b=web_tree_box(p->tree,me);int root=me==web_page_root(p)||(web_page_quirks(p)&&me==web_page_body(p));
    if(root)switch(what){case BOX_CLIENT_WIDTH:return NUM(roundf(p->width));case BOX_CLIENT_HEIGHT:return NUM(roundf(p->height));case BOX_SCROLL_TOP:return NUM(p->scroll_y);case BOX_SCROLL_LEFT:return NUM(p->scroll_x);case BOX_SCROLL_WIDTH:return NUM(roundf(p->extent_w));case BOX_SCROLL_HEIGHT:return NUM(roundf(p->extent_h));default:break;}
    if(what==BOX_SCROLL_TOP||what==BOX_SCROLL_LEFT){web_extra_t *e=web_extra_of(me);return NUM(!e?0:what==BOX_SCROLL_TOP?e->scroll_y:e->scroll_x);}
    if(!b)return JS_NewInt32(c,0);
    int flat=b->inner==BOX_INLINE;
    web_rect_t r;
    switch(what){
    case BOX_OFFSET_WIDTH:case BOX_OFFSET_HEIGHT:if(!web_tree_rect(p->tree,me,&r))return JS_NewInt32(c,0);return NUM(roundf(what==BOX_OFFSET_WIDTH?r.w:r.h));
    case BOX_OFFSET_TOP:case BOX_OFFSET_LEFT:{
        if(!web_tree_rect(p->tree,me,&r))return JS_NewInt32(c,0);
        web_node_t *up=offset_parent(p,me,b);const web_box_t *q=up?web_tree_box(p->tree,up):NULL;float x=0,y=0;
        if(q&&(up!=web_page_body(p)||q->style->position!=CSS_STATIC)){web_box_origin(q,&x,&y);x+=q->border[3];y+=q->border[0];}
        return NUM(roundf(what==BOX_OFFSET_TOP?r.y-y:r.x-x));}
    case BOX_CLIENT_TOP:return NUM(flat?0:roundf(b->border[0]));
    case BOX_CLIENT_LEFT:return NUM(flat?0:roundf(b->border[3]));
    case BOX_CLIENT_WIDTH:return NUM(flat?0:roundf(b->w-b->border[1]-b->border[3]));
    case BOX_CLIENT_HEIGHT:return NUM(flat?0:roundf(b->h-b->border[0]-b->border[2]));
    case BOX_SCROLL_WIDTH:return NUM(flat?0:ceilf(max_f(b->scroll_w,b->w-b->border[1]-b->border[3])-0.01f));
    case BOX_SCROLL_HEIGHT:return NUM(flat?0:ceilf(max_f(b->scroll_h,b->h-b->border[0]-b->border[2])-0.01f));
    default:return JS_NewInt32(c,0);
    }
}
static void scroll_node(web_page_t *p,web_node_t *me,float x,float y){ /* NAN: stays */
    web_page_update(p);int root=me==web_page_root(p)||me==(web_node_t *)p->document||(web_page_quirks(p)&&me==web_page_body(p));
    if(root){x=isnan(x)?p->scroll_x:x;y=isnan(y)?p->scroll_y:y;web_snap(p,web_page_root(p),&x,&y,0);web_page_scroll(p,x,y);return;}
    web_extra_t *e=web_extra(me);const web_box_t *b=p->tree?web_tree_box(p->tree,me):NULL;if(e&&b&&(b->style->overflow_x||b->style->overflow_y)&&!web_box_of_window(b)){x=isnan(x)?e->scroll_x:x;y=isnan(y)?e->scroll_y:y;web_snap(p,me,&x,&y,0);web_page_scroll_box(p,b,x,y);}
}
static JSValue set_scroll(JSContext *c,JSValueConst self,JSValueConst v,int what){ELEMENT;double d=web_num(c,v,0);scroll_node(p,me,what==BOX_SCROLL_LEFT?(float)d:NAN,what==BOX_SCROLL_TOP?(float)d:NAN);return JS_UNDEFINED;}
FN(scroll_to){WEB_SCRIPT(c);NODE_ARG(0,k);scroll_node(page_of(k),k,(float)web_num(c,ARG(1),NAN),(float)web_num(c,ARG(2),NAN));return JS_UNDEFINED;} /* (node, x, y) */
FN(reveal){WEB_SCRIPT(c);NODE_ARG(0,k);int how=0;JS_ToInt32(c,&how,ARG(1));web_page_reveal(page_of(k),k,how);return JS_UNDEFINED;}
FN(at_point){ /* elementsFromPoint: (root, x, y) */
    WEB_SCRIPT(c);NODE_ARG(0,me);p=page_of(me);float x=(float)web_num(c,ARG(1),0),y=(float)web_num(c,ARG(2),0);web_page_update(p);if(!p->scene||x<0||y<0||x>=p->width||y>=p->height)return JS_NULL;
    web_look_t look=web_page_look(p);web_hit_t h;web_node_t *k=web_scene_hit(p->scene,&look,x,y,&h)&&h.box?(web_node_t *)(uintptr_t)h.box->node:web_page_root(p);while(k&&!is_element(k))k=k->parent;return web_wrap(c,k);
}
FN(focus_node){WEB_SCRIPT(c);NODE_ARG(0,k);web_page_t *q=page_of(k);web_page_update(q);if(web_focusable(q,k,0))web_page_focus(q,k,0);DONE(JS_UNDEFINED);}
FN(blur_node){WEB_SCRIPT(c);NODE_ARG(0,k);web_page_t *q=page_of(k);if(q->focus==k)web_page_focus(q,NULL,0);DONE(JS_UNDEFINED);}
FN(click_node){ME;if(!is_element(me)||web_field_disabled(me))return JS_UNDEFINED;web_click(p,me,0);DONE(JS_UNDEFINED);}
FN(date_read){const char *v=JS_ToCString(c,ARG(1));if(!v)return JS_EXCEPTION;JSValue r=JS_NewFloat64(c,web_date_read((int)web_num(c,ARG(0),0),v));JS_FreeCString(c,v);return r;}
FN(date_write){char *o=web_date_write((int)web_num(c,ARG(0),0),web_num(c,ARG(1),NAN));JSValue r=JS_NewString(c,o?o:"");free(o);return r;}
FN(pick){WEB_SCRIPT(c);NODE_ARG(0,k);if(web_date_kind(k))web_date_pick(page_of(k),k);else web_control_activate(page_of(k),k);DONE(JS_UNDEFINED);}
FN(find_text){WEB_SCRIPT(c);size_t z;const char *t=web_str(c,ARG(0),&z);if(!t)return JS_EXCEPTION;int k=web_page_find(s->page,t,(int)web_num(c,ARG(1),0));JS_FreeCString(c,t);DONE(JS_NewBool(c,k));}
FN(field_command){WEB_SCRIPT(c);NODE_ARG(0,k);if(!web_field(k)||!web_field_editable(k))return JS_FALSE;size_t z;const char *t=web_str(c,ARG(2),&z);if(!t)return JS_EXCEPTION;web_field_command(page_of(k),k,(int)web_num(c,ARG(1),0),t);JS_FreeCString(c,t);DONE(JS_TRUE);}
FN(active_node){WEB_SCRIPT(c);NODE_ARG(0,k);web_page_t *q=page_of(k);return web_wrap(c,q->focus?q->focus:web_page_body(q));}
static int shown(const web_page_t *p,const web_node_t *n){if(web_tree_box(p->tree,n))return 1;for(const web_node_t *k=n->first_child;k;k=k->next)if(shown(p,k))return 1;return 0;}
FN(visible_text){WEB_SCRIPT(c);NODE_ARG(0,k);web_page_t *q=page_of(k);web_page_update(q);char *t;if(!shown(q,k)){size_t z;lxb_char_t *all=lxb_dom_node_text_content(k,&z);JSValue r=JS_NewStringLen(c,all?(const char *)all:"",all?z:0);if(all)lxb_dom_document_destroy_text(k->owner_document,all);return r;} /* not on the screen: all of its text */
    t=web_visible_text(q,k);if(!t)return JS_ThrowOutOfMemory(c);return web_take_str(c,t);}
/* The selection: [node, offset, node, offset] as in the DOM. */
static int32_t point_out(const web_point_t *q){if(!q->node||!is_text(q->node))return (int32_t)q->at;const lexbor_str_t *t=&((const lxb_dom_character_data_t *)q->node)->data;return units_at((const char *)t->data,t->length,q->at);}
FN(get_selection){WEB_SCRIPT(c);if(!p->anchor.node||!p->caret.node)return JS_NULL;JSValue r=JS_NewArray(c);JS_SetPropertyUint32(c,r,0,web_wrap(c,(web_node_t *)(uintptr_t)p->anchor.node));JS_SetPropertyUint32(c,r,1,JS_NewInt32(c,point_out(&p->anchor)));JS_SetPropertyUint32(c,r,2,web_wrap(c,(web_node_t *)(uintptr_t)p->caret.node));JS_SetPropertyUint32(c,r,3,JS_NewInt32(c,point_out(&p->caret)));return r;}
FN(set_selection){
    WEB_SCRIPT(c);web_point_t v[2]={{0}};
    for(int i=0;i<2;i++){web_node_t *k=web_node_of(ARG(i*2));int32_t at=0;JS_ToInt32(c,&at,ARG(i*2+1));if(!k)continue;v[i].node=k;v[i].at=(uint32_t)at;if(is_text(k)){const lexbor_str_t *t=&((lxb_dom_character_data_t *)k)->data;v[i].at=byte_at((const char *)t->data,t->length,at);}}
    p->anchor=v[0];p->caret=v[1];web_page_dirty(p,WEB_DIRTY_PAINT);web_event(p,(web_node_t *)p->document,"selectionchange",0);return JS_UNDEFINED;
}
FN(selected_text){WEB_SCRIPT(c);char *t=web_selected_text(p);return t?web_take_str(c,t):JS_NewString(c,"");}

/* ---- what N gets ---- */
static const JSCFunctionListEntry node_list[]={
    JS_CGETSET_DEF("nodeType",get_type,NULL),JS_CGETSET_DEF("nodeName",get_name,NULL),JS_CGETSET_DEF("nodeValue",get_data,set_data),JS_CGETSET_DEF("textContent",get_text,set_text),
    JS_CGETSET_DEF("parentNode",get_parent,NULL),JS_CGETSET_DEF("parentElement",get_parent_element,NULL),JS_CGETSET_DEF("firstChild",get_first,NULL),JS_CGETSET_DEF("lastChild",get_last,NULL),JS_CGETSET_DEF("nextSibling",get_next,NULL),JS_CGETSET_DEF("previousSibling",get_prev,NULL),
    JS_CGETSET_DEF("ownerDocument",get_document,NULL),JS_CGETSET_DEF("isConnected",get_connected,NULL),
    JS_CFUNC_DEF("appendChild",1,append_child),JS_CFUNC_DEF("insertBefore",2,insert_before),JS_CFUNC_DEF("removeChild",1,remove_child),JS_CFUNC_DEF("replaceChild",2,replace_child),JS_CFUNC_DEF("contains",1,contains),JS_CFUNC_DEF("hasChildNodes",0,has_children),
    JS_CFUNC_DEF("getRootNode",0,get_root),JS_CFUNC_DEF("compareDocumentPosition",1,compare_position),JS_CFUNC_DEF("cloneNode",0,clone_node),JS_CFUNC_DEF("normalize",0,normalize)};
static const JSCFunctionListEntry text_list[]={JS_CGETSET_DEF("data",get_data,set_data)};
static const JSCFunctionListEntry child_list[]={JS_CFUNC_DEF("remove",0,remove_self),JS_CFUNC_MAGIC_DEF("before",0,put_all,2),JS_CFUNC_MAGIC_DEF("after",0,put_all,3),JS_CFUNC_MAGIC_DEF("replaceWith",0,put_all,4)};
static const JSCFunctionListEntry sibling_list[]={JS_CGETSET_DEF("nextElementSibling",get_next_element,NULL),JS_CGETSET_DEF("previousElementSibling",get_prev_element,NULL)};
static const JSCFunctionListEntry parent_list[]={JS_CFUNC_MAGIC_DEF("append",0,put_all,0),JS_CFUNC_MAGIC_DEF("prepend",0,put_all,1),JS_CFUNC_MAGIC_DEF("replaceChildren",0,put_all,5),JS_CGETSET_DEF("firstElementChild",get_first_element,NULL),JS_CGETSET_DEF("lastElementChild",get_last_element,NULL),JS_CGETSET_DEF("childElementCount",get_element_count,NULL),JS_CFUNC_MAGIC_DEF("querySelector",1,query,0),JS_CFUNC_MAGIC_DEF("querySelectorAll",1,query,1)};
static const JSCFunctionListEntry element_list[]={
    JS_CGETSET_DEF("tagName",get_tag,NULL),JS_CGETSET_DEF("localName",get_local,NULL),JS_CGETSET_DEF("prefix",get_prefix,NULL),JS_CGETSET_DEF("namespaceURI",get_ns,NULL),
    {"id",JS_PROP_CONFIGURABLE,JS_DEF_CGETSET_MAGIC,0,.u={.getset={.get={.getter=get_id},.set={.setter_magic=set_simple}}}},
    JS_CFUNC_DEF("getAttribute",1,get_attribute),JS_CFUNC_DEF("setAttribute",2,set_attribute),JS_CFUNC_DEF("hasAttribute",1,has_attribute),JS_CFUNC_DEF("removeAttribute",1,remove_attribute),JS_CFUNC_DEF("toggleAttribute",1,toggle_attribute),JS_CFUNC_DEF("getAttributeNames",0,attribute_names),
    JS_CFUNC_DEF("matches",1,matches),JS_CFUNC_DEF("webkitMatchesSelector",1,matches),JS_CFUNC_DEF("closest",1,closest),JS_CGETSET_DEF("outerHTML",get_outer,set_outer),
    JS_CFUNC_MAGIC_DEF("insertAdjacentHTML",2,insert_adjacent,0),JS_CFUNC_MAGIC_DEF("insertAdjacentText",2,insert_adjacent,1),JS_CFUNC_MAGIC_DEF("insertAdjacentElement",2,insert_adjacent,2),
    JS_CGETSET_MAGIC_DEF("clientTop",get_box,NULL,BOX_CLIENT_TOP),JS_CGETSET_MAGIC_DEF("clientLeft",get_box,NULL,BOX_CLIENT_LEFT),JS_CGETSET_MAGIC_DEF("clientWidth",get_box,NULL,BOX_CLIENT_WIDTH),JS_CGETSET_MAGIC_DEF("clientHeight",get_box,NULL,BOX_CLIENT_HEIGHT),
    JS_CGETSET_MAGIC_DEF("scrollTop",get_box,set_scroll,BOX_SCROLL_TOP),JS_CGETSET_MAGIC_DEF("scrollLeft",get_box,set_scroll,BOX_SCROLL_LEFT),JS_CGETSET_MAGIC_DEF("scrollWidth",get_box,NULL,BOX_SCROLL_WIDTH),JS_CGETSET_MAGIC_DEF("scrollHeight",get_box,NULL,BOX_SCROLL_HEIGHT)};
static const JSCFunctionListEntry inner_list[]={JS_CGETSET_DEF("innerHTML",get_inner,set_inner)};
static const JSCFunctionListEntry html_list[]={JS_CGETSET_MAGIC_DEF("offsetTop",get_box,NULL,BOX_OFFSET_TOP),JS_CGETSET_MAGIC_DEF("offsetLeft",get_box,NULL,BOX_OFFSET_LEFT),JS_CGETSET_MAGIC_DEF("offsetWidth",get_box,NULL,BOX_OFFSET_WIDTH),JS_CGETSET_MAGIC_DEF("offsetHeight",get_box,NULL,BOX_OFFSET_HEIGHT),JS_CFUNC_DEF("click",0,click_node)};
static const JSCFunctionListEntry document_list[]={JS_CFUNC_DEF("createElement",1,create_element),JS_CFUNC_DEF("createElementNS",2,create_element_ns),JS_CFUNC_MAGIC_DEF("createTextNode",1,create_text,0),JS_CFUNC_MAGIC_DEF("createComment",1,create_text,1),JS_CFUNC_MAGIC_DEF("createCDATASection",1,create_text,2),JS_CFUNC_MAGIC_DEF("createProcessingInstruction",2,create_text,3),JS_CFUNC_DEF("createDocumentFragment",0,create_fragment),JS_CFUNC_DEF("importNode",1,import_node),JS_CFUNC_DEF("adoptNode",1,adopt_node)};
static const JSCFunctionListEntry id_list[]={JS_CFUNC_DEF("getElementById",1,by_id)};
static const JSCFunctionListEntry list_list[]={JS_CGETSET_DEF("length",list_length,NULL),JS_CFUNC_DEF("item",1,list_item)};
static const JSCFunctionListEntry named_list[]={JS_CFUNC_DEF("namedItem",1,list_named_item)};
static const JSCFunctionListEntry class_list[]={{"className",JS_PROP_CONFIGURABLE,JS_DEF_CGETSET_MAGIC,1,.u={.getset={.get={.getter=get_class},.set={.setter_magic=set_simple}}}}};
static const JSCFunctionListEntry own[]={
    JS_CFUNC_DEF("token",4,token),JS_CFUNC_DEF("list",3,list_new),JS_CFUNC_DEF("listOf",0,list_of),JS_CFUNC_DEF("fragment",3,fragment_of),JS_CFUNC_DEF("doctype",3,create_doctype),JS_CFUNC_DEF("doctypeInfo",1,doctype_info),JS_CFUNC_DEF("newDocument",1,new_document),
    JS_CFUNC_DEF("attachShadow",1,attach_shadow),JS_CFUNC_DEF("top",2,top_layer),JS_CFUNC_DEF("slotOf",1,slot_of),JS_CFUNC_DEF("shadow",1,shadow_of),JS_CFUNC_DEF("host",1,host_of),JS_CFUNC_DEF("path",3,event_path),JS_CFUNC_DEF("proto",2,set_proto),JS_CFUNC_DEF("named",1,named_object),JS_CFUNC_DEF("svgNames",1,svg_names),JS_CFUNC_DEF("size",1,size_of_box),JS_CFUNC_DEF("seen",10,seen),JS_CFUNC_DEF("listen",2,listen),JS_CFUNC_DEF("watch",2,watch),JS_CFUNC_DEF("custom",2,custom),
    JS_CFUNC_DEF("rect",1,rect),JS_CFUNC_DEF("svgBox",1,svg_box),JS_CFUNC_DEF("rects",1,rects),JS_CFUNC_DEF("textRects",3,text_rects),JS_CFUNC_DEF("offsetParent",1,offset_parent_of),JS_CFUNC_DEF("scrollTo",3,scroll_to),JS_CFUNC_DEF("reveal",2,reveal),JS_CFUNC_DEF("atPoint",3,at_point),
    JS_CFUNC_DEF("focus",1,focus_node),JS_CFUNC_DEF("blur",1,blur_node),JS_CFUNC_DEF("active",1,active_node),JS_CFUNC_DEF("fieldCommand",3,field_command),JS_CFUNC_DEF("find",2,find_text),JS_CFUNC_DEF("dateRead",2,date_read),JS_CFUNC_DEF("dateWrite",2,date_write),JS_CFUNC_DEF("pick",1,pick),JS_CFUNC_DEF("visibleText",1,visible_text),JS_CFUNC_DEF("selection",0,get_selection),JS_CFUNC_DEF("select",4,set_selection),JS_CFUNC_DEF("selectedText",0,selected_text)};
static const JSCFunctionListEntry content_list[]={JS_CGETSET_DEF("content",get_content,NULL)};
void web_add_dom(JSContext *c,JSValue to){
    WEB_LIST(c,to,own);
#define PART(name,list) do{JSValue o=JS_NewObject(c);WEB_LIST(c,o,list);JS_SetPropertyStr(c,to,name,o);}while(0)
    PART("Node",node_list);PART("Text",text_list);PART("Child",child_list);PART("Sibling",sibling_list);PART("Parent",parent_list);PART("Element",element_list);PART("Inner",inner_list);PART("HTML",html_list);PART("Document",document_list);PART("Id",id_list);PART("List",list_list);PART("Named",named_list);PART("Class",class_list);PART("Template",content_list);
}
