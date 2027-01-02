/* Input of a page: which element the mouse is over, clicks and what they do,
 * selecting text, keys, focus, scroll bars. Interface: page.h. */
#include "page.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { DRAG_NONE, DRAG_TEXT, DRAG_FIELD, DRAG_BAR, DRAG_RANGE };
#define BAR 8.0f /* width of a scroll bar */
struct web_input {
    float x,y; int inside,drag,clicks; unsigned buttons,mods; double clicked; float click_x,click_y; web_node_t *pressed,*dragged; int button;
    const web_node_t *bar_node; int bar_axis; float bar_from,bar_at; /* DRAG_BAR; bar_node NULL: of the window */
    web_page_t *captured; /* a frame that got the press */ char link[512]; uint8_t cursor,moved; web_point_t origin_a,origin_b; int unit; double bars_until;
};
struct web_input *web_input_create(void){return calloc(1,sizeof(struct web_input));}
void web_input_free(struct web_input *i){free(i);}

/* ---- what is there ---- */
static web_node_t *element_of(const web_node_t *n){
    while(n&&n->type!=LXB_DOM_NODE_TYPE_ELEMENT){const web_extra_t *e=web_extra_of(n);n=e&&e->host?e->host:n->parent;}
    return (web_node_t *)(uintptr_t)n;
}
static web_node_t *up(const web_node_t *n){return element_of(web_above(n));}
static web_node_t *hit(web_page_t *p,float x,float y,web_hit_t *h){
    web_page_update(p);memset(h,0,sizeof(*h));if(!p->scene)return web_page_root(p);
    web_look_t look=web_page_look(p);if(!web_scene_hit(p->scene,&look,x,y,h)||!h->box)return web_page_root(p);
    const web_box_t *b=h->box;while(b&&!b->node)b=b->parent;
    web_node_t *n=b?element_of(b->node):NULL;if(n&&p->top_count&&web_top_covers(p,n)){memset(h,0,sizeof(*h));n=NULL;}
    return n?n:web_page_root(p);
}
static web_node_t *link_of(const web_node_t *n){for(;n;n=up(n))if((web_is(n,LXB_TAG_A)||web_is(n,LXB_TAG_AREA)||(n->type==LXB_DOM_NODE_TYPE_ELEMENT&&n->local_name==LXB_TAG_A))&&web_has(n,"href"))return (web_node_t *)(uintptr_t)n;return NULL;}
static web_node_t *label_target(web_page_t *p,web_node_t *n,web_node_t **label){ /* the control a click on a label is for */
    for(web_node_t *k=n;k;k=up(k)){
        if(web_field_kind(k)||web_is(k,LXB_TAG_A))return NULL;
        if(!web_is(k,LXB_TAG_LABEL))continue;
        *label=k;size_t m;const char *f=css_attr(k,"for",&m);if(f)return web_by_id(p,f,m);
        for(web_node_t *c=web_next(k,k);c;c=web_next(c,k))if(web_field_kind(c)&&!web_attr_is(c,"type","hidden"))return c;
        return NULL;
    }
    return NULL;
}
static void page_point(web_page_t *p,const web_input_event_t *e,float *x,float *y){*x=(float)e->x/p->scale;*y=(float)e->y/p->scale;}
static web_page_t *frame_at(web_page_t *p,web_node_t *n,float x,float y,web_input_event_t *e){ /* the page in an iframe under the point */
    web_extra_t *x_=web_extra_of(n);if(!web_is(n,LXB_TAG_IFRAME)||!x_||!x_->frame)return NULL;
    web_rect_t r;const web_box_t *b=web_tree_box(p->tree,n);if(!b||!web_page_rect(p,n,&r))return NULL;
    e->x=(int)((x-r.x-content_x(b))*p->scale);e->y=(int)((y-r.y-content_y(b))*p->scale);return x_->frame;
}
/* ---- hover, cursor ---- */
static const uint8_t cursors[]={WEB_CURSOR_DEFAULT,WEB_CURSOR_DEFAULT,WEB_CURSOR_POINTER,WEB_CURSOR_TEXT,WEB_CURSOR_MOVE,WEB_CURSOR_NO,WEB_CURSOR_WAIT,WEB_CURSOR_WAIT,WEB_CURSOR_DEFAULT,WEB_CURSOR_CROSS,WEB_CURSOR_MOVE,WEB_CURSOR_MOVE,WEB_CURSOR_NONE,WEB_CURSOR_RESIZE_X,WEB_CURSOR_RESIZE_Y,WEB_CURSOR_RESIZE_X,WEB_CURSOR_RESIZE_Y,WEB_CURSOR_RESIZE_NWSE,WEB_CURSOR_RESIZE_NESW,WEB_CURSOR_POINTER,WEB_CURSOR_POINTER,WEB_CURSOR_MOVE,WEB_CURSOR_DEFAULT,WEB_CURSOR_RESIZE_Y,WEB_CURSOR_RESIZE_Y,WEB_CURSOR_RESIZE_X,WEB_CURSOR_RESIZE_X,WEB_CURSOR_RESIZE_NESW,WEB_CURSOR_RESIZE_NWSE,WEB_CURSOR_RESIZE_NWSE,WEB_CURSOR_RESIZE_NESW};
static void set_cursor(web_page_t *p,const web_hit_t *h,const web_node_t *n){
    struct web_input *i=p->input;int c=WEB_CURSOR_DEFAULT;const css_style_t *s=h->box?h->box->style:NULL;
    if(s&&s->cursor)c=s->cursor<sizeof(cursors)?cursors[s->cursor]:WEB_CURSOR_DEFAULT;
    else if(h->box&&h->box->inner==BOX_TEXT&&s->user_select!=1)c=WEB_CURSOR_TEXT;
    char link[512]="";const web_node_t *a=n?link_of(n):NULL;if(a){char *u=web_attr(a,"href"),*full=u?web_url_resolve(p->base,u):NULL;if(full)snprintf(link,sizeof(link),"%s",full);free(u);free(full);}
    if(c!=i->cursor||strcmp(link,i->link)){i->cursor=(uint8_t)c;memcpy(i->link,link,sizeof(link));web_view_changed(p->view);}
}
static int holds(const web_node_t *outer,const web_node_t *n){for(;n;n=up(n))if(n==outer)return 1;return 0;}
static void over(web_page_t *p,web_node_t *n,const web_input_event_t *e){ /* the mouse goes to another element */
    web_node_t *old=p->hover;if(old==n)return;
    p->hover=n;if(p->hover_rules)web_page_dirty(p,WEB_DIRTY_MARKS);
    if(!p->script)return;
    if(old){
        web_event_mouse(p,old,"pointerout",e,0,n);web_event_mouse(p,old,"mouseout",e,0,n);
        for(web_node_t *k=old;k&&!holds(k,n);k=up(k)){web_event_mouse(p,k,"pointerleave",e,0,n);web_event_mouse(p,k,"mouseleave",e,0,n);}
    }
    if(n){
        web_event_mouse(p,n,"pointerover",e,0,old);web_event_mouse(p,n,"mouseover",e,0,old);
        web_node_t *path[256];int c=0;for(web_node_t *k=n;k&&c<256&&!holds(k,old);k=up(k))path[c++]=k;
        while(c--){web_event_mouse(p,path[c],"pointerenter",e,0,old);web_event_mouse(p,path[c],"mouseenter",e,0,old);}
    }
}
void web_input_layout(web_page_t *p){struct web_input *i=p->input;if(i->inside&&!i->buttons)i->moved=1;}
/* ---- selection ---- */
static web_point_t point_of(const web_hit_t *h){const web_box_t *b=h->text.box;if(!b||!b->node||b->node->type!=LXB_DOM_NODE_TYPE_TEXT)return (web_point_t){0};const lexbor_str_t *s=&((const lxb_dom_character_data_t *)b->node)->data;size_t at=(size_t)(b->text-(const char *)s->data);return (web_point_t){b->node,at<=s->length?(uint32_t)at+h->text.at:h->text.at};}
static int before(web_point_t a,web_point_t b){
    if(a.node==b.node)return a.at<b.at;
    int da=0,db=0;const web_node_t *x=a.node,*y=b.node;for(const web_node_t *n=x;n;n=n->parent)da++;
    for(const web_node_t *n=y;n;n=n->parent)db++;
    for(;da>db;da--)x=x->parent;
    for(;db>da;db--)y=y->parent;
    while(x&&y&&x->parent!=y->parent){x=x->parent;y=y->parent;}
    for(const web_node_t *n=x;n;n=n->next)if(n==y)return 1;
    return 0;
}
static int ordered(web_page_t *p,web_point_t *a,web_point_t *b){
    *a=p->anchor;*b=p->caret;if(!a->node||!b->node||(a->node==b->node&&a->at==b->at))return 0;
    if(before(*b,*a)){web_point_t t=*a;*a=*b;*b=t;}
    return 1;
}
static const web_box_t *text_box_at(web_page_t *p,web_point_t *q,int end){ /* the box with this place of the DOM; the nearest one when it isn't shown */
    const web_node_t *n=q->node,*root=(const web_node_t *)p->document;
    if(n->type==LXB_DOM_NODE_TYPE_ELEMENT||n->type==LXB_DOM_NODE_TYPE_DOCUMENT){uint32_t k=q->at;const web_node_t *c=n->first_child;while(c&&k){c=c->next;k--;}n=c?c:web_next_out(n,root);q->at=0;if(end){const web_node_t *l=NULL;for(const web_node_t *m=root;m&&m!=n;m=web_next(m,root))if(m->type==LXB_DOM_NODE_TYPE_TEXT&&web_tree_box(p->tree,m))l=m;n=l;q->at=UINT32_MAX;}}
    for(;n;n=web_next(n,root)){
        if(n->type!=LXB_DOM_NODE_TYPE_TEXT){q->at=0;continue;}
        const web_box_t *b=web_tree_box(p->tree,n);if(!b){q->at=0;continue;}
        const char *data=(const char *)((const lxb_dom_character_data_t *)n)->data.data;
        for(const web_box_t *k=b;k;k=k->same){size_t from=(size_t)(k->text-data);if(from>(1u<<30))from=0;if(!k->same||q->at<=from+k->length){q->at=q->at==UINT32_MAX?k->length:q->at>from?q->at-(uint32_t)from:0;if(q->at>k->length)q->at=k->length;return k;}}
    }
    return NULL;
}
void web_input_selection(web_page_t *p,web_look_t *look){
    web_point_t a,b;if(!p->tree||!ordered(p,&a,&b)||!web_connected(p,a.node)||!web_connected(p,b.node))return;
    const web_box_t *x=text_box_at(p,&a,0),*y=text_box_at(p,&b,1);if(!x||!y)return;
    look->from=(web_text_place_t){x,a.at};look->to=(web_text_place_t){y,b.at};look->select_color=p->window_focus?0xffb4d5feu:0xffdcdcdcu;
}
typedef struct { char *s; size_t n,cap; int lines; } out_t;
static void put(out_t *o,const char *s,size_t n){if(WEB_GROW(o->s,o->cap,o->n+n+2))return;memcpy(o->s+o->n,s,n);o->n+=n;o->s[o->n]=0;}
/* Text as it is seen: white space as in the layout, blocks on their own lines. from, to: NULL for all of root. */
static void visible_text(web_page_t *p,const web_node_t *root,const web_point_t *from,const web_point_t *to,out_t *o){
    int active=!from;
    for(const web_node_t *n=root;n;){
        const web_node_t *next=web_next(n,root);const web_box_t *b=web_tree_box(p->tree,n);
        if(from&&n==from->node)active=1;
        if(n->type==LXB_DOM_NODE_TYPE_ELEMENT){
            if(!b&&!(n->first_child&&web_connected(p,n))){n=web_next_out(n,root);continue;}
            if(active&&web_is(n,LXB_TAG_BR)){while(o->n&&o->s[o->n-1]==' ')o->n--;put(o,"\n",1);}
            else if(b&&b->inner!=BOX_INLINE&&!b->is_inline&&o->n&&active){if(b->inner==BOX_CELL){if(o->s[o->n-1]!='\n'&&b->prev)put(o,"\t",1);}else if(o->s[o->n-1]!='\n')put(o,"\n",1);if(web_is(n,LXB_TAG_P)&&o->n>1&&o->s[o->n-2]!='\n')put(o,"\n",1);}
        }else if(n->type==LXB_DOM_NODE_TYPE_TEXT&&active&&b){
            const lexbor_str_t *s=&((const lxb_dom_character_data_t *)n)->data;size_t a=0,z=s->length;if(from&&n==from->node)a=from->at;if(to&&n==to->node)z=to->at;
            if(z>s->length)z=s->length;
            int ws=b->style->white_space,keep=ws==CSS_WS_PRE||ws==CSS_WS_PRE_WRAP||ws==CSS_WS_BREAK_SPACES,tr=b->style->text_transform;
            for(size_t i=a;i<z;i++){char c=(char)s->data[i];if(!keep&&(unsigned char)c<=' '){if(o->n&&o->s[o->n-1]!=' '&&o->s[o->n-1]!='\n'&&o->s[o->n-1]!='\t')put(o," ",1);continue;}if(tr==1&&c>='a'&&c<='z')c=(char)(c-32);else if(tr==2&&c>='A'&&c<='Z')c=(char)(c+32);put(o,&c,1);}
        }
        if(to&&n==to->node)break;
        /* leaving blocks ends their line */
        for(const web_node_t *k=n;active&&k&&k!=root&&!(k==n&&n->first_child);k=k->parent){const web_box_t *q=web_tree_box(p->tree,k);if(q&&q->inner!=BOX_INLINE&&q->inner!=BOX_TEXT&&q->inner!=BOX_BREAK&&q->inner!=BOX_CELL&&!q->is_inline&&o->n&&o->s[o->n-1]!='\n')put(o,"\n",1);if(k->next)break;}
        n=next;
    }
    while(o->n&&(o->s[o->n-1]=='\n'||o->s[o->n-1]==' '))o->s[--o->n]=0;
}
char *web_visible_text(web_page_t *p,const web_node_t *n){web_page_update(p);out_t o={0};if(p->tree)visible_text(p,n,NULL,NULL,&o);return o.s?o.s:calloc(1,1);}
void web_page_text_rects(web_page_t *p,const web_node_t *n,uint32_t from,uint32_t to,web_range_rects_t *o){
    const web_box_t *b=p->tree?web_tree_box(p->tree,n):NULL;web_rect_t seen,all={0};int any=0;if(!b)return;
    const char *data=(const char *)((const lxb_dom_character_data_t *)n)->data.data;
    for(;b;b=b->same){
        const web_box_t *c=b->parent;while(c&&!c->frag_count)c=c->parent;
        size_t at=(size_t)(b->text-data);if(at>(1u<<30))at=0; /* a changed copy of the text */
        for(uint32_t i=0;c&&i<c->frag_count;i++){
            const web_frag_t *f=&c->frags[i];if(f->box!=b||f->type!=FRAG_TEXT)continue;
            float x=c->ax+f->x,y=c->ay+f->y;if(!any){all=(web_rect_t){x,y,f->w,f->h};any=1;}else{float r=max_f(all.x+all.w,x+f->w),q=max_f(all.y+all.h,y+f->h);all.x=min_f(all.x,x);all.y=min_f(all.y,y);all.w=r-all.x;all.h=q-all.y;}
            uint32_t s=(uint32_t)at+f->start,e=s+f->length,u=from>s?from:s,v=to<e?to:e;if(u>v||(u==v&&from!=to))continue;
            float l=u>s?web_text_width(p->tree,b->style,data+s,u-s):0,w=v<e||u>s?web_text_width(p->tree,b->style,data+u,v-u):f->w;
            if(!WEB_GROW(o->v,o->capacity,o->count+1))o->v[o->count++]=(web_rect_t){x+l,y,w,f->h};
            if(from==to)goto out;
        }
    }
out:
    if(any&&web_page_rect(p,n,&seen))for(size_t i=0;i<o->count;i++){o->v[i].x+=seen.x-all.x;o->v[i].y+=seen.y-all.y;}
}
char *web_selected_text(web_page_t *p){
    web_node_t *f=p->focus;if(f&&web_field_editable(f)){web_field_t *k=web_field(f);char *v=web_field_value(f);if(!v||!k||web_attr_is(f,"type","password")){free(v);return NULL;}uint32_t a=k->anchor<k->caret?k->anchor:k->caret,b=k->anchor<k->caret?k->caret:k->anchor;size_t n=strlen(v);if(b>n)b=(uint32_t)n;if(a<b){char *s=strndup(v+a,b-a);free(v);return s;}free(v);return NULL;}
    web_point_t a,b;web_page_update(p);if(!p->tree||!ordered(p,&a,&b))return NULL;
    out_t o={0};visible_text(p,web_page_root(p),&a,&b,&o);return o.s;
}
static void select_to(web_page_t *p,web_point_t a,web_point_t b){
    if(p->anchor.node==a.node&&p->anchor.at==a.at&&p->caret.node==b.node&&p->caret.at==b.at)return;
    p->anchor=a;p->caret=b;web_page_dirty(p,WEB_DIRTY_PAINT);web_event(p,(web_node_t *)p->document,"selectionchange",0);
}
static int word_char(unsigned char c){return c>=0x80||c=='_'||(c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z');}
static void unit_at(web_page_t *p,web_point_t q,int unit,web_point_t *a,web_point_t *b){ /* the word or block around */
    *a=*b=q;if(!q.node||!unit)return;
    const lexbor_str_t *s=&((const lxb_dom_character_data_t *)q.node)->data;
    if(unit==1){
        uint32_t i=q.at,j=q.at;if(i<s->length&&!word_char(s->data[i])&&(!i||!word_char(s->data[i-1]))){b->at=i+1;return;}
        while(i&&word_char(s->data[i-1]))i--;
        while(j<s->length&&word_char(s->data[j]))j++;
        a->at=i;b->at=j;return;
    }
    const web_box_t *k=web_tree_box(p->tree,q.node);while(k&&(k->inner==BOX_TEXT||k->inner==BOX_INLINE||!k->node))k=k->parent;
    const web_node_t *first=NULL,*last=NULL;if(k)for(const web_node_t *n=k->node;n;n=web_next(n,k->node))if(n->type==LXB_DOM_NODE_TYPE_TEXT&&web_tree_box(p->tree,n)){if(!first)first=n;last=n;}
    if(first){*a=(web_point_t){first,0};*b=(web_point_t){last,(uint32_t)((const lxb_dom_character_data_t *)last)->data.length};}
}
static int selectable(const web_node_t *n,const web_hit_t *h){return !(h->box&&h->box->style->user_select==1)&&!web_is(n,LXB_TAG_BUTTON)&&!web_field_kind(n);}
/* ---- focus ---- */
int web_focusable(web_page_t *p,const web_node_t *n,int by_tab){
    if(!n||n->type!=LXB_DOM_NODE_TYPE_ELEMENT)return 0;
    size_t k;const char *t=css_attr(n,"tabindex",&k);int index=t?atoi(t):0;if(by_tab&&t&&index<0)return 0;
    int can=t!=NULL||(web_is(n,LXB_TAG_A)&&web_has(n,"href"))||web_is(n,LXB_TAG_IFRAME)||web_is(n,LXB_TAG_SUMMARY)||web_attr_is(n,"contenteditable","")||web_attr_is(n,"contenteditable","true");
    int kind=web_field_kind(n);if(kind&&kind!=CONTROL_PROGRESS&&kind!=CONTROL_METER)can=!web_field_disabled(n)&&!web_attr_is(n,"type","hidden");
    if(!can)return 0;
    const web_box_t *b=p->tree?web_tree_box(p->tree,n):NULL;return b&&b->style->visibility==0;
}
void web_page_focus(web_page_t *p,web_node_t *n,int by_key){
    web_node_t *old=p->focus;if(old==n)return;
    if(n)for(web_page_t *c=p;c->up;c=c->up)if(c->frame_node&&c->up->focus!=c->frame_node)web_page_focus(c->up,c->frame_node,0);
    p->focus=NULL;
    if(old){
        web_field_t *f=web_extra_of(old)?web_extra_of(old)->field:NULL;
        if(f){f->typing=0;if(f->changed){char *now=web_field_value(old);int differs=!f->at_focus||!now||strcmp(f->at_focus,now);free(now);f->changed=0;if(differs)web_event(p,old,"change",WEB_EVENT_BUBBLES);}free(f->at_focus);f->at_focus=NULL;}
        web_event_focus(p,old,"blur",n);web_event_focus(p,old,"focusout",n);
        if(p->focus)return; /* a listener chose another one */
    }
    p->focus=n;p->focus_visible=(uint8_t)(by_key||(n&&web_field_editable(n)));web_page_dirty(p,WEB_DIRTY_MARKS|WEB_DIRTY_PAINT);web_view_changed(p->view);
    if(n){
        if(by_key&&web_date_kind(n))web_date_focus(p,n,by_key>1);
        if(web_field_editable(n)){web_field_t *f=web_field(n);if(f){free(f->at_focus);f->at_focus=web_field_value(n);f->changed=0;if(by_key&&web_field_kind(n)==CONTROL_TEXT){f->anchor=0;f->caret=(uint32_t)(f->at_focus?strlen(f->at_focus):0);}}}
        if(by_key)web_page_reveal(p,n,0);
        web_event_focus(p,n,"focus",old);web_event_focus(p,n,"focusin",old);
    }
}
static void next_focus(web_page_t *p,int back){
    web_node_t *root=web_page_root(p),*best=NULL,*first=NULL,*prev=NULL,*last=NULL;int seen=0;web_page_update(p);
    for(int want=1;want>=0;want--)for(web_node_t *n=root;n;n=web_next(n,root)){ /* positive tabindex comes first */
        size_t k;const char *t=n->type==LXB_DOM_NODE_TYPE_ELEMENT?css_attr(n,"tabindex",&k):NULL;if((t&&atoi(t)>0)!=want||!web_focusable(p,n,1))continue;
        if(web_attr_is(n,"type","radio")&&!web_field_checked(n)&&n!=p->focus){int other=0;for(web_node_t *r=root;r&&!other;r=web_next(r,root))if(r!=n&&web_attr_is(r,"type","radio")){char *a=web_attr(n,"name"),*b=web_attr(r,"name");other=a&&b&&!strcmp(a,b)&&web_field_checked(r);free(a);free(b);}if(other)continue;}
        if(!first)first=n;
        if(n==p->focus){seen=1;prev=last;}
        else if(seen&&!best&&!back)best=n;
        last=n;
    }
    if(back)best=p->focus?(prev?prev:last):last;
    web_page_focus(p,best?best:first,back?2:1);
}
void web_input_window_focus(web_page_t *p,int on){
    if(p->window_focus==on)return;
    p->window_focus=(uint8_t)on;web_page_dirty(p,WEB_DIRTY_PAINT);web_event(p,NULL,on?"focus":"blur",0);
    for(web_page_t *f=p->frames;f;f=f->next_frame)web_input_window_focus(f,on);
    if(!on){struct web_input *i=p->input;i->buttons=0;i->drag=DRAG_NONE;if(p->active){p->active=NULL;web_page_dirty(p,WEB_DIRTY_MARKS);}}
}
/* ---- scroll bars ---- */
typedef struct { float x,y,w,h,from,size; const css_style_t *style; } bar_t; /* the strip, and the thumb in it along the axis; CSS pixels of the window */
static int thumb(float room,float content,float at,float *from,float *size){if(content<=room+0.5f||room<20)return 0;*size=max_f(room*room/content,24);*from=(room-*size)*(at/(content-room));return 1;}
static int root_bar(web_page_t *p,int axis,bar_t *b){
    const web_box_t *r=p->tree?web_tree_box(p->tree,web_page_root(p)):NULL,*y=p->tree?web_tree_box(p->tree,web_page_body(p)):NULL;if(!r)return 0;
    const css_style_t *s=r->style;if(s->overflow_x==CSS_OVERFLOW_VISIBLE&&s->overflow_y==CSS_OVERFLOW_VISIBLE&&y)s=y->style;
    if(p->frame_node&&(web_attr_is(p->frame_node,"scrolling","no")||web_attr_is(p->frame_node,"scrolling","off")))return 0;
    int o=axis?s->overflow_y:s->overflow_x;if(o==CSS_OVERFLOW_HIDDEN||o==CSS_OVERFLOW_CLIP||r->style->scrollbar_width==2)return 0;
    if(axis){*b=(bar_t){.x=p->width-BAR,.w=BAR,.h=p->height,.style=r->style};return thumb(p->height,p->extent_h,p->scroll_y,&b->from,&b->size);}
    *b=(bar_t){.y=p->height-BAR,.w=p->width,.h=BAR,.style=r->style};return thumb(p->width,p->extent_w,p->scroll_x,&b->from,&b->size);
}
static int root_scrolls(web_page_t *p,int axis){bar_t b;return root_bar(p,axis,&b);}
static int box_bar(web_page_t *p,const web_box_t *k,int axis,bar_t *b){
    if(!k->node||!web_box_scrolls(k,axis)||k->style->scrollbar_width==2||k->node==web_page_root(p))return 0;
    web_rect_t r;web_look_t look=web_page_look(p);if(!web_scene_rect(p->scene,&look,k,&r))return 0;
    const web_extra_t *e=web_extra_of(k->node);float x=r.x+k->border[3],y=r.y+k->border[0],w=k->w-k->border[1]-k->border[3],h=k->h-k->border[0]-k->border[2];
    if(axis){*b=(bar_t){.x=x+w-BAR,.y=y,.w=BAR,.h=h,.style=k->style};return thumb(h,k->scroll_h,e?e->scroll_y:0,&b->from,&b->size);}
    *b=(bar_t){.x=x,.y=y+h-BAR,.w=w,.h=BAR,.style=k->style};return thumb(w,k->scroll_w,e?e->scroll_x:0,&b->from,&b->size);
}
static void bar_draw(web_page_t *p,web_surface_t *to,const web_clip_t *clip,const bar_t *b,int axis,int held){
    float z=p->scale,m=2*z,r[8];web_path_t q={0};for(int i=0;i<8;i++)r[i]=BAR*z/2-m/2;
    if(axis)web_path_round_rect(&q,b->x*z+m/2,(b->y+b->from)*z+m/2,b->w*z-m,b->size*z-m,r);else web_path_round_rect(&q,(b->x+b->from)*z+m/2,b->y*z+m/2,b->size*z-m,b->h*z-m,r);
    web_clip_t all=*clip;web_matrix_t i=WEB_IDENTITY;uint32_t track=web_scrollbar_color(b->style,1,0);
    if(track>>24){web_path_t t={0};web_brush_t c=web_brush_color(track);web_path_rect(&t,b->x*z,b->y*z,b->w*z,b->h*z);web_fill_path(to,&all,&t,&i,0,&c,WEB_OP_OVER);web_path_free(&t);}
    web_brush_t c=web_brush_color(web_scrollbar_color(b->style,0,held?0xb0606060u:0x80707070u));web_fill_path(to,&all,&q,&i,0,&c,WEB_OP_OVER);web_path_free(&q);
}
static const web_box_t *scroller(web_page_t *p,const web_node_t *n,int axis){for(;n;n=up(n)){const web_box_t *b=web_tree_box(p->tree,n);if(b&&n!=web_page_root(p)&&web_box_scrolls(b,axis))return b;}return NULL;}
void web_input_bars(web_page_t *p,web_surface_t *to,const web_clip_t *clip){
    struct web_input *i=p->input;
    for(int a=0;a<2;a++){bar_t b;if(root_bar(p,a,&b))bar_draw(p,to,clip,&b,a,i->drag==DRAG_BAR&&!i->bar_node&&i->bar_axis==a);}
    /* Inside the page only what the mouse is over shows its bars. */
    if(i->inside&&p->hover)for(int a=0;a<2;a++){const web_box_t *k=scroller(p,i->drag==DRAG_BAR&&i->bar_node?i->bar_node:p->hover,a);bar_t b;if(k&&box_bar(p,k,a,&b))bar_draw(p,to,clip,&b,a,i->drag==DRAG_BAR&&i->bar_node==k->node&&i->bar_axis==a);}
}
static int bar_press(web_page_t *p,const web_node_t *n,float x,float y){
    struct web_input *i=p->input;
    for(int a=0;a<2;a++)for(int own=0;own<2;own++){
        bar_t b;const web_box_t *k=own?scroller(p,n,a):NULL;if(own?!k||!box_bar(p,k,a,&b):!root_bar(p,a,&b))continue;
        if(x<b.x||x>=b.x+b.w||y<b.y||y>=b.y+b.h)continue;
        float at=a?y-b.y:x-b.x,room=a?b.h:b.w,content=own?(a?k->scroll_h:k->scroll_w):(a?p->extent_h:p->extent_w);web_extra_t *e=own?web_extra((web_node_t *)(uintptr_t)k->node):NULL;float now=own?(e?(a?e->scroll_y:e->scroll_x):0):a?p->scroll_y:p->scroll_x;
        if(at<b.from||at>=b.from+b.size){now+=at<b.from?-room*0.9f:room*0.9f;if(own)web_page_scroll_box(p,k,a?e->scroll_x:now,a?now:e->scroll_y);else web_page_scroll(p,a?p->scroll_x:now,a?now:p->scroll_y);return 1;}
        i->drag=DRAG_BAR;i->bar_node=own?k->node:NULL;i->bar_axis=a;i->bar_from=now;i->bar_at=a?y:x;(void)content;web_page_dirty(p,WEB_DIRTY_PAINT);return 1;
    }
    return 0;
}
static void bar_drag(web_page_t *p,float x,float y){
    struct web_input *i=p->input;int a=i->bar_axis;bar_t b;const web_box_t *k=i->bar_node?web_tree_box(p->tree,i->bar_node):NULL;if(i->bar_node?!k||!box_bar(p,k,a,&b):!root_bar(p,a,&b))return;
    float room=a?b.h:b.w,content=k?(a?k->scroll_h:k->scroll_w):(a?p->extent_h:p->extent_w),to=i->bar_from+((a?y:x)-i->bar_at)*(content-room)/max_f(room-b.size,1);
    if(k){web_extra_t *e=web_extra((web_node_t *)(uintptr_t)k->node);if(e)web_page_scroll_box(p,k,a?e->scroll_x:to,a?to:e->scroll_y);}else web_page_scroll(p,a?p->scroll_x:to,a?to:p->scroll_y);
}
/* ---- clicks ---- */
static void toggle_details(web_page_t *p,web_node_t *n){web_attr_set(p,n,"open",web_has(n,"open")?NULL:"",0);web_event(p,n,"toggle",0);}
static void follow(web_page_t *p,web_node_t *a,unsigned mods,int button){
    char *h=web_attr(a,"href"),*u=h?web_url_resolve(p->base,h):NULL,*t=web_attr(a,"target");
    if(u&&web_has(a,"download")&&!web_url_is(u,"javascript")){char *name=web_attr(a,"download"),*type=NULL;size_t n=0;char *data=web_url_is(u,"blob")?web_script_blob(p,u,&n,&type):NULL;if(data){web_request_t r={.kind=WEB_ASK_DOWNLOAD,.url=u,.text=name,.data=data,.size=n};web_view_ask(p->view,&r,NULL,NULL);}else web_view_keep(p->view,u,name);free(name);free(type);free(data);}
    else if(u)web_page_navigate(p,u,(mods&WEB_MOD_CTRL)||button==1?"_blank":t&&*t?t:NULL,0,NULL);
    free(h);free(u);free(t);
}
static void activate(web_page_t *p,web_node_t *n,unsigned mods){ /* what the browser itself does after a click */
    web_node_t *label=NULL,*to;
    for(web_node_t *k=n;k;k=up(k)){
        if(web_is(k,LXB_TAG_LABEL))break;
        if((web_is(k,LXB_TAG_BUTTON)||web_is(k,LXB_TAG_INPUT))&&(web_has(k,"popovertarget")||web_has(k,"commandfor"))&&!web_field_disabled(k)&&web_top_invoke(p,k)&&!web_form_of(p,k))return;
        if(web_is(k,LXB_TAG_SUMMARY)&&web_is(k->parent,LXB_TAG_DETAILS)){toggle_details(p,k->parent);return;}
        int kind=web_field_kind(k);if(kind&&kind!=CONTROL_PROGRESS&&kind!=CONTROL_METER){web_control_activate(p,k);return;}
        if(web_is(k,LXB_TAG_INPUT)){web_control_activate(p,k);return;}
        if((k->local_name==LXB_TAG_A||web_is(k,LXB_TAG_AREA))&&web_has(k,"href")){follow(p,k,mods,0);return;}
    }
    if((to=label_target(p,n,&label))){web_click(p,to,1);if(web_focusable(p,to,0))web_page_focus(p,to,0);}
}
static int click_at(web_page_t *p,web_node_t *n,const web_input_event_t *e,int detail){
    /* A box is ticked before the event and goes back when a listener says no. */
    web_node_t *box=n;int kind=0;for(;box;box=up(box)){kind=web_field_kind(box);if(kind||web_is(box,LXB_TAG_A)||web_is(box,LXB_TAG_LABEL))break;}
    int ticks=box&&(kind==CONTROL_CHECKBOX||kind==CONTROL_RADIO)&&!web_field_disabled(box),was=0,mixed=0;web_node_t *other=NULL;
    if(box&&kind&&web_field_disabled(box))return 1;
    if(ticks){
        web_field_t *f=web_field(box);was=web_field_checked(box);if(f){mixed=f->mixed;f->mixed=0;}
        if(kind==CONTROL_RADIO){char *name=web_attr(box,"name");web_node_t *root=web_page_root(p),*form=web_form_of(p,box);if(name)for(web_node_t *r=root;r;r=web_next(r,root))if(r!=box&&web_attr_is(r,"type","radio")&&web_form_of(p,r)==form&&web_field_checked(r)){char *m=web_attr(r,"name");if(m&&!strcmp(m,name))other=r;free(m);}free(name);}
        web_field_check(p,box,kind==CONTROL_RADIO?1:!was);
    }
    int no=web_event_mouse(p,n,"click",e,detail,NULL);
    if(ticks){
        if(no){web_field_check(p,box,was);web_field_t *f=web_field(box);if(f)f->mixed=(uint8_t)mixed;if(other)web_field_check(p,other,1);}
        else if(web_field_checked(box)!=was||mixed){web_event(p,box,"input",WEB_EVENT_BUBBLES);web_event(p,box,"change",WEB_EVENT_BUBBLES);}
        return no;
    }
    if(!no)activate(p,n,e->mods);
    return no;
}
void web_click(web_page_t *p,web_node_t *n,int trusted){(void)trusted;web_input_event_t e={.x=0,.y=0};click_at(p,n,&e,0);}
static web_node_t *common(web_node_t *a,web_node_t *b){for(web_node_t *k=a;k;k=up(k))if(holds(k,b))return k;return NULL;}
static void menu(web_page_t *p,web_node_t *n,const web_input_event_t *e){
    web_request_t r={.kind=WEB_ASK_MENU,.x=e->x,.y=e->y};web_node_t *a=link_of(n);char *h=a?web_attr(a,"href"):NULL,*u=h?web_url_resolve(p->base,h):NULL,*t=web_selected_text(p);
    for(web_page_t *k=p;k->up;k=k->up){web_rect_t q;if(k->frame_node&&web_page_rect(k->up,k->frame_node,&q)){r.x+=(int)(q.x*k->scale);r.y+=(int)(q.y*k->scale);}}
    web_extra_t *x=web_is(n,LXB_TAG_IMG)?web_extra_of(n):NULL;r.url=u;r.value=x?x->picture_url:NULL;r.text=t;r.flag=web_field_editable(n);web_view_ask(p->view,&r,NULL,NULL);free(h);free(u);free(t);
}
void web_input_mouse(web_page_t *p,const web_input_event_t *event){
    struct web_input *i=p->input;web_input_event_t e=*event;float x,y;page_point(p,&e,&x,&y);i->mods=e.mods;i->moved=0;
    if(e.type==WEB_MOUSE_LEAVE){i->inside=0;if(i->captured)web_input_mouse(i->captured,&e);if(!i->buttons){over(p,NULL,&e);for(web_page_t *f=p->frames;f;f=f->next_frame)if(f->hover)web_input_mouse(f,&e);web_page_dirty(p,WEB_DIRTY_PAINT);}return;}
    if(!i->inside){i->inside=1;web_page_dirty(p,WEB_DIRTY_PAINT);}
    i->x=x;i->y=y;
    if(i->drag==DRAG_BAR){if(e.type==WEB_MOUSE_UP){i->drag=DRAG_NONE;i->buttons=0;web_page_dirty(p,WEB_DIRTY_PAINT);}else bar_drag(p,x,y);return;}
    web_hit_t h;web_node_t *n=hit(p,x,y,&h);if(!n)return;
    /* A page inside gets the event in its own coordinates, also while a button that went down there is held. */
    if(i->captured){web_node_t *f=i->captured->frame_node;web_input_event_t in=e;web_page_t *c=i->captured;if(e.type==WEB_MOUSE_UP)i->captured=NULL;if(f&&frame_at(p,f,x,y,&in)==c){web_input_mouse(c,&in);return;}}
    web_input_event_t in=e;web_page_t *frame=frame_at(p,n,x,y,&in);
    if(frame&&!i->buttons){over(p,n,&e);if(e.type==WEB_MOUSE_DOWN)i->captured=frame;web_input_mouse(frame,&in);if(frame->input->cursor!=i->cursor||strcmp(frame->input->link,i->link)){i->cursor=frame->input->cursor;memcpy(i->link,frame->input->link,sizeof(i->link));web_view_changed(p->view);}return;}
    for(web_page_t *f=p->frames;f;f=f->next_frame)if(f->hover){web_input_event_t out={.type=WEB_MOUSE_LEAVE};web_input_mouse(f,&out);}
    over(p,n,&e);
    if(e.type==WEB_MOUSE_MOVE){
        set_cursor(p,&h,n);p->buttons=(int)i->buttons;
        web_event_mouse(p,n,"pointermove",&e,0,NULL);web_event_mouse(p,n,"mousemove",&e,0,NULL);
        if(i->drag==DRAG_TEXT&&web_connected(p,i->pressed)){
            hit(p,x,y,&h); /* a script may have changed the boxes */
            web_point_t q=point_of(&h),a,b;
            if(y<0||y>p->height)web_page_scroll(p,p->scroll_x,p->scroll_y+(y<0?y:y-p->height)*0.3f);
            if(q.node&&i->origin_a.node){unit_at(p,q,i->unit,&a,&b);if(before(a,i->origin_a))select_to(p,i->origin_b,a);else select_to(p,i->origin_a,b);}
        }else if(i->drag==DRAG_FIELD||i->drag==DRAG_RANGE){const web_box_t *b=web_tree_box(p->tree,i->pressed);web_rect_t r;if(b&&web_page_rect(p,i->pressed,&r))web_field_mouse(p,i->pressed,b,x-r.x,y-r.y,1,1);}
        return;
    }
    unsigned bit=e.button==0?1u:e.button==1?4u:2u;
    if(e.type==WEB_MOUSE_DOWN){web_page_t *k=p;while(k->up)k=k->up;k->activated=1;
        if(e.button==0&&bar_press(p,n,x,y))return;
        double now=web_clock();i->clicks=now-i->clicked<450&&fabsf(x-i->click_x)<5&&fabsf(y-i->click_y)<5&&i->button==e.button?i->clicks%3+1:1;i->clicked=now;i->click_x=x;i->click_y=y;i->button=e.button;i->buttons|=bit;p->buttons=(int)i->buttons;
        p->active=n;i->pressed=n;if(p->hover_rules)web_page_dirty(p,WEB_DIRTY_MARKS);
        int behind=h.box&&h.box->pseudo==CSS_PE_BACKDROP;web_event_mouse(p,n,"pointerdown",&e,0,NULL);if(p->top_count){web_top_dismiss(p,n);if(behind&&p->script)web_event(p,n,"-backdrop",0);}
        int no=web_event_mouse(p,n,"mousedown",&e,i->clicks,NULL);if(!web_connected(p,n))return;
        if(!no){
            web_node_t *f=n,*label=NULL;web_page_update(p);while(f&&!web_focusable(p,f,0))f=up(f);
            if(!f&&(f=label_target(p,n,&label))){} /* the click gives it the focus */
            else web_page_focus(p,f,0);
            if(e.button==0){
                hit(p,x,y,&h); /* the boxes may be new ones now */
                int kind=web_field_kind(n);const web_box_t *b=web_tree_box(p->tree,n);web_rect_t r;
                if(kind&&b&&web_page_rect(p,n,&r)&&!web_field_disabled(n)){
                    if(web_field_editable(n)||kind==CONTROL_RANGE){web_field_mouse(p,n,b,x-r.x,y-r.y,(e.mods&WEB_MOD_SHIFT)!=0,i->clicks);i->drag=web_field_editable(n)?DRAG_FIELD:DRAG_RANGE;}
                    else if(kind==CONTROL_SELECT)web_control_activate(p,n);
                    else if(kind==CONTROL_DATE)web_date_mouse(p,n,b,x-r.x);
                }else if(web_is(n,LXB_TAG_OPTION)){web_node_t *s=n->parent;while(s&&!web_is(s,LXB_TAG_SELECT))s=s->parent;if(s&&!web_field_disabled(s)&&!web_has(n,"disabled"))web_select_choose(p,s,n,(e.mods&WEB_MOD_CTRL)!=0);}
                else if(selectable(n,&h)){
                    web_point_t q=point_of(&h);
                    if((e.mods&WEB_MOD_SHIFT)&&p->anchor.node&&q.node){i->origin_a=i->origin_b=p->anchor;i->unit=0;select_to(p,p->anchor,q);}
                    else{i->unit=i->clicks-1;unit_at(p,q,i->unit,&i->origin_a,&i->origin_b);select_to(p,i->origin_a,i->origin_b);}
                    i->drag=q.node?DRAG_TEXT:DRAG_NONE;
                }
            }
        }
        if(e.button==2&&!web_event_mouse(p,n,"contextmenu",&e,0,NULL))menu(p,n,&e);
        return;
    }
    i->buttons&=~bit;p->buttons=(int)i->buttons;int range=i->drag==DRAG_RANGE;if(e.button==0)i->drag=DRAG_NONE;
    web_node_t *pressed=i->pressed;i->pressed=NULL;p->active=NULL;if(p->hover_rules)web_page_dirty(p,WEB_DIRTY_MARKS);
    web_event_mouse(p,n,"pointerup",&e,0,NULL);web_event_mouse(p,n,"mouseup",&e,i->clicks,NULL);
    if(range&&pressed)web_event(p,pressed,"change",WEB_EVENT_BUBBLES);
    web_node_t *to=pressed&&web_connected(p,pressed)?common(n,pressed):NULL;if(!to)return;
    if(e.button==0){
        if(web_field_kind(to)==CONTROL_SELECT){web_event_mouse(p,to,"click",&e,i->clicks,NULL);return;}
        click_at(p,to,&e,i->clicks);if(i->clicks==2&&web_connected(p,to))web_event_mouse(p,to,"dblclick",&e,2,NULL);
    }
    else if(!web_event_mouse(p,to,"auxclick",&e,1,NULL)&&e.button==1){web_node_t *a=link_of(to);if(a)follow(p,a,e.mods,1);}
}
void web_input_wheel(web_page_t *p,const web_input_event_t *event){
    web_input_event_t e=*event;float x,y;page_point(p,&e,&x,&y);web_hit_t h;web_node_t *n=hit(p,x,y,&h);if(!n)return;
    web_input_event_t in=e;web_page_t *frame=frame_at(p,n,x,y,&in);if(frame&&(root_scrolls(frame,1)||root_scrolls(frame,0))){web_input_wheel(frame,&in);return;}
    if((e.mods&WEB_MOD_SHIFT)&&e.dx==0){e.dx=e.dy;e.dy=0;}
    if(web_event_mouse(p,n,"wheel",&e,0,NULL))return;
    for(int a=0;a<2;a++){
        float d=a?e.dy:e.dx;if(d==0)continue;
        int done=0;
        for(const web_node_t *k=n;k&&!done;k=up(k)){
            const web_box_t *b=web_tree_box(p->tree,k);if(!b||k==web_page_root(p)||!web_box_scrolls(b,a))continue;
            web_extra_t *q=web_extra((web_node_t *)(uintptr_t)k);if(!q)continue;
            float to[2]={a?q->scroll_x:q->scroll_x+d,a?q->scroll_y+d:q->scroll_y};web_snap(p,k,&to[0],&to[1],1);if(web_page_scroll_box(p,b,to[0],to[1])||web_snap_stays(p,k,a))done=1;
            if(web_is(k,LXB_TAG_TEXTAREA)&&!done)done=web_field_scroll(p,(web_node_t *)(uintptr_t)k,d);
        }
        if(!done){
            web_page_t *q=p;while(q->up&&!root_scrolls(q,a))q=q->up;
            if(root_scrolls(q,a)){float to[2]={a?q->scroll_x:q->scroll_x+d,a?q->scroll_y+d:q->scroll_y};web_snap(q,web_page_root(q),&to[0],&to[1],1);web_page_scroll(q,to[0],to[1]);}
        }
    }
    web_input_event_t m=*event;m.type=WEB_MOUSE_MOVE;if(!p->input->buttons)p->input->moved=1;
}
/* ---- keys ---- */
static web_page_t *focused_page(web_page_t *p){while(p->focus&&web_is(p->focus,LXB_TAG_IFRAME)&&web_extra_of(p->focus)&&web_extra_of(p->focus)->frame)p=web_extra_of(p->focus)->frame;return p;}
static int edits_page(const web_node_t *n){for(;n;n=up(n))if(web_has(n,"contenteditable"))return !web_attr_is(n,"contenteditable","false");return 0;}
void web_input_key(web_page_t *p,const web_input_event_t *e){
    p=focused_page(p);web_node_t *n=p->focus?p->focus:web_page_body(p);if(!n)n=web_page_root(p);if(!n)return;
    {web_page_t *k=p;while(k->up)k=k->up;k->activated=1;if(e->down&&!strcmp(e->key,"Escape")&&web_fullscreen_leave(k))return;}
    if(!e->down){web_event_key(p,n,"keyup",e);if(p->focus==n&&!strcmp(e->key," ")&&(web_is(n,LXB_TAG_BUTTON)||web_field_kind(n)==CONTROL_BUTTON||web_field_kind(n)==CONTROL_CHECKBOX||web_field_kind(n)==CONTROL_RADIO))web_click(p,n,1);return;}
    if(web_event_key(p,n,"keydown",e))return;
    int ctrl=(e->mods&(WEB_MOD_CTRL|WEB_MOD_META))!=0,shift=(e->mods&WEB_MOD_SHIFT)!=0;const char *k=e->key;
    if((e->text[0]&&!ctrl)||!strcmp(k,"Enter"))if(web_event_key(p,n,"keypress",e))return;
    if(p->focus!=n&&p->focus)n=p->focus;
    if(!strcmp(k,"Escape")&&web_top_dismiss(p,NULL))return;
    if(!strcmp(k,"Tab")&&!ctrl){next_focus(p,shift);return;}
    if(p->focus&&web_field_kind(n)&&web_field_key(p,n,e))return;
    if(p->focus&&edits_page(n)&&web_edit_key(p,n,e))return;
    if(ctrl&&(!strcasecmp(k,"a")||!strcmp(e->code,"KeyA"))){web_input_do(p,WEB_DO_SELECT_ALL);return;}
    if(!strcmp(k,"Enter")&&p->focus){if(web_is(n,LXB_TAG_A)||web_is(n,LXB_TAG_BUTTON)||web_is(n,LXB_TAG_SUMMARY)||web_field_kind(n)==CONTROL_BUTTON)web_click(p,n,1);return;}
    float line=40,page=p->height*0.9f,dx=0,dy=0;int ends=0;
    if(!strcmp(k,"ArrowDown"))dy=line;else if(!strcmp(k,"ArrowUp"))dy=-line;else if(!strcmp(k,"ArrowRight"))dx=line;else if(!strcmp(k,"ArrowLeft"))dx=-line;
    else if(!strcmp(k,"PageDown")||(!strcmp(k," ")&&!shift))dy=page;else if(!strcmp(k,"PageUp")||(!strcmp(k," ")&&shift))dy=-page;
    else if(!strcmp(k,"Home"))ends=-1;else if(!strcmp(k,"End"))ends=1;else return;
    if(ctrl||(e->mods&WEB_MOD_ALT))if(!ends)return;
    web_page_update(p);const web_box_t *b=p->tree?scroller(p,n,dx!=0?0:1):NULL;web_extra_t *x=b?web_extra((web_node_t *)(uintptr_t)b->node):NULL;
    if(b&&x){float to[2]={x->scroll_x+dx,ends<0?0:ends>0?1e9f:x->scroll_y+dy};web_snap(p,b->node,&to[0],&to[1],1);if(web_page_scroll_box(p,b,to[0],to[1]))return;}
    if(root_scrolls(p,dx!=0?0:1)){float to[2]={p->scroll_x+dx,ends<0?0:ends>0?1e9f:p->scroll_y+dy};web_snap(p,web_page_root(p),&to[0],&to[1],1);web_page_scroll(p,to[0],to[1]);}
}
void web_input_text(web_page_t *p,const char *text){
    p=focused_page(p);web_node_t *n=p->focus;if(!n)n=web_page_body(p);if(!n)return;
    if(web_event_named(p,n,"-paste",text,NULL,NULL))return;
    if(web_field_editable(n)){web_field_t *f=web_field(n);if(f&&!web_has(n,"readonly"))web_field_edit(p,n,f->anchor,f->caret,text,"insertFromPaste");}
    else if(edits_page(n))web_edit_text(p,n,text);
}
void web_input_do(web_page_t *p,int c){
    if(c==WEB_DO_PRINT){web_page_print(p);return;}
    if(c==WEB_DO_LEAVE_FULLSCREEN){web_fullscreen_leave(p);return;}
    p=focused_page(p);web_node_t *n=p->focus;int field=n&&web_field_editable(n);web_field_t *f=field?web_field(n):NULL;
    if(c==WEB_DO_SELECT_ALL){
        if(field){char *v=web_field_value(n);f->anchor=0;f->caret=(uint32_t)(v?strlen(v):0);free(v);web_page_dirty(p,WEB_DIRTY_PAINT);return;}
        web_node_t *b=web_page_body(p);if(b){uint32_t k=0;for(web_node_t *x=b->first_child;x;x=x->next)k++;select_to(p,(web_point_t){b,0},(web_point_t){b,k});}
        return;
    }
    if(c==WEB_DO_UNDO||c==WEB_DO_REDO){if(field)web_field_undo(p,n,c==WEB_DO_REDO);return;}
    if(web_event_named(p,n?n:web_page_body(p),c==WEB_DO_CUT?"-cut":"-copy",NULL,NULL,NULL))return;
    char *t=web_selected_text(p);if(!t)return;
    if(*t){web_request_t r={.kind=WEB_ASK_COPY,.text=t};web_view_ask(p->view,&r,NULL,NULL);if(c==WEB_DO_CUT&&field&&!web_has(n,"readonly"))web_field_edit(p,n,f->anchor,f->caret,"","deleteByCut");}
    free(t);
}
/* ---- find ---- */
static int same_letter(char a,char b,int exact){return exact?a==b:tolower((unsigned char)a)==tolower((unsigned char)b);}
static size_t found_length(const char *s,size_t n,const char *text,int exact){ /* 0: another text; soft hyphens and zero width spaces don't count */
    size_t i=0;if(!same_letter(s[0],*text,exact))return 0;
    while(*text){
        if(i+1<n&&s[i]=='\xc2'&&s[i+1]=='\xad'&&strncmp(text,"\u00ad",2)){i+=2;continue;}
        if(i+2<n&&!memcmp(s+i,"\u200b",3)&&strncmp(text,"\u200b",3)){i+=3;continue;}
        if(i>=n||!same_letter(s[i],*text,exact))return 0;
        i++;text++;
    }
    return i;
}
int web_page_find(web_page_t *p,const char *text,int how){
    int back=how&WEB_FIND_BACK;web_page_update(p);web_node_t *root=web_page_body(p);if(!root)return 0;
    if(!text||!*text){select_to(p,(web_point_t){0},(web_point_t){0});return 0;}
    web_point_t from=p->anchor.node&&web_connected(p,p->anchor.node)?p->anchor:(web_point_t){0},found={0},first={0},last={0};size_t size=0,first_size=0,last_size=0;
    for(web_node_t *k=root;k;k=web_next(k,root)){
        if(k->type!=LXB_DOM_NODE_TYPE_TEXT||!web_tree_box(p->tree,k))continue;
        const lexbor_str_t *s=&((lxb_dom_character_data_t *)k)->data;
        for(size_t i=0;i<s->length;i++){
            size_t n=found_length((const char *)s->data+i,s->length-i,text,how&WEB_FIND_EXACT);if(!n)continue;
            web_point_t q={k,(uint32_t)i};if(!first.node)first=q;
            if(from.node){if(!back&&!found.node&&before(from,q))found=q,size=n;if(back&&before(q,from))found=q,size=n;}
            if(q.node==first.node&&q.at==first.at)first_size=n;
            last=q;last_size=n;
        }
    }
    if(!found.node&&(!(how&WEB_FIND_ONCE)||!from.node)){found=back?last:first;size=back?last_size:first_size;}
    if(!found.node)return 0;
    select_to(p,found,(web_point_t){found.node,found.at+(uint32_t)size});web_page_reveal(p,found.node,2);return 1;
}
void web_page_state(web_page_t *p,web_state_t *o){
    struct web_input *i=p->input;snprintf(o->status,sizeof(o->status),"%.255s",i->link);o->cursor=(web_cursor_t)i->cursor;o->fullscreen=p->fullscreen!=NULL;web_page_t *f=focused_page(p);o->editing=f->focus&&(web_field_editable(f->focus)||edits_page(f->focus));
}
void web_input_again(web_page_t *p){ /* after scrolling or a new layout something else may be under the mouse */
    struct web_input *i=p->input;if(!i->moved||!i->inside||i->buttons)return;
    i->moved=0;web_hit_t h;web_node_t *n=hit(p,i->x,i->y,&h);web_input_event_t e={.type=WEB_MOUSE_MOVE,.x=(int)(i->x*p->scale),.y=(int)(i->y*p->scale),.mods=i->mods};if(n){over(p,n,&e);set_cursor(p,&h,n);}
    i->moved=0;
}
