/* Shadow trees (who stands where, the rules for what is inside) and the top
 * layer with popovers and modal dialogs. Interface: page.h. */
#include "page.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <lexbor/html/interfaces/template_element.h>

const web_node_t *web_shadow_of(const web_node_t *n){const web_extra_t *e=web_extra_of(n);return e?e->shadow:NULL;}
const web_node_t *web_host_of(const web_node_t *n){const web_extra_t *e=web_extra_of(n);return e?e->host:NULL;}
const web_node_t *web_slot_of(const web_node_t *n){
    const web_node_t *in=web_shadow_of(n->parent);if(!in)return NULL;
    size_t k=0,m;const char *name=n->type==LXB_DOM_NODE_TYPE_ELEMENT?css_attr(n,"slot",&k):NULL;if(!name)k=0;
    for(const web_node_t *q=web_next(in,in);q;q=web_next(q,in))if(q->type==LXB_DOM_NODE_TYPE_ELEMENT&&q->local_name==LXB_TAG_SLOT){
        m=0;const char *v=css_attr(q,"name",&m);if(!v)m=0;if(m==k&&(!k||!memcmp(v,name,k)))return q;
    }
    return NULL;
}
const web_node_t *web_above(const web_node_t *n){
    const web_node_t *slot=web_slot_of(n),*h;if(slot)return slot;
    if(!n->parent)return web_host_of(n);
    return (h=web_host_of(n->parent))?h:n->parent;
}
web_node_t *web_shadow_attach(web_page_t *p,web_node_t *n){
    web_extra_t *e=web_extra(n);if(!e||WEB_GROW(p->roots,p->root_capacity,p->root_count+1))return NULL;
    web_node_t *r=(web_node_t *)lxb_dom_document_create_document_fragment(n->owner_document);web_extra_t *x=r?web_extra(r):NULL;if(!x)return NULL;
    x->host=n;e->shadow=r;p->roots[p->root_count++]=r;web_page_dirty(p,WEB_DIRTY_SCOPES|WEB_DIRTY_TREE);return r;
}
/* <template shadowrootmode>: becomes the shadow root of its parent when the parser is through with it. */
void web_shadow_templates(web_page_t *p){
    if(!p->template_count)return;
    lxb_html_tree_t *t=p->document->dom_document.parser?lxb_html_parser_tree(p->document->dom_document.parser):NULL;size_t kept=0;
    for(size_t i=0;i<p->template_count;i++){
        web_node_t *n=p->templates[i],*host=n->parent;int open=0;
        for(size_t k=0;t&&t->open_elements&&k<t->open_elements->length;k++)open|=t->open_elements->list[k]==n;
        if(open){p->templates[kept++]=n;continue;}
        if(!host||host->type!=LXB_DOM_NODE_TYPE_ELEMENT||web_shadow_of(host))continue;
        web_node_t *r=web_shadow_attach(p,host),*in=(web_node_t *)lxb_html_interface_template(n)->content;if(!r||!in)continue;
        for(web_node_t *c=in->first_child,*next;c;c=next){next=c->next;lxb_dom_node_remove_wo_events(c);lxb_dom_node_insert_child_wo_events(r,c);}
        lxb_dom_node_remove_wo_events(n);p->version++;if(web_connected(p,host))web_shadow_arrived(p,r);
    }
    p->template_count=kept;
}

/* ---- the rules inside ---- */
/* Trees with the same sheets, such as all the buttons of one kind, share a styler. */
struct web_scope {struct web_scope *next;css_styler_t *styler;uint64_t *key;size_t count,capacity;uint8_t used;};
static css_styler_t *inner(const web_node_t *root){const web_extra_t *e=web_extra_of(root);return e&&e->host?e->styler:NULL;}
void web_scopes_hooks(web_page_t *p,css_context_t *c){
    if(!p->root_count)return;
    c->shadow=web_shadow_of;c->slot=web_slot_of;c->host=web_host_of;c->inner=inner;c->state.above=web_above;
}
static const web_node_t *top_of(const web_node_t *n){while(n->parent)n=n->parent;return n;}
int web_sheet_inside(const web_sheet_t *s){while(s->owner)s=s->owner;return s->node&&web_host_of(top_of(s->node));}
static void scope_free(struct web_scope *s){css_styler_destroy(s->styler);free(s->key);free(s);}
void web_scopes_free(web_page_t *p){for(struct web_scope *s=p->scopes,*n;s;s=n){n=s->next;scope_free(s);}p->scopes=NULL;}
static void key_of(struct web_scope *k,const web_sheet_t *s){
    for(const web_sheet_t *i=s->imports;i;i=i->next)key_of(k,i);
    if(!s->sheet||s->disabled||WEB_GROW(k->key,k->capacity,k->count+1))return;
    k->key[k->count++]=(uint64_t)s->sheet->serial<<32|(s->cond?web_hash(s->cond->text,s->cond->length):0);
}
void web_scopes_make(web_page_t *p,css_styler_t *outer,void (*add)(css_styler_t *,web_sheet_t *)){
    for(size_t i=0;i<p->root_count;i++){web_extra_t *e=web_extra_of(p->roots[i]);e->own=NULL;e->styler=NULL;}
    web_sheet_t **end=NULL;const web_node_t *last=NULL;
    for(web_sheet_t *s=p->sheets;s;s=s->next){
        if(!s->node)continue;
        const web_node_t *r=top_of(s->node);web_extra_t *e=web_extra_of(r);if(!e||!e->host)continue;
        if(r!=last){end=&e->own;while(*end)end=&(*end)->along;last=r;}
        s->along=NULL;*end=s;end=&s->along;
    }
    css_styler_part(outer);for(struct web_scope *k=p->scopes;k;k=k->next)k->used=0;
    for(size_t i=0;i<p->root_count;i++){
        web_node_t *r=p->roots[i];web_extra_t *e=web_extra_of(r);if(!web_connected(p,r))continue;
        struct web_scope *k=calloc(1,sizeof(*k)),*same;if(!k)return;
        for(web_sheet_t *s=e->own;s;s=s->along)key_of(k,s);
        for(uint32_t j=0;j<e->adopted_count;j++)key_of(k,e->adopted[j]);
        for(same=p->scopes;same;same=same->next)if(same->count==k->count&&(!k->count||!memcmp(same->key,k->key,k->count*sizeof(*k->key))))break;
        if(same){scope_free(k);k=same;}
        else{
            k->styler=css_styler_scoped(css_styler_context(outer));if(!k->styler){scope_free(k);return;}
            for(web_sheet_t *s=e->own;s;s=s->along)add(k->styler,s);
            for(uint32_t j=0;j<e->adopted_count;j++)add(k->styler,e->adopted[j]);
            css_styler_finish(k->styler);k->next=p->scopes;p->scopes=k;
        }
        k->used=1;e->styler=k->styler;css_styler_join(outer,k->styler);
    }
    for(struct web_scope **at=&p->scopes;*at;){struct web_scope *k=*at;if(k->used)at=&k->next;else{*at=k->next;scope_free(k);}}
}
void web_sheets_adopt_in(web_page_t *p,web_node_t *root,web_sheet_t *const *list,size_t count){
    web_extra_t *e=web_extra(root);if(!e)return;
    web_sheet_t **own=count?malloc(count*sizeof(*own)):NULL;if(count&&!own)return;
    if(count)memcpy(own,list,count*sizeof(*own));
    free(e->adopted);e->adopted=own;e->adopted_count=(uint32_t)count;web_page_dirty(p,WEB_DIRTY_SCOPES|WEB_DIRTY_TREE);
}

/* ---- the top layer ---- */
void web_top_set(web_page_t *p,web_node_t *n,int how){
    web_extra_t *e=web_extra(n);if(!e||e->top==how)return;
    size_t k=0;for(size_t i=0;i<p->top_count;i++)if(p->tops[i]!=n)p->tops[k++]=p->tops[i];
    p->top_count=k;e->top=WEB_TOP_NO;
    if(how&&!WEB_GROW(p->tops,p->top_capacity,p->top_count+1)){p->tops[p->top_count++]=n;e->top=(uint8_t)how;}
    web_page_dirty(p,WEB_DIRTY_TREE);
}
void web_fullscreen(web_page_t *p,web_node_t *n){
    web_node_t *old=p->fullscreen;web_extra_t *e=web_extra_of(old);if(old==n)return;
    if(e){e->full=0;if(e->top==WEB_TOP_FULL)web_top_set(p,old,WEB_TOP_NO);}
    p->fullscreen=n;e=n?web_extra(n):NULL;if(e){e->full=1;if(n!=web_page_root(p)&&!e->top)web_top_set(p,n,WEB_TOP_FULL);}
    web_page_dirty(p,WEB_DIRTY_TREE|WEB_DIRTY_PAINT);web_view_changed(p->view);if(p->up)web_fullscreen(p->up,n?p->frame_node:NULL);
}
int web_fullscreen_leave(web_page_t *p){
    if(!p->fullscreen)return 0;
    web_node_t *n=p->fullscreen;for(web_page_t *f=p->frames;f;f=f->next_frame)if(f->frame_node==n&&web_fullscreen_leave(f)){web_event(p,n,"fullscreenchange",WEB_EVENT_BUBBLES);return 1;}
    web_fullscreen(p,NULL);web_event(p,n,"fullscreenchange",WEB_EVENT_BUBBLES);return 1;
}
unsigned web_top_place(void *page,const web_node_t *n){
    const web_page_t *p=page;const web_extra_t *e=web_extra_of(n);if(!e||!e->top)return 0;
    for(size_t i=0;i<p->top_count;i++)if(p->tops[i]==n)return (unsigned)i+1;
    return 0;
}
/* A button with popovertarget= or commandfor=, a press somewhere (n: where), Escape (n: NULL). With scripts the events of it come from there. */
int web_top_invoke(web_page_t *p,web_node_t *n){
    if(p->script){web_event(p,n,"-invoke",0);return 1;}
    size_t k;const char *id=css_attr(n,"popovertarget",&k),*how=css_attr(n,"popovertargetaction",NULL);web_node_t *t=id?web_by_id(p,id,k):NULL;if(!t||!web_has(t,"popover"))return 0;
    int on=web_extra_of(t)&&web_extra_of(t)->top;if(how&&(!strcasecmp(how,"show")?on:!strcasecmp(how,"hide")&&!on))return 1;
    if(!on)web_top_dismiss(p,n);
    web_top_set(p,t,on?WEB_TOP_NO:WEB_TOP_POPOVER);return 1;
}
int web_top_dismiss(web_page_t *p,web_node_t *n){
    if(!p->top_count)return 0;
    if(p->script){web_event(p,n?n:(web_node_t *)p->document,n?"-dismiss":"-escape",0);return 1;}
    for(size_t i=p->top_count;i--;){
        web_node_t *t=p->tops[i];const web_node_t *q=n;if(web_attr_is(t,"popover","manual"))continue;
        while(q&&q!=t)q=web_above(q);
        if(q)break;
        web_top_set(p,t,WEB_TOP_NO);if(!n)break;
    }
    return 1;
}
int web_top_covers(const web_page_t *p,const web_node_t *n){ /* a modal dialog keeps the user away from n */
    size_t from=p->top_count;while(from&&web_extra_of(p->tops[from-1])->top!=WEB_TOP_MODAL)from--;
    if(!from)return 0;
    for(;n;n=web_above(n))for(size_t i=from-1;i<p->top_count;i++)if(p->tops[i]==n)return 0;
    return 1;
}
