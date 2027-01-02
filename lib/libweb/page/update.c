/* What has to be done again after a change: the styles that the change can
 * matter for (style/reuse.c), then the boxes and their places if one of them
 * says so, else only the picture where it is different.
 * Interface: page.h. */
#include "page.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define ALL_STYLES ((unsigned)(WEB_DIRTY_TREE|WEB_DIRTY_SHEETS|WEB_DIRTY_MEDIA|WEB_DIRTY_SCOPES))
/* ---- the document changed ---- */
static int known(web_page_t *p){ /* there are styles that can stay */
    if(!p->reuse||!p->styler)return 0;
    if(p->dirty&ALL_STYLES)css_reuse_spoil(p->reuse);
    return 1;
}
static void after(web_page_t *p,int boxes){web_page_dirty(p,(boxes?WEB_DIRTY_BOXES:0)|WEB_DIRTY_MARKS);}
static void holder(web_page_t *p,web_node_t *n){ /* some elements do something with their text */
    web_node_t *e=n->type==LXB_DOM_NODE_TYPE_ELEMENT?n:n->parent;if(!e||e->type!=LXB_DOM_NODE_TYPE_ELEMENT)return;
    if(e->local_name==LXB_TAG_STYLE)web_sheet_reload_text(p,e);
    else if(web_is(e,LXB_TAG_TITLE))web_page_title(p);
    else if(web_is(e,LXB_TAG_SCRIPT))web_script_prepare(p,e,0);
}
void web_page_text_changed(web_page_t *p,web_node_t *n){
    if(!web_connected(p,n))return;
    after(p,!known(p)||css_reuse_text(p->reuse,p->styler,n->parent));holder(p,n);
}
void web_page_children_changed(web_page_t *p,web_node_t *parent,web_node_t *n,int leaves){
    p->version++;if(!web_connected(p,parent))return;
    after(p,!known(p)||css_reuse_children(p->reuse,p->styler,parent,n,leaves));holder(p,parent);
}
void web_page_attribute_changed(web_page_t *p,web_node_t *n,const char *name,const char *before,const char *now){
    p->version++;if(!web_connected(p,n))return;
    int boxes=!known(p)||css_reuse_attribute(p->reuse,p->styler,n,name,before,now);if(boxes||css_reuse_pending(p->reuse))after(p,boxes);
}
void web_page_parsed(web_page_t *p,web_node_t *const *list,size_t count){
    web_page_dirty(p,WEB_DIRTY_BOXES);if(!known(p))return;
    const web_node_t *last=NULL;
    for(size_t i=0;i<count;i++){ /* what stood there before is asked once for all that came after it */
        web_node_t *n=list[i];if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT||!n->parent||!web_connected(p,n))continue;
        const web_node_t *b=n->prev;while(b&&b->type!=LXB_DOM_NODE_TYPE_ELEMENT)b=b->prev;
        if(!b||b!=last)css_reuse_children(p->reuse,p->styler,n->parent,n,0);
        last=n;
    }
    for(web_node_t *n=web_page_root(p);n;n=n->last_child)if(n->type==LXB_DOM_NODE_TYPE_ELEMENT)css_reuse_text(p->reuse,p->styler,n); /* text may have come to any of them */
    web_page_dirty(p,WEB_DIRTY_MARKS);
}
void web_page_mark(web_page_t *p,const web_node_t *n){
    if(!known(p)){web_page_dirty(p,WEB_DIRTY_TREE);return;}
    css_reuse_mark(p->reuse,n,CSS_SELF);web_page_dirty(p,WEB_DIRTY_MARKS);
}
/* ---- sheets ---- */
static const css_cond_t *chain(web_sheet_t *s,const css_cond_t *up){if(!s->cond)return up;s->cond->up=up;return s->cond;}
static void add_sheet(css_styler_t *y,web_sheet_t *s,const css_cond_t *up,const char *layer){
    if(s->disabled)return;
    const css_cond_t *c=chain(s,up);char full[300];const char *l=layer;
    if(s->layer){snprintf(full,sizeof(full),"%s%s%s",layer?layer:"",layer?".":"",s->layer);l=full;}
    for(web_sheet_t *k=s->imports;k;k=k->next)add_sheet(y,k,c,l);
    if(s->sheet)css_styler_add(y,s->sheet,c,l);
}
static void add_scoped(css_styler_t *y,web_sheet_t *s){add_sheet(y,s,NULL,NULL);}
static void rescope(web_page_t *p){if(p->root_count){web_scopes_hooks(p,css_styler_context(p->styler));web_scopes_make(p,p->styler,add_scoped);}}
static void restyle(web_page_t *p){
    css_context_t c={.quirks=web_page_quirks(p),.media=web_page_media(p),.base=p->base,.container=web_tree_container,.animate=web_anims_style,.animate_ctx=p};
    web_sheets_fresh(p);c.state.control=web_field_state;c.state.control_ctx=p;css_styler_destroy(p->styler);p->styler=css_styler_create(&c);if(!p->styler)return;
    for(web_sheet_t *s=p->sheets;s;s=s->next)if(!web_sheet_inside(s))add_sheet(p->styler,s,NULL,NULL);
    css_styler_finish(p->styler);web_scopes_free(p);rescope(p);web_page_declare_fonts(p);
}
void web_page_limit(web_page_t *p){
    float w=0,h=0;if(p->scene)web_scene_extent(p->scene,&w,&h);
    p->extent_w=max_f(w,p->width);p->extent_h=max_f(h,p->height);
    if(p->scroll_x>p->extent_w-p->width)p->scroll_x=p->extent_w-p->width;
    if(p->scroll_y>p->extent_h-p->height)p->scroll_y=p->extent_h-p->height;
    if(p->scroll_x<0)p->scroll_x=0;
    if(p->scroll_y<0)p->scroll_y=0;
}
/* ---- styles that differ ---- */
typedef struct { web_page_t *p; web_look_t look; int layout,again,all,count; } change_t; /* again: the scene, all: the whole picture */
static int holds(const css_style_t *s){return s->transform||s->translate||s->rotate||s->scale||s->keep_3d||s->perspective.t==CSS_LEN||s->filter||s->backdrop||s->will_change;}
static int has_out(const web_box_t *b){for(const web_box_t *k=b->first;k;k=k->next)if(k->out||has_out(k))return 1;return 0;}
static void area(change_t *c,const web_box_t *b){web_clip_t k;int r=web_scene_covers(c->p->scene,&c->look,b,&k);if(r<0)c->all=1;else if(r)web_page_part(c->p,&k);}
static void restyled(void *ctx,const web_node_t *n,int which,const css_style_t *old,css_style_t *now,unsigned diff){
    change_t *c=ctx;web_page_t *p=c->p;if(diff&CSS_DIFF_LAYOUT)c->layout=1;
    if(c->layout||!(diff&(CSS_DIFF_PAINT|CSS_DIFF_DRAWING)))return;
    web_box_t *b=web_tree_box(p->tree,n);if(!b){if(now->display==CSS_D_CONTENTS)c->layout=1;return;} /* its text stands in the box around */
    if(which){
        if(which!=CSS_PE_BEFORE&&which!=CSS_PE_AFTER){c->all=c->again=1;return;} /* a marker or a hint has no box of its own */
        for(b=b->first;b&&!(b->node==n&&b->pseudo==which);)b=b->next;
        if(!b){c->layout=1;return;}
    }
    if(holds(old)!=holds(now)&&has_out(b)){c->layout=1;return;} /* what is absolute may stand in it now */
    for(web_box_t *k=b;k;k=k->same)if(!web_tree_restyled(k)){c->layout=1;return;}
    if(++c->count>64||b->same)c->all=1;
    if(!c->all){css_style_t fresh=*now;*now=*old;area(c,b);*now=fresh;}
    if(diff&CSS_DIFF_DRAWING&&b->svg){css_styler_enter(p->styler,n);b->svg=web_tree_drawing(p->tree,n,now);css_styler_leave(p->styler,n);}
    for(web_box_t *k=b;k&&!c->again;k=k->same)if(!web_scene_restyled(p->scene,k,old))c->again=1;
    if(!c->all&&!c->again)area(c,b);
    else if(!c->all)c->all=1;
}
static void nothing(void *ctx,const web_node_t *n,int which,const css_style_t *old,css_style_t *now,unsigned diff){(void)ctx;(void)n;(void)which;(void)old;(void)now;(void)diff;}
static int containers(web_page_t *p,const web_tree_t *t,const web_tree_t *old){ /* their sizes are not those that the styles in them were made for */
    int any=0;
    for(size_t i=0;i<t->boxes.capacity;i++){
        const web_node_t *n=t->boxes.keys[i];const web_box_t *b=n?web_tree_box(t,n):NULL,*o;if(!b||!b->style->container_type)continue;
        o=old?web_tree_box(old,n):NULL;if(o&&o->w-box_hpad(o)==b->w-box_hpad(b)&&(b->style->container_type!=1||o->h-box_vpad(o)==b->h-box_vpad(b)))continue;
        css_reuse_mark(p->reuse,n,CSS_INSIDE);any=1;
    }
    for(size_t i=0;old&&i<old->boxes.capacity;i++){ /* one that has no box any more; it may even be gone */
        const web_node_t *n=old->boxes.keys[i];if(!n||web_map_get(&t->boxes,n)||!css_reuse_has(p->reuse,n))continue;
        const web_box_t *b=web_tree_box(old,n);if(b&&b->style->container_type){css_reuse_mark(p->reuse,n,CSS_INSIDE);any=1;}
    }
    return any;
}
static void lay_out(web_page_t *p,int full){ /* full: no style stays */
    css_context_t *c=css_styler_context(p->styler);web_tree_t *old=p->tree;p->tree=NULL;
    if(full)css_reuse_clear(p->reuse);
    if(!css_styler_containers(p->styler)){web_tree_free(old);old=NULL;css_reuse_drop_old(p->reuse);} /* nobody asks for the sizes of the last time */
    for(int pass=0;;pass++){
        c->container_ctx=old;web_tree_t *t=web_tree_build(p->styler,p->reuse,web_page_root(p),&p->host,p->width,p->height);if(!t)break;
        web_tree_layout(t);if(pass||!css_styler_containers(p->styler)||!containers(p,t,old)){p->tree=t;break;}
        c->container_ctx=t;p->restarted=1;if(!css_reuse_run(p->reuse,p->styler,nothing,NULL)){web_tree_free(old);old=NULL;css_reuse_clear(p->reuse);}
        web_tree_free(old);old=t;
    }
    c->container_ctx=p->tree;p->restarted=0;web_tree_free(old);css_reuse_settle(p->reuse,p->styler);web_anims_end(p);
}
int web_page_update(web_page_t *p){
    if(!(p->dirty&~WEB_DIRTY_PICTURE)||!p->document||!p->fonts||p->updating){if(p->animations)web_anims_flush(p);return 0;}
    if(!web_page_root(p)||(!p->reuse&&!(p->reuse=css_reuse_create())))return 0;
    unsigned what=p->dirty;web_anims_begin(p);p->updating=1;p->dirty&=WEB_DIRTY_PICTURE;
    if(!p->styler||what&(WEB_DIRTY_SHEETS|WEB_DIRTY_MEDIA)){restyle(p);what|=WEB_DIRTY_TREE;}
    else if(what&WEB_DIRTY_SCOPES){web_sheets_fresh(p);rescope(p);what|=WEB_DIRTY_TREE;}
    if(!p->styler){p->updating=0;return 0;}
    css_context_t *c=css_styler_context(p->styler);c->state.hover=p->hover;c->state.active=p->active;c->state.focus=p->focus;c->state.target=p->target;c->state.focus_visible=p->focus_visible;
    change_t d={.p=p,.look=web_page_look(p)};if(!p->tree||!p->scene||what&WEB_DIRTY_BOXES)d.layout=1;
    css_reuse_state(p->reuse,p->styler);if(what&WEB_DIRTY_CONTROLS)css_reuse_controls(p->reuse,p->styler,web_page_root(p));
    int full=what&WEB_DIRTY_TREE||!css_reuse_run(p->reuse,p->styler,restyled,&d);
    if(full||d.layout){
        web_scene_free(p->scene);p->scene=NULL;lay_out(p,full);p->hover_rules=css_styler_states(p->styler)!=0;d.again=d.all=1;
        for(struct web_trash *t=p->trash,*n;t;t=n){n=t->next;css_sheet_free(t->sheet);free(t);}
        p->trash=NULL;
    }
    p->ticks++;if(d.again){web_scene_free(p->scene);p->scene=p->tree?web_scene_create(p->tree,&p->painter):NULL;}
    if(d.all)web_page_dirty(p,WEB_DIRTY_PAINT);
    if(d.again)web_page_limit(p);
    if(full||d.layout)web_page_want_fonts(p);
    p->updating=0;if(d.again&&p->scene)web_input_layout(p);
    web_anims_flush(p);
    return 1;
}
