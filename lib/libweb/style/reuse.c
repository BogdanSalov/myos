/* Styles that stay from one layout to the next. A change of the document
 * marks the elements it can matter for, by what the selectors name; only
 * those are made again, and what comes out tells if the layout has to follow.
 * A style keeps its address, so boxes and children see the new values.
 * Interface: css.h. */
#include "values.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct more { struct more *next; css_style_t *s; int which; } more_t; /* a pseudo-element */
typedef struct { css_style_t *own; const css_style_t *parent; more_t *more; void *drawing; uint16_t known; uint8_t dirty; } styled_t; /* known: a bit for each pseudo-element that was asked for */
struct css_reuse {
    web_map_t map; web_arena_t arena,old; css_style_t *root; size_t limit; /* old: what the last layout still has */ const lxb_dom_node_t **marked; size_t count,capacity; int all; /* all: marks would not be enough */
    web_map_t check,has; /* check: nodes whose surroundings may have a :has() about them; has: what those said of an element, a bit for each */
    const lxb_dom_node_t *hover,*active,*focus,*target; int focus_visible; /* of the last time */
};
#define ROOM (16u<<20) /* old styles are only thrown away together, when there is this much of them */

static int element(const lxb_dom_node_t *n){return n&&n->type==LXB_DOM_NODE_TYPE_ELEMENT;}
static styled_t *of(const css_reuse_t *r,const lxb_dom_node_t *n){return web_map_get(&r->map,n);}
css_reuse_t *css_reuse_create(void){return calloc(1,sizeof(css_reuse_t));}
void css_reuse_clear(css_reuse_t *r){
    web_map_free(&r->map);memset(&r->map,0,sizeof(r->map));web_arena_free(&r->old);r->old=r->arena;memset(&r->arena,0,sizeof(r->arena));web_map_free(&r->check);memset(&r->check,0,sizeof(r->check));web_map_free(&r->has);memset(&r->has,0,sizeof(r->has));r->arena.limit=512u<<20;r->root=NULL;r->limit=0;r->count=0;r->all=0;
}
void css_reuse_drop_old(css_reuse_t *r){web_arena_free(&r->old);memset(&r->old,0,sizeof(r->old));}
void css_reuse_spoil(css_reuse_t *r){r->all=1;}
void css_reuse_free(css_reuse_t *r){if(r){css_reuse_clear(r);web_arena_free(&r->old);free(r->marked);free(r);}}
int css_reuse_pending(const css_reuse_t *r){return r->all||r->count||r->check.count;}
/* ---- what differs ---- */
enum { OF_LAYOUT, OF_PAINT, OF_NOTHING };
static int about(int p){
    switch(p){
    case CSS_P_COLOR:case CSS_P_VISIBILITY:case CSS_P_TEXT_SHADOW:case CSS_P_TEXT_FILL:case CSS_P_TEXT_STROKE_COLOR:case CSS_P_TEXT_STROKE_WIDTH:case CSS_P_UNDERLINE_OFFSET:case CSS_P_ACCENT:case CSS_P_CARET_COLOR:case CSS_P_IMAGE_RENDERING:case CSS_P_SCROLLBAR_COLOR:
    case CSS_P_FILL:case CSS_P_STROKE:case CSS_P_STROKE_WIDTH:case CSS_P_FILL_OPACITY:case CSS_P_STROKE_OPACITY:case CSS_P_FILL_RULE:case CSS_P_CLIP_RULE:case CSS_P_LINECAP:case CSS_P_LINEJOIN:case CSS_P_MITER:case CSS_P_DASHARRAY:case CSS_P_DASHOFFSET:case CSS_P_MARKER_START:case CSS_P_MARKER_MID:case CSS_P_MARKER_END:case CSS_P_TEXT_ANCHOR:case CSS_P_DOMINANT:
    case CSS_P_Z_INDEX:case CSS_P_BORDER_TOP_COLOR:case CSS_P_BORDER_RIGHT_COLOR:case CSS_P_BORDER_BOTTOM_COLOR:case CSS_P_BORDER_LEFT_COLOR:case CSS_P_RADIUS_TL:case CSS_P_RADIUS_TR:case CSS_P_RADIUS_BR:case CSS_P_RADIUS_BL:
    case CSS_P_BG_COLOR:case CSS_P_BG_IMAGE:case CSS_P_BG_POSITION:case CSS_P_BG_SIZE:case CSS_P_BG_REPEAT:case CSS_P_BG_ATTACHMENT:case CSS_P_BG_ORIGIN:case CSS_P_BG_CLIP:case CSS_P_BG_BLEND:
    case CSS_P_OPACITY:case CSS_P_TRANSFORM:case CSS_P_TRANSLATE:case CSS_P_ROTATE:case CSS_P_SCALE:case CSS_P_ORIGIN:case CSS_P_TRANSFORM_STYLE:case CSS_P_PERSPECTIVE:case CSS_P_PERSPECTIVE_ORIGIN:case CSS_P_BACKFACE:case CSS_P_FILTER:case CSS_P_BACKDROP:case CSS_P_CLIP_PATH:
    case CSS_P_MASK_IMAGE:case CSS_P_MASK_SIZE:case CSS_P_MASK_POSITION:case CSS_P_MASK_REPEAT:case CSS_P_BOX_SHADOW:case CSS_P_OUTLINE_WIDTH:case CSS_P_OUTLINE_STYLE:case CSS_P_OUTLINE_COLOR:case CSS_P_OUTLINE_OFFSET:
    case CSS_P_DECORATION_LINE:case CSS_P_DECORATION_STYLE:case CSS_P_DECORATION_COLOR:case CSS_P_DECORATION_THICKNESS:case CSS_P_OBJECT_FIT:case CSS_P_OBJECT_POSITION:case CSS_P_COLUMN_RULE_COLOR:case CSS_P_STOP_COLOR:case CSS_P_STOP_OPACITY:case CSS_P_VECTOR_EFFECT:case CSS_P_ISOLATION:case CSS_P_BLEND:case CSS_P_WILL_CHANGE:
    return OF_PAINT;
    case CSS_P_CURSOR:case CSS_P_POINTER_EVENTS:case CSS_P_USER_SELECT:case CSS_P_TRANSITION:case CSS_P_ANIMATION:case CSS_P_SCROLL_BEHAVIOR:case CSS_P_RESIZE:case CSS_P_COLOR_SCHEME:return OF_NOTHING;
    default:return OF_LAYOUT;
    }
}
static int same_text(const css_style_t *a,const css_style_t *b,int p){ /* lists that css_same() knows only by their address */
    char x[2048],y[2048];int n=css_serialize(a,p,x,sizeof(x)),m=css_serialize(b,p,y,sizeof(y));
    return n==m&&n>=0&&n<(int)sizeof(x)-1&&!memcmp(x,y,(size_t)n);
}
static int listed(int p){
    int type;css_field(p,&type);
    switch(type){
    case CSS_TYPE_FAMILY:case CSS_TYPE_IMAGES:case CSS_TYPE_IMAGE:case CSS_TYPE_REPEATS:case CSS_TYPE_KWS:case CSS_TYPE_BORDER_IMAGE:case CSS_TYPE_TRACKS:case CSS_TYPE_AREAS:case CSS_TYPE_GRID_LINE:case CSS_TYPE_CONTENT:case CSS_TYPE_COUNTER:case CSS_TYPE_CLIP:case CSS_TYPE_TRANSITION:case CSS_TYPE_ANIMATION:return 1;
    default:return p==CSS_P_CONTAINER_NAME||p==CSS_P_LIST_TYPE||p==CSS_P_SCROLLBAR_COLOR;
    }
}
static int same_vars(const css_vars_t *a,const css_vars_t *b){
    if(a==b)return 1;
    if(!a||!b||a->parent!=b->parent||a->registered!=b->registered)return 0;
    const css_var_t *x=a->list,*y=b->list;
    for(;x&&y;x=x->next,y=y->next)if(x->hash!=y->hash||x->length!=y->length||memcmp(x->name,y->name,x->length)||!x->value!=!y->value||(x->value&&strcmp(x->value,y->value)))return 0;
    return !x&&!y;
}
static int by_url(const css_filter_t *f){for(;f;f=f->next)if(f->fn==CSS_F_URL)return 1;return 0;}
unsigned css_style_diff(const css_style_t *a,const css_style_t *b){
    if(!memcmp(a,b,sizeof(*a)))return 0;
    unsigned d=0;
    for(int p=0;p<CSS_LONGHANDS;p++){
        if(css_same(a,b,p)||(listed(p)&&same_text(a,b,p)))continue;
        int k=about(p);d|=(k==OF_LAYOUT?CSS_DIFF_LAYOUT:k==OF_PAINT?CSS_DIFF_PAINT:0)|(css_property_inherited(p)?CSS_DIFF_DOWN:CSS_DIFF_OWN);
    }
    if(!same_vars(a->vars,b->vars))d|=CSS_DIFF_DOWN;
    if(a->display!=b->display||a->outer!=b->outer||a->line_clamp!=b->line_clamp||a->was_inline!=b->was_inline||a->font_mono!=b->font_mono||a->font_fixed!=b->font_fixed||a->font_resource!=b->font_resource)d|=CSS_DIFF_DOWN|CSS_DIFF_LAYOUT;
    if(a->native!=b->native)d|=CSS_DIFF_PAINT;
    /* These are found or made together with the boxes. */
    if(by_url(a->filter)||by_url(b->filter)||(a->clip_path&&a->clip_path->type==7)||(b->clip_path&&b->clip_path->type==7))d|=d&CSS_DIFF_OWN?CSS_DIFF_LAYOUT:0;
    return d;
}
/* ---- styles ---- */
static int forget(css_reuse_t *r,const lxb_dom_node_t *root,css_styler_t *y){ /* 1: drawings elsewhere may use something of it */
    const css_context_t *c=y?css_styler_context(y):NULL;int used=0;
    for(const lxb_dom_node_t *n=root;n;){
        if(element(n)){
            if(of(r,n))web_map_set(&r->map,n,NULL);
            if(r->check.count&&web_map_get(&r->check,n))web_map_set(&r->check,n,NULL);
            if(r->has.count&&web_map_get(&r->has,n))web_map_set(&r->has,n,NULL);
            if(n->ns==LXB_NS_SVG&&!used&&css_attr(n,"id",NULL))used=1;
            const lxb_dom_node_t *s=c&&c->shadow?c->shadow(n):NULL;if(s)for(const lxb_dom_node_t *k=s->first_child;k;k=k->next)forget(r,k,y);
        }
        if(n->first_child){n=n->first_child;continue;}
        while(n!=root&&!n->next)n=n->parent;
        if(n==root)break;
        n=n->next;
    }
    return used;
}
css_style_t *css_reuse_root(css_reuse_t *r){return r->root?r->root:(r->root=WEB_NEW(&r->arena,css_style_t));}
css_style_t *css_reuse_find(css_reuse_t *r,const lxb_dom_node_t *n){styled_t *e=of(r,n);return e&&!css_reuse_pending(r)?e->own:NULL;}
css_style_t *css_reuse_style(css_reuse_t *r,css_styler_t *y,const lxb_dom_node_t *n,int which,const css_style_t *parent,int (*keep)(void *,const lxb_dom_node_t *,int),void *ctx){
    styled_t *e=of(r,n);more_t *m=e&&which?e->more:NULL;while(m&&m->which!=which)m=m->next;
    if(e&&e->parent==(which?e->parent:parent)&&!(which&&!(e->known>>which&1))&&(!which||parent==e->own)){css_style_t *s=which?m?m->s:NULL:e->own;if(!s||!keep||keep(ctx,n,which))return s;}
    if(!which){
        if(e)forget(r,n,y);
        size_t k=0;const char *in=css_attr(n,"style",&k);css_style_t *s=css_styler_style(y,n,0,parent,in,k,&r->arena);if(!s)return NULL;
        if(!(e=WEB_NEW(&r->arena,styled_t)))return NULL;
        *e=(styled_t){.own=s,.parent=parent};if(web_map_set(&r->map,n,e))return NULL;
        return s;
    }
    css_style_t *s=css_styler_style(y,n,which,parent,NULL,0,&r->arena);
    if(e&&parent==e->own&&which<16){
        e->known|=(uint16_t)(1u<<which);
        if(m)m->s=s;else if(s&&(m=WEB_NEW(&r->arena,more_t))){*m=(more_t){e->more,s,which};e->more=m;}
    }
    return s;
}
int css_reuse_has(const css_reuse_t *r,const lxb_dom_node_t *n){return of(r,n)!=NULL;}
void **css_reuse_drawing(css_reuse_t *r,const lxb_dom_node_t *n,web_arena_t **a){styled_t *e=of(r,n);*a=&r->arena;return e?&e->drawing:NULL;}
void css_reuse_drawings_drop(css_reuse_t *r){for(size_t i=0;i<r->map.capacity;i++){styled_t *e=r->map.values?r->map.values[i]:NULL;if(e)e->drawing=NULL;}}
/* ---- marks ---- */
static const lxb_dom_node_t *up(const css_state_t *s,const lxb_dom_node_t *n){return s->above?s->above(n):n->parent;}
static int chained(const css_state_t *s,const lxb_dom_node_t *from,const lxb_dom_node_t *n){for(;from;from=up(s,from))if(from==n)return 1;return 0;}
static const lxb_dom_node_t *next_element(const lxb_dom_node_t *n){do n=n->next;while(n&&!element(n));return n;}
static const lxb_dom_node_t *previous_element(const lxb_dom_node_t *n){do n=n->prev;while(n&&!element(n));return n;}
static void note(css_reuse_t *r,const lxb_dom_node_t *n,int how){
    styled_t *e=of(r,n);
    if(!e){ /* a part of a drawing has no style of its own here */
        const lxb_dom_node_t *u=n;while(u&&element(u)&&u->ns==LXB_NS_SVG&&!(e=of(r,u)))u=u->parent;
        if(!e)return;
        n=u;how=CSS_SELF;
    }
    if(!e->dirty){if(WEB_GROW(r->marked,r->capacity,r->count+1)){r->all=1;return;}r->marked[r->count++]=n;}
    e->dirty|=(uint8_t)how;
}
void css_reuse_mark(css_reuse_t *r,const lxb_dom_node_t *n,int where){
    if(where&CSS_ANY){r->all=1;return;}
    if(where&(CSS_SELF|CSS_INSIDE))note(r,n,where&(CSS_SELF|CSS_INSIDE));
    if(where&(CSS_AFTER|CSS_INSIDE_AFTER))for(const lxb_dom_node_t *k=next_element(n);k;k=next_element(k))note(r,k,(where&CSS_AFTER?CSS_SELF:0)|(where&CSS_INSIDE_AFTER?CSS_INSIDE:0));
    if(where&CSS_AROUND&&web_map_set(&r->check,n,r))r->all=1;
}
static int asked(const css_watch_t *w,int kind,uint32_t hash,const lxb_dom_node_t *n,int but){
    int where=0;for(;w;w=w->next)if(w->kind==kind&&w->hash==hash&&(where&w->where)!=w->where&&css_compound_may(w->compound,n,but))where|=w->where;
    return where;
}
static void look(css_reuse_t *r,css_styler_t *y,int kind,uint32_t hash,const lxb_dom_node_t *n,int but){int where=asked(css_styler_watch(y,kind,hash),kind,hash,n,but);if(where)css_reuse_mark(r,n,where);}
static int white(char c){return c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\f';}
static int has_word(const char *v,const char *w,size_t n){
    for(;v&&*v;){while(white(*v))v++;const char *at=v;while(*v&&!white(*v))v++;if((size_t)(v-at)==n&&n&&!memcmp(at,w,n))return 1;}
    return 0;
}
static void words(css_reuse_t *r,css_styler_t *y,int kind,int but,const lxb_dom_node_t *n,const char *v,const char *other){
    for(;v&&*v;){while(white(*v))v++;const char *at=v;while(*v&&!white(*v))v++;if(v>at&&!has_word(other,at,(size_t)(v-at)))look(r,y,kind,web_hash_lower(at,(size_t)(v-at)),n,but);}
}
/* The element around with a style: NULL: none of them has one. */
static const lxb_dom_node_t *styled_around(const css_reuse_t *r,const css_styler_t *y,const lxb_dom_node_t *n){
    const css_context_t *c=css_styler_context((css_styler_t *)(uintptr_t)y);
    while(n&&!(element(n)&&of(r,n)))n=!n->parent&&c->host?c->host(n):n->parent;
    return n;
}
static int boxes(css_reuse_t *r,const css_styler_t *y,const lxb_dom_node_t *n){ /* what happens in n changes the boxes */
    const lxb_dom_node_t *u=styled_around(r,y,n);if(!u)return 1;
    const styled_t *e=of(r,u);if(e->own->display==CSS_D_NONE){if(n->ns==LXB_NS_SVG){css_reuse_drawings_drop(r);return 1;}return 0;}
    if(n->ns==LXB_NS_SVG&&u->local_name==LXB_TAG_SVG){note(r,u,CSS_SELF);return 0;}
    return 1;
}
int css_reuse_attribute(css_reuse_t *r,css_styler_t *y,const lxb_dom_node_t *n,const char *name,const char *before,const char *now){
    if(!r->map.count||r->all||(before&&now&&!strcmp(before,now)))return 0;
    int class=!strcmp(name,"class"),id=!strcmp(name,"id"),style=!strcmp(name,"style"),quiet=!strncmp(name,"data-",5)||!strncmp(name,"aria-",5)||!strncmp(name,"on",2);
    if(r->has.count&&web_map_get(&r->has,n))web_map_set(&r->has,n,NULL); /* other ones may ask about it now */
    look(r,y,CSS_WATCH_ATTR,web_hash_lower(name,strlen(name)),n,class?CSS_S_CLASS:id?CSS_S_ID:CSS_S_ATTR);
    if(class){words(r,y,CSS_WATCH_CLASS,CSS_S_CLASS,n,before,now);words(r,y,CSS_WATCH_CLASS,CSS_S_CLASS,n,now,before);}
    if(id){words(r,y,CSS_WATCH_ID,CSS_S_ID,n,before,NULL);words(r,y,CSS_WATCH_ID,CSS_S_ID,n,now,NULL);}
    styled_t *e=of(r,n);int shown=0; /* in a pseudo-element */
    if(e)for(const more_t *m=e->more;m;m=m->next)for(const css_content_t *c=m->s?m->s->content:NULL;c;c=c->next)if(c->type==CSS_CONTENT_ATTR)shown=1;
    if(n->ns==LXB_NS_SVG&&!class&&!quiet){if(e){note(r,n,CSS_SELF);return 1;}return boxes(r,y,n);}
    if(class||id||quiet)return shown;
    if(style){note(r,n,CSS_SELF);return shown;}
    look(r,y,CSS_WATCH_STATE,PC_CHECKED,n,CSS_S_ATTR);
    switch(n->local_name){case LXB_TAG_TABLE:case LXB_TAG_TR:case LXB_TAG_COL:case LXB_TAG_COLGROUP:case LXB_TAG_TBODY:case LXB_TAG_THEAD:case LXB_TAG_TFOOT:note(r,n,CSS_SELF|CSS_INSIDE);break;case LXB_TAG_FIELDSET:case LXB_TAG_OPTGROUP:r->all=1;break;default:note(r,n,CSS_SELF);break;}
    if(!strcmp(name,"dir")||!strcmp(name,"lang"))r->all=1;
    static const char *const plain[]={"role","title","tabindex","href","target","rel","name","for","autocomplete","checked","loading","decoding","draggable"};
    for(size_t i=0;i<sizeof(plain)/sizeof(*plain);i++)if(!strcmp(name,plain[i]))return shown;
    return boxes(r,y,n);
}
int css_reuse_text(css_reuse_t *r,css_styler_t *y,const lxb_dom_node_t *parent){
    if(!r->map.count||r->all)return 1;
    if(!element(parent))return 1;
    look(r,y,CSS_WATCH_EMPTY,0,parent,0);
    return boxes(r,y,parent);
}
int css_reuse_children(css_reuse_t *r,css_styler_t *y,const lxb_dom_node_t *parent,const lxb_dom_node_t *n,int leaves){
    if(leaves&&element(n)){const lxb_dom_node_t **at[]={&r->hover,&r->active,&r->focus,&r->target};for(int i=0;i<4;i++)if(*at[i]&&chained(&css_styler_context(y)->state,*at[i],n))*at[i]=element(parent)?parent:NULL;}
    if(!r->map.count||r->all)return 1;
    if(element(n)){
        if(css_styler_asks_inside(y)){const lxb_dom_node_t *b=css_styler_asks_inside(y)&2?previous_element(n):NULL;css_reuse_mark(r,b?b:parent,CSS_AROUND);}
        if(forget(r,n,y))css_reuse_drawings_drop(r);const lxb_dom_node_t *before=previous_element(n),*after=next_element(n);
        if(!before&&after)look(r,y,CSS_WATCH_FIRST,0,after,0);
        if(!after&&before)look(r,y,CSS_WATCH_LAST,0,before,0);
        if(after)look(r,y,CSS_WATCH_NEXT,0,after,0);
        for(int i=0;i<3;i++){
            static const int kinds[]={CSS_WATCH_FOLLOWING,CSS_WATCH_NTH,CSS_WATCH_NTH_LAST};if(!css_styler_watch(y,kinds[i],0))continue;
            for(const lxb_dom_node_t *k=i==2?before:after;k;k=i==2?previous_element(k):next_element(k))if(of(r,k))look(r,y,kinds[i],0,k,0);
        }
    }else if(n->type!=LXB_DOM_NODE_TYPE_TEXT)return 0;
    return css_reuse_text(r,y,parent);
}
static void state(css_reuse_t *r,css_styler_t *y,const css_state_t *s,const lxb_dom_node_t *was,const lxb_dom_node_t *is,uint32_t pseudo){ /* for all around them that are not around both */
    for(int i=0;i<2;i++)for(const lxb_dom_node_t *a=i?is:was,*b=i?was:is;a;a=up(s,a))if(element(a)){if(chained(s,b,a))break;look(r,y,CSS_WATCH_STATE,pseudo,a,0);}
}
void css_reuse_state(css_reuse_t *r,css_styler_t *y){
    const css_state_t *s=&css_styler_context(y)->state;
    if(r->map.count&&!r->all){
        if(r->hover!=s->hover)state(r,y,s,r->hover,s->hover,PC_HOVER);
        if(r->active!=s->active)state(r,y,s,r->active,s->active,PC_ACTIVE);
        if(r->focus!=s->focus)state(r,y,s,r->focus,s->focus,PC_FOCUS_WITHIN);
        if(r->target!=s->target)state(r,y,s,r->target,s->target,PC_TARGET_WITHIN);
        const lxb_dom_node_t *now[]={r->focus,s->focus,r->target,s->target};
        for(int i=0;i<4;i++)if(now[i]&&element(now[i])&&(i<2?r->focus!=s->focus||r->focus_visible!=s->focus_visible:r->target!=s->target)){look(r,y,CSS_WATCH_STATE,i<2?PC_FOCUS:PC_TARGET,now[i],0);if(i<2)look(r,y,CSS_WATCH_STATE,PC_FOCUS_VISIBLE,now[i],0);}
    }
    r->hover=s->hover;r->active=s->active;r->focus=s->focus;r->target=s->target;r->focus_visible=s->focus_visible;
}
static void control(css_reuse_t *r,css_styler_t *y,const lxb_dom_node_t *n){
    switch(n->local_name){case LXB_TAG_INPUT:case LXB_TAG_BUTTON:case LXB_TAG_SELECT:case LXB_TAG_TEXTAREA:case LXB_TAG_OPTION:case LXB_TAG_FIELDSET:case LXB_TAG_FORM:case LXB_TAG_PROGRESS:case LXB_TAG_METER:look(r,y,CSS_WATCH_STATE,PC_CHECKED,n,0);break;default:break;}
}
void css_reuse_controls(css_reuse_t *r,css_styler_t *y,const lxb_dom_node_t *root){
    if(r->all||!r->map.count)return;
    for(size_t i=0;i<r->map.capacity;i++)if(r->map.values[i])control(r,y,r->map.keys[i]);
    if(css_styler_asks_inside(y))for(const lxb_dom_node_t *n=root;n;){ /* those without a style too */
        if(element(n)&&!of(r,n))control(r,y,n);
        if(n->first_child){n=n->first_child;continue;}
        while(n!=root&&!n->next)n=n->parent;
        n=n==root?NULL:n->next;
    }
}
/* ---- :has() ---- */
#define HAS_KNOWN ((uintptr_t)1<<63)
static uintptr_t has_of(css_styler_t *y,const lxb_dom_node_t *n,uintptr_t *asked){ /* asked: by those that the rest fits for */
    uintptr_t v=HAS_KNOWN,bit=1;*asked=0;
    for(const css_watch_t *w=css_styler_watch(y,CSS_WATCH_HAS,0);w;w=w->next){
        if(w->kind!=CSS_WATCH_HAS)continue;
        if(css_compound_may(w->compound,n,-1)){*asked|=bit;if(css_compound_has(w->compound,n,&css_styler_context(y)->state))v|=bit;}
        if(bit<HAS_KNOWN>>1)bit<<=1; /* the last bit is for all that are left */
    }
    return v;
}
static void has_check(css_reuse_t *r,css_styler_t *y,const lxb_dom_node_t *n){
    uintptr_t asked,was=(uintptr_t)web_map_get(&r->has,n),now=has_of(y,n,&asked),differs=was?(was^now)|(asked&HAS_KNOWN>>1):asked,bit=1;
    if(!asked&&!was)return;
    web_map_set(&r->has,n,(void *)now);differs&=~HAS_KNOWN;if(!differs)return;
    for(const css_watch_t *w=css_styler_watch(y,CSS_WATCH_HAS,0);w;w=w->next){if(w->kind!=CSS_WATCH_HAS)continue;if(differs&bit)css_reuse_mark(r,n,w->where);if(bit<HAS_KNOWN>>1)bit<<=1;}
}
static void has_checks(css_reuse_t *r,css_styler_t *y){
    web_map_t done={0};const css_context_t *c=css_styler_context(y);int beside=css_styler_asks_inside(y)&2;
    for(size_t i=0;i<r->check.capacity&&!r->all;i++){
        const lxb_dom_node_t *n=r->check.values&&r->check.values[i]?r->check.keys[i]:NULL;
        for(;n&&!web_map_get(&done,n);n=!n->parent&&c->host?c->host(n):n->parent){
            if(web_map_set(&done,n,r)){r->all=1;break;}
            if(!element(n))continue;
            has_check(r,y,n);if(beside)for(const lxb_dom_node_t *k=previous_element(n);k;k=previous_element(k))has_check(r,y,k);
        }
    }
    web_map_free(&done);web_map_free(&r->check);memset(&r->check,0,sizeof(r->check));
}
void css_reuse_settle(css_reuse_t *r,css_styler_t *y){
    css_reuse_drop_old(r);if(r->limit)return;
    r->limit=r->arena.used*2+ROOM;
    if(css_styler_asks_inside(y))for(size_t i=0;i<r->map.capacity;i++)if(r->map.values&&r->map.values[i]){const lxb_dom_node_t *n=r->map.keys[i];uintptr_t asked,v=has_of(y,n,&asked);if(asked)web_map_set(&r->has,n,(void *)v);}
}
/* ---- making them again ---- */
typedef struct { css_reuse_t *r; css_styler_t *y; void (*changed)(void *,const lxb_dom_node_t *,int,const css_style_t *,css_style_t *,unsigned); void *ctx; int all; } run_t;
static void redo(run_t *,const lxb_dom_node_t *,int how,unsigned parent);
static void redo_list(run_t *c,const lxb_dom_node_t *n,int how,unsigned parent){for(;n;n=n->next)if(element(n))redo(c,n,how,parent);}
static void redo(run_t *c,const lxb_dom_node_t *n,int how,unsigned parent){ /* parent: what differs around it */
    styled_t *e=of(c->r,n);if(!e||c->all)return;
    how|=e->dirty;e->dirty=0;if(parent&CSS_DIFF_DOWN||(parent&CSS_DIFF_OWN&&e->own->inherits))how|=CSS_SELF;
    css_context_t *q=css_styler_context(c->y);unsigned d=0;
    if(how&CSS_SELF){
        size_t k=0;const char *in=css_attr(n,"style",&k);q->place=e->own;css_style_t *s=css_styler_style(c->y,n,0,e->parent,in,k,&c->r->arena),old=*e->own;q->place=NULL;if(!s){c->all=1;return;}
        if(same_vars(old.vars,s->vars))s->vars=old.vars; /* those of the children point to them */
        d=css_style_diff(&old,s);*e->own=*s;if(old.container_type!=s->container_type||(old.container_name!=s->container_name&&(!old.container_name||!s->container_name||strcmp(old.container_name,s->container_name))))how|=CSS_INSIDE;
        if(e->drawing||n->local_name==LXB_TAG_SVG){e->drawing=NULL;d|=CSS_DIFF_DRAWING;}
        if(d&CSS_DIFF_DOWN&&n->parent&&n->parent->type==LXB_DOM_NODE_TYPE_DOCUMENT&&old.font_size!=s->font_size){c->all=1;return;} /* rem */
        if(d)c->changed(c->ctx,n,0,&old,e->own,d);
        for(int w=1;w<16;w++){
            if(!(e->known>>w&1))continue;
            more_t *m=e->more;while(m&&m->which!=w)m=m->next;
            q->place=m?m->s:NULL;s=css_styler_style(c->y,n,w,e->own,NULL,0,&c->r->arena);q->place=NULL;
            if(m&&m->s&&s){old=*m->s;unsigned k=css_style_diff(&old,s);*m->s=*s;if(k)c->changed(c->ctx,n,w,&old,m->s,k);}
            else if(s||(m&&m->s)){
                c->changed(c->ctx,n,w,m?m->s:NULL,s,CSS_DIFF_LAYOUT);
                if(m)m->s=s;else if((m=WEB_NEW(&c->r->arena,more_t))){*m=(more_t){e->more,s,w};e->more=m;}
            }
        }
    }
    if(!(how&CSS_INSIDE)&&!(d&(CSS_DIFF_DOWN|CSS_DIFF_OWN)))return;
    css_styler_enter(c->y,n);how&=CSS_INSIDE;if(how)how|=CSS_SELF;
    const lxb_dom_node_t *in=q->shadow?q->shadow(n):NULL;if(in)redo_list(c,in->first_child,how,d);
    if(q->slot&&n->local_name==LXB_TAG_SLOT){const lxb_dom_node_t *top=n;while(top->parent)top=top->parent;const lxb_dom_node_t *host=q->host(top);if(host)for(const lxb_dom_node_t *k=host->first_child;k;k=k->next)if(element(k)&&q->slot(k)==n)redo(c,k,how,d);}
    redo_list(c,n->first_child,how,in?0:d);css_styler_leave(c->y,n);
}
static int depth(const css_context_t *c,const lxb_dom_node_t *n){int d=0;for(;n;n=up(&c->state,n))d++;return d;}
typedef struct { const lxb_dom_node_t *n; int depth; size_t order; } turn_t;
static int by_depth(const void *a,const void *b){const turn_t *x=a,*y=b;return x->depth!=y->depth?x->depth<y->depth?-1:1:x->order<y->order?-1:1;}
int css_reuse_run(css_reuse_t *r,css_styler_t *y,void (*changed)(void *,const lxb_dom_node_t *,int,const css_style_t *,css_style_t *,unsigned),void *ctx){
    if(r->check.count&&!r->all)has_checks(r,y);
    if(r->all||r->arena.used>r->limit)return 0;
    run_t c={r,y,changed,ctx,0};const css_context_t *q=css_styler_context(y);turn_t *v=malloc((r->count+1)*sizeof(*v));if(!v)return 0;
    size_t count=r->count;for(size_t i=0;i<count;i++)v[i]=(turn_t){r->marked[i],depth(q,r->marked[i]),i};
    if(count>1)qsort(v,count,sizeof(*v),by_depth); /* those around first: what is in them may depend on them */
    r->count=0;
    for(size_t i=0;i<count&&!c.all;i++){
        styled_t *e=of(r,v[i].n);if(!e||!e->dirty)continue;
        const lxb_dom_node_t *chain[256];int k=0;for(const lxb_dom_node_t *u=up(&q->state,v[i].n);element(u)&&k<256;u=up(&q->state,u))chain[k++]=u;
        for(int j=k;j--;)css_styler_enter(y,chain[j]);
        redo(&c,v[i].n,0,0);
        for(int j=0;j<k;j++)css_styler_leave(y,chain[j]);
    }
    free(v);return !c.all;
}
