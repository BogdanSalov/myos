/* Layers of a page: what is drawn over what, clips, scrolling, transforms,
 * groups with effects, and which box is under a point. Interface: paint.h. */
#include "paint.h"
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { SPACE_WINDOW, SPACE_PAGE, SPACE_SCROLL, SPACE_CLIP, SPACE_MOVE, SPACE_STICKY };
#define FAR 1e7f
/* ---- layers ---- */
typedef struct { web_layer_t *sc; web_space_node_t *flow,*absolute,*fixed; } around_t;
static web_space_node_t *space_new(web_scene_t *s,int kind,web_space_node_t *parent,const web_box_t *b){
    web_space_node_t *n=WEB_NEW(&s->arena,web_space_node_t);if(!n)return parent;
    n->kind=(uint8_t)kind;n->parent=parent;n->box=b;return n;
}
static int grouped(const css_style_t *s){return s->opacity<1||s->filter||s->blend||s->mask_image||s->clip_path||s->backdrop;}
static int keeps_depth(const css_style_t *s){return s->keep_3d&&!grouped(s)&&!s->isolation&&s->overflow_x==CSS_OVERFLOW_VISIBLE&&s->overflow_y==CSS_OVERFLOW_VISIBLE&&!(s->contain&1);}
static void around(double m[16],double x,double y,double z,const double k[16]){ /* m: times k around the point */
    double q[16];css_mat_one(q);q[12]=x;q[13]=y;q[14]=z;css_mat_mul(m,m,q);css_mat_mul(m,m,k);q[12]=-x;q[13]=-y;q[14]=-z;css_mat_mul(m,m,q);
}
static double minor3(const double *m){return m[0]*(m[4]*m[8]-m[5]*m[7])-m[1]*(m[3]*m[8]-m[5]*m[6])+m[2]*(m[3]*m[7]-m[4]*m[6]);}
static double determinant(const double *m){
    double d=0;for(int c=0;c<4;c++){double k[9];int n=0;for(int i=0;i<4;i++)if(i!=c)for(int r=1;r<4;r++)k[n++]=m[i*4+r];d+=(c&1?-1:1)*m[c*4]*minor3(k);}
    return d;
}
static web_space_node_t *space_move(web_scene_t *s,const web_box_t *b,web_space_node_t *n){ /* n: the one to fill again, NULL: a new one */
    const css_style_t *k=b->style;if(!n&&(n=space_new(s,SPACE_MOVE,b->space,b))==b->space)return n;
    double own[16],m[16];css_mat_one(own);css_mat_one(m);const css_transform_t *lists[4]={k->translate,k->rotate,k->scale,k->transform};for(int i=0;i<4;i++)css_transform_apply(own,lists[i],b->w,b->h);
    const web_box_t *up=b->parent;while(up&&!up->node&&!up->is_root)up=up->parent;
    if(up&&keeps_depth(up->style)&&up->space->kind==SPACE_MOVE&&up->space->box==up&&up->space->full&&b->space==up->inside){memcpy(m,up->space->full,sizeof(m));n->parent=up->space->parent;n->deep=1;}
    if(up&&up->style->perspective.t==CSS_LEN){
        double q[16],d=css_len(&up->style->perspective,0);css_mat_one(q);q[11]=-1/(d<1?1:d);const css_pos_list_t *o=up->style->perspective_origin;
        around(m,up->ax+(o?css_len(&o->x,up->w):up->w/2),up->ay+(o?css_len(&o->y,up->h):up->h/2),0,q);
    }
    around(m,b->ax+(k->origin_set?css_len(&k->origin_x,b->w):b->w/2),b->ay+(k->origin_set?css_len(&k->origin_y,b->h):b->h/2),k->origin_z,own);
    if(!n->full&&!(n->full=WEB_NEW_N(&s->arena,double,16)))return b->space;
    memcpy(n->full,m,sizeof(m));if(!css_mat_flat(m))n->deep=1;
    double h[9]={m[0],m[4],m[12],m[1],m[5],m[13],m[3],m[7],m[15]},flat=minor3(h);
    n->away=n->warp=0;if(k->backface&&flat*determinant(m)<0)n->away=1;
    if(fabs(h[6])<1e-12&&fabs(h[7])<1e-12&&h[8]>0){for(int i=0;i<6;i++)h[i]/=h[8];n->own=(web_matrix_t){h[0],h[3],h[1],h[4],h[2],h[5]};}
    else{n->warp=1;memcpy(n->plane,h,sizeof(h));}
    return n;
}
static int moved(const css_style_t *s){return s->transform||s->translate||s->rotate||s->scale;}
static void add_kid(web_scene_t *s,web_layer_t *up,web_layer_t *k){
    if(up->kid_count==up->kid_capacity){
        uint32_t c=up->kid_capacity?up->kid_capacity*2:4;web_layer_t **n=WEB_NEW_N(&s->arena,web_layer_t *,c);if(!n)return;
        if(up->kid_count)memcpy(n,up->kids,up->kid_count*sizeof(*n));
        up->kids=n;up->kid_capacity=c;
    }
    uint32_t i=up->kid_count++;while(i&&up->kids[i-1]->z>k->z){up->kids[i]=up->kids[i-1];i--;}
    up->kids[i]=k;if(k->box->style->blend)up->isolate=1;
}
static int clips(const web_scene_t *s,const web_box_t *b){
    const css_style_t *k=b->style;if(b->inner==BOX_INLINE||b->is_root||(k->overflow_x==CSS_OVERFLOW_VISIBLE&&k->overflow_y==CSS_OVERFLOW_VISIBLE&&!(k->contain&1)))return 0;
    if(b->inner==BOX_REPLACED&&!b->control)return 0;
    /* what html or body say is for the window */
    if(b->parent==s->tree->root)return 0;
    if(b->node&&b->node->local_name==LXB_TAG_BODY&&b->parent&&b->parent->parent==s->tree->root&&b->parent->style->overflow_x==CSS_OVERFLOW_VISIBLE&&b->parent->style->overflow_y==CSS_OVERFLOW_VISIBLE)return 0;
    return 1;
}
static void join(float a[4],const float b[4]){if(b[0]<a[0])a[0]=b[0];if(b[1]<a[1])a[1]=b[1];if(b[2]>a[2])a[2]=b[2];if(b[3]>a[3])a[3]=b[3];}
static void spread(float a[4],const css_style_t *s,float x,float y,float w,float h){ /* with shadows and the outline */
    float out=0,r[4]={x,y,x+w,y+h};
    if(s->outline_style>CSS_LINE_HIDDEN)out=s->outline_width+css_len(&(css_len_t){.px=s->outline_offset},0)+2;
    for(const css_shadow_t *k=s->box_shadow;k;k=k->next)if(!k->inset){float e=k->blur*1.5f+k->spread+1,q[4]={x+k->x-e,y+k->y-e,x+w+k->x+e,y+h+k->y+e};join(r,q);}
    if(out>0){float q[4]={x-out,y-out,x+w+out,y+h+out};join(r,q);}
    join(a,r);
}
static web_layer_t *inline_layer(const web_box_t *b){for(;b&&(b->inner==BOX_INLINE||b->inner==BOX_TEXT||b->inner==BOX_BREAK);b=b->parent)if(b->layer)return b->layer;return NULL;}
static void frag_ink(float ink[4],const web_box_t *c,const web_frag_t *f){
    if(f->type==FRAG_ATOM)return;
    float x=c->ax+f->x,y=c->ay+f->y,e=f->type==FRAG_TEXT?f->box->style->font_size*0.4f:0;const css_style_t *s=f->box->style;
    float r[4]={x-e,y-e,x+f->w+e+(f->ellipsis?s->font_size:0),y+f->h+e};
    if(f->type==FRAG_TEXT)for(const css_shadow_t *k=s->text_shadow;k;k=k->next){float q=k->blur*1.5f+1,t[4]={r[0]+k->x-q,r[1]+k->y-q,r[2]+k->x+q,r[3]+k->y+q};join(r,t);}
    else spread(r,s,x,y,f->w,f->h);
    join(ink,r);
}
static void prepare(web_scene_t *s,web_box_t *b,float px,float py,around_t a){
    const css_style_t *k=b->style;int text=b->inner==BOX_TEXT||b->inner==BOX_BREAK,line=b->inner==BOX_INLINE;
    b->order=s->next_order++;b->layer=NULL;b->layered=0;b->ax=px;b->ay=py;b->space=b->inside=a.flow;b->ink[0]=b->ink[1]=FAR;b->ink[2]=b->ink[3]=-FAR;
    if(text)return;
    if(!line){b->ax+=b->x;b->ay+=b->y;}
    if(k->outline_style>CSS_LINE_HIDDEN)s->outlines=1;
    if(k->filter||k->backdrop)s->filters=1;
    web_layer_t *l=NULL;around_t in=a;
    if(!b->is_root){
        int placed=k->position!=CSS_STATIC,item=b->parent&&(b->parent->inner==BOX_FLEX||b->parent->inner==BOX_GRID);
        const web_box_t *up=b->parent;while(up&&!up->node&&!up->is_root)up=up->parent;
        int among=!line&&up&&!up->is_root&&keeps_depth(up->style),mv=(moved(k)||k->backface||k->keep_3d)&&!line,group=grouped(k),top=mv||group||k->perspective.t==CSS_LEN||k->isolation||k->will_change||(k->contain&1)||k->position==CSS_FIXED||k->position==CSS_STICKY||((placed||item)&&k->z_set);
        if(k->position==CSS_ABSOLUTE)b->space=a.absolute;else if(k->position==CSS_FIXED)b->space=a.fixed;
        if(placed||top){
            l=WEB_NEW(&s->arena,web_layer_t);if(!l)return;
            l->box=b;l->up=a.sc;l->stacking=(uint8_t)top;l->effect=(uint8_t)group;l->z=b->top?INT_MAX-100000+(int)b->top:k->z_set&&(placed||item)?k->z_index:0;l->line=(uint8_t)line;l->apart=(uint8_t)(among&&mv);b->layer=l;add_kid(s,a.sc,l);
            if(top)in.sc=l;
            if(line)for(web_box_t *q=b->parent;q;q=q->parent)if(q->inner!=BOX_INLINE){q->layered=1;break;}
        }
        if(k->clip&&b->out&&!line){ /* the old property clip: rect(top,right,bottom,left) */
            web_space_node_t *n=space_new(s,SPACE_CLIP,b->space,b);const css_len_t *v=k->clip->v;
            if(n!=b->space){n->y0=v[0].t==CSS_AUTO?-FAR:b->ay+css_len(&v[0],0);n->x1=v[1].t==CSS_AUTO?FAR:b->ax+css_len(&v[1],0);n->y1=v[2].t==CSS_AUTO?FAR:b->ay+css_len(&v[2],0);n->x0=v[3].t==CSS_AUTO?-FAR:b->ax+css_len(&v[3],0);b->space=n;}
        }
        if(k->position==CSS_STICKY&&!line)b->space=space_new(s,SPACE_STICKY,b->space,b);
        if(mv)b->space=space_move(s,b,NULL);
        b->inside=b->space;
        if(clips(s,b)){
            web_space_node_t *n=space_new(s,SPACE_CLIP,b->space,b);float x=b->ax+b->border[3],y=b->ay+b->border[0],w=b->w-b->border[1]-b->border[3],h=b->h-b->border[0]-b->border[2];
            if(n!=b->space){
                int cx=k->overflow_x!=CSS_OVERFLOW_VISIBLE||(k->contain&1),cy=k->overflow_y!=CSS_OVERFLOW_VISIBLE||(k->contain&1);
                n->x0=cx?x:-FAR;n->x1=cx?x+w:FAR;n->y0=cy?y:-FAR;n->y1=cy?y+h:FAR;
                if(cx&&cy)for(int i=0;i<4;i++){
                    static const uint8_t ex[4]={3,1,1,3},ey[4]={0,0,2,2};float rx=css_len(&k->radius[i][0],b->w)-b->border[ex[i]],ry=css_len(&k->radius[i][1],b->h)-b->border[ey[i]];
                    if(rx>0&&ry>0){n->r[i*2]=rx;n->r[i*2+1]=ry;}
                }
                b->inside=n;
                if(k->overflow_x!=CSS_OVERFLOW_CLIP&&b->node&&(b->scroll_w>w+0.5f||b->scroll_h>h+0.5f))b->inside=space_new(s,SPACE_SCROLL,n,b);
            }
        }
        if(l)l->space=b->space;
        in.flow=b->inside;
        if(placed||mv||k->perspective.t==CSS_LEN||k->filter||k->backdrop||k->will_change||(k->contain&1))in.absolute=b->inside;
        if(mv||k->perspective.t==CSS_LEN||k->filter||k->backdrop||k->will_change||(k->contain&1))in.fixed=b->inside;
        if(!line)spread(b->ink,k,b->ax,b->ay,b->w,b->h);
        if(b->marker)b->ink[0]-=200;
    }
    float ink[4]={FAR,FAR,-FAR,-FAR};
    for(web_box_t *c=b->first;c;c=c->next){
        prepare(s,c,b->ax,b->ay,in);
        if(!c->layer&&(c->inner!=BOX_TEXT))join(ink,c->ink);
    }
    for(uint32_t i=0;i<b->frag_count;i++)if(!b->layered||!inline_layer(b->frags[i].box))frag_ink(ink,b,&b->frags[i]);
    if(b->inside!=b->space){const web_space_node_t *c=b->inside->kind==SPACE_CLIP?b->inside:b->inside->parent;float t[4]={max_f(ink[0],c->x0),max_f(ink[1],c->y0),min_f(ink[2],c->x1),min_f(ink[3],c->y1)};if(b->inside->kind==SPACE_SCROLL){t[0]=c->x0;t[1]=c->y0;t[2]=c->x1;t[3]=c->y1;}if(t[0]<t[2]&&t[1]<t[3])join(b->ink,t);}
    else join(b->ink,ink);
}
static const web_box_t *container_of(const web_box_t *b){while(b&&(b->inner==BOX_INLINE||b->inner==BOX_TEXT||b->inner==BOX_BREAK))b=b->parent;return b;}
static void measure(web_layer_t *l){ /* after all boxes: the ink of a layer with the layers in it */
    web_box_t *b=l->box;
    if(l->line){
        const web_box_t *c=container_of(b);l->ink[0]=l->ink[1]=FAR;l->ink[2]=l->ink[3]=-FAR;
        if(c)for(uint32_t i=0;i<c->frag_count;i++){const web_frag_t *f=&c->frags[i];if(inline_layer(f->type==FRAG_ATOM?f->box->parent:f->box)!=l)continue;frag_ink(l->ink,c,f);if(f->type==FRAG_ATOM&&!f->box->layer)join(l->ink,f->box->ink);}
    }else memcpy(l->ink,b->ink,sizeof(l->ink));
    for(uint32_t i=0;i<l->kid_count;i++){
        web_layer_t *k=l->kids[i];measure(k);
        if(k->space==l->space&&!k->open)join(l->ink,k->ink);else l->open=1;
    }
}
web_scene_t *web_scene_create(web_tree_t *t,const web_painter_t *p){
    web_scene_t *s=calloc(1,sizeof(*s));if(!s)return NULL;
    s->tree=t;s->painter=p;s->width=t->width;s->height=t->height;
    s->window=space_new(s,SPACE_WINDOW,NULL,NULL);s->page=space_new(s,SPACE_PAGE,s->window,NULL);s->root=WEB_NEW(&s->arena,web_layer_t);
    if(!s->root){web_scene_free(s);return NULL;}
    *s->root=(web_layer_t){.box=t->root,.space=s->page,.stacking=1};
    prepare(s,t->root,0,0,(around_t){s->root,s->page,s->page,s->window});t->root->layer=s->root;measure(s->root);
    /* The background of html, or of body, is the one of the page. */
    web_box_t *h=t->root->first;while(h&&!h->node)h=h->next;
    if(h&&!(h->style->bg_color>>24)&&!h->style->bg_image)for(web_box_t *b=h->first;b;b=b->next)if(b->node&&b->node->local_name==LXB_TAG_BODY){h=b;break;}
    s->canvas=h;return s;
}
void web_scene_free(web_scene_t *s){if(!s)return;web_arena_free(&s->arena);free(s);}
int web_box_scrolls(const web_box_t *b,int axis){
    int o=axis?b->style->overflow_y:b->style->overflow_x;if(o!=CSS_OVERFLOW_AUTO&&o!=CSS_OVERFLOW_SCROLL)return 0;
    return axis?b->scroll_h>b->h-b->border[0]-b->border[2]+0.5f:b->scroll_w>b->w-b->border[1]-b->border[3]+0.5f;
}
void web_scene_extent(const web_scene_t *s,float *w,float *h){*w=max_f(s->tree->root->scroll_w,s->width);*h=max_f(s->tree->root->scroll_h,s->height);}
/* ---- spaces ---- */
static void device_box(const web_matrix_t *m,const float r[4],float o[4]){
    o[0]=o[1]=INFINITY;o[2]=o[3]=-INFINITY;
    for(int i=0;i<4;i++){double x,y;web_matrix_point(m,r[i&1?2:0],r[i&2?3:1],&x,&y);if(x<o[0])o[0]=(float)x;if(x>o[2])o[2]=(float)x;if(y<o[1])o[1]=(float)y;if(y>o[3])o[3]=(float)y;}
    for(int i=0;i<4;i++)o[i]=o[i]<-FAR?-FAR:o[i]>FAR?FAR:o[i];
}
static void keep_mask(web_paint_t *p,uint8_t *m){if(!m)return;if(WEB_GROW(p->masks,p->mask_capacity,p->mask_count+1)){free(m);return;}p->masks[p->mask_count++]=m;}
static void scrolled(const web_paint_t *p,const web_space_node_t *n,float *x,float *y){*x=*y=0;if(n->kind==SPACE_PAGE){*x=p->v->scroll_x;*y=p->v->scroll_y;}else if(p->p->scroll)p->p->scroll(p->p->ctx,n->box->node,x,y);}
static void sticky(const web_paint_t *p,const web_space_node_t *n,float *dx,float *dy){
    const web_box_t *b=n->box,*c=b->parent;const css_style_t *k=b->style;const web_space_node_t *u=n->parent;
    while(u&&u->kind!=SPACE_SCROLL&&u->kind!=SPACE_PAGE&&u->kind!=SPACE_CLIP)u=u->parent;
    *dx=*dy=0;if(!u||!c)return;
    float sx=0,sy=0,x0,y0,x1,y1;
    if(u->kind==SPACE_CLIP){x0=u->x0;y0=u->y0;x1=u->x1;y1=u->y1;if(u->box&&u->box->style->overflow_x==CSS_OVERFLOW_CLIP)return;}
    else{scrolled(p,u,&sx,&sy);if(u->kind==SPACE_PAGE){x0=sx;y0=sy;x1=sx+p->s->width;y1=sy+p->s->height;}else{const web_space_node_t *q=u->parent;x0=q->x0+sx;y0=q->y0+sy;x1=q->x1+sx;y1=q->y1+sy;}}
    float top=c->ay+content_y(c),left=c->ax+content_x(c),bottom=c->ay+c->h-c->padding[2]-c->border[2],right=c->ax+c->w-c->padding[1]-c->border[1];
    if(c->is_root){bottom=max_f(c->h,c->scroll_h);right=max_f(c->w,c->scroll_w);}
#define STICK(d,lo,hi,a,size,m0,m1,from,to,c0,c1) do{ \
        if(hi.t!=CSS_AUTO){float w=(to)-css_len(&hi,(to)-(from))-((a)+(size));if(w<0)d=max_f(w,min_f(0,(c0)-((a)-(m0))));} \
        if(lo.t!=CSS_AUTO){float w=(from)+css_len(&lo,(to)-(from))-(a);if(w>d&&w>0)d=min_f(w,max_f(0,(c1)-((a)+(size)+(m1))));} \
    }while(0)
    STICK(*dy,k->inset[0],k->inset[2],b->ay,b->h,b->margin[0],b->margin[2],y0,y1,top,bottom);
    STICK(*dx,k->inset[3],k->inset[1],b->ax,b->w,b->margin[3],b->margin[1],x0,x1,left,right);
#undef STICK
}
static int straight(const web_matrix_t *m){return m->b==0&&m->c==0&&m->a>0&&fabs(m->a-m->d)<1e-9;}
static void evaluate(web_paint_t *p,web_space_node_t *n){
    if(n->serial==p->s->serial)return;
    n->serial=p->s->serial;
    if(!n->parent){n->m=(web_matrix_t){p->v->zoom,0,0,p->v->zoom,0,0};n->clip=p->base_clip;return;}
    evaluate(p,n->parent);n->m=n->parent->m;n->clip=n->parent->clip;float x,y;
    switch(n->kind){
    case SPACE_PAGE:case SPACE_SCROLL:scrolled(p,n,&x,&y);n->m=web_matrix_mul(n->m,(web_matrix_t){1,0,0,1,-x,-y});if(straight(&n->m)){n->m.e=rint(n->m.e*256)/256;n->m.f=rint(n->m.f*256)/256;}break;
    case SPACE_STICKY:sticky(p,n,&x,&y);n->m=web_matrix_mul(n->m,(web_matrix_t){1,0,0,1,x,y});break;
    case SPACE_MOVE:if(n->warp){n->m=(web_matrix_t){p->v->zoom,0,0,p->v->zoom,0,0};n->clip=(web_clip_t){-10000000,-10000000,10000000,10000000,NULL,0};}else n->m=web_matrix_mul(n->m,n->own);break;
    case SPACE_CLIP:{
        int round=0;for(int i=0;i<8;i++)if(n->r[i]>0)round=1;
        float in[4]={n->x0,n->y0,n->x1,n->y1},o[4];device_box(&n->m,in,o);
        if(straight(&n->m)){for(int i=0;i<4;i++)o[i]=floorf(o[i]+0.5f);}else{o[0]=floorf(o[0]);o[1]=floorf(o[1]);o[2]=ceilf(o[2]);o[3]=ceilf(o[3]);if(n->m.b!=0||n->m.c!=0)round=2;}
        n->clip=web_clip_rect(n->clip,(int)o[0],(int)o[1],(int)o[2],(int)o[3]);
        if(round&&!web_clip_empty(&n->clip)){
            web_path_t q={0};uint8_t *own;web_matrix_t one=WEB_IDENTITY;
            if(straight(&n->m)){float r[8];for(int i=0;i<8;i++)r[i]=n->r[i]*(float)n->m.a;web_path_round_rect(&q,o[0],o[1],o[2]-o[0],o[3]-o[1],r);}else{web_path_round_rect(&q,max_f(n->x0,-1e5f),max_f(n->y0,-1e5f),min_f(n->x1,1e5f)-max_f(n->x0,-1e5f),min_f(n->y1,1e5f)-max_f(n->y0,-1e5f),n->r);one=n->m;}
            n->clip=web_clip_path(n->clip,&q,&one,0,&own);keep_mask(p,own);web_path_free(&q);
        }
        break;
    }
    }
}
static void use(web_paint_t *p,web_space_node_t *n){evaluate(p,n);p->m=n->m;p->clip=n->clip;}
static int misses(const web_paint_t *p,const float ink[4]){ /* nothing of it can be seen */
    if(web_clip_empty(&p->clip))return 1;
    if(ink[0]>ink[2]||ink[1]>ink[3])return 1;
    float o[4];device_box(&p->m,ink,o);return o[2]<=(float)p->clip.x0||o[0]>=(float)p->clip.x1||o[3]<=(float)p->clip.y0||o[1]>=(float)p->clip.y1;
}
/* ---- drawing in order ---- */
static void draw_context(web_paint_t *,web_box_t *,web_layer_t *);
static void draw_layer(web_paint_t *,web_layer_t *);
static int shown(const web_box_t *b){return b->style->visibility==0;}
static int atomic(const web_box_t *p,const web_box_t *k){return p->inner==BOX_FLEX||p->inner==BOX_GRID||k->is_inline;} /* drawn in one go, over the backgrounds of blocks */
static void decorate(web_paint_t *p,web_box_t *b){
    use(p,b->space);if(!shown(b)||b->is_root||b==p->s->canvas)return;
    if(b->inner==BOX_CELL&&b->style->empty_cells&&!b->style->border_collapse&&!b->first)return;
    web_draw_box(p,b,b->ax,b->ay,b->w,b->h,1,1,NULL);
    const css_style_t *s=b->style;
    if(b->columns&&s->column_rule_style>CSS_LINE_HIDDEN&&s->column_rule_width>0){
        use(p,b->inside);web_brush_t c=web_brush_color(s->column_rule_color==CSS_CURRENT?s->color:s->column_rule_color);float w=s->column_rule_width;int dots=s->column_rule_style==CSS_LINE_DOTTED,dashes=dots||s->column_rule_style==CSS_LINE_DASHED;
        for(const web_columns_t *k=b->columns;k;k=k->next)for(int i=1;i<k->count;i++){
            float x=b->ax+k->x+(k->w+k->gap)*(float)i-k->gap/2-w/2,y=b->ay+k->y,step=dashes?w*(dots?2:5):k->h;
            web_path_t q={0};for(float at=0;at<k->h&&step>0;at+=step){float h=dashes?w*(dots?1:3):k->h;web_path_rect(&q,x,y+at,w,min_f(h,k->h-at));}
            web_fill_path(p->to,&p->clip,&q,&p->m,0,&c,WEB_OP_OVER);web_path_free(&q);
        }
    }
}
static void backgrounds(web_paint_t *p,web_box_t *b){
    for(web_box_t *k=b->first;k;k=k->next){
        if(k->layer||k->inner==BOX_TEXT||k->inner==BOX_INLINE||k->inner==BOX_BREAK||is_float(k)||atomic(b,k))continue;
        use(p,k->space);if(misses(p,k->ink))continue;
        decorate(p,k);if(k->inner!=BOX_FLEX&&k->inner!=BOX_GRID)backgrounds(p,k);
    }
}
static void floats(web_paint_t *p,web_box_t *b){
    for(web_box_t *k=b->first;k;k=k->next){
        if(k->layer&&k->inner!=BOX_INLINE)continue;
        if(k->inner==BOX_TEXT||k->inner==BOX_BREAK)continue;
        if(is_float(k)){draw_context(p,k,NULL);continue;}
        if(k->inner==BOX_INLINE){floats(p,k);continue;}
        if(atomic(b,k)||k->inner==BOX_FLEX||k->inner==BOX_GRID)continue;
        use(p,k->space);if(!misses(p,k->ink))floats(p,k);
    }
}
static void lines(web_paint_t *p,web_box_t *b,const web_layer_t *l){
    for(uint32_t i=0;i<b->line_count;i++){
        const web_line_box_t *n=&b->lines[i];if(n->hidden)continue;
        for(uint32_t q=n->frag;q<n->frag+n->count&&q<b->frag_count;q++){
            const web_frag_t *f=&b->frags[q];
            if(b->layered&&inline_layer(f->type==FRAG_ATOM?f->box->parent:f->box)!=l)continue;
            if(f->type==FRAG_ATOM){if(!f->box->layer&&f->ellipsis!=2)draw_context(p,f->box,NULL);continue;}
            if(f->ellipsis==2||!shown(f->box))continue;
            use(p,b->inside);float x=b->ax+f->x,y=b->ay+f->y,ink[4]={FAR,FAR,-FAR,-FAR};frag_ink(ink,b,f);if(misses(p,ink))continue;
            if(f->type==FRAG_BOX)web_draw_box(p,f->box,x,y,f->w,f->h,f->first,f->last,NULL);else web_draw_text(p,f->box,f,x,y);
        }
    }
}
static int by_order(const void *a,const void *b){const web_box_t *p=*(web_box_t *const *)a,*q=*(web_box_t *const *)b;if(p->style->order!=q->style->order)return p->style->order<q->style->order?-1:1;return p->order<q->order?-1:p->order>q->order;}
static void contents(web_paint_t *p,web_box_t *b){
    if(shown(b)){
        if(b->inner==BOX_REPLACED){use(p,b->space);if(b->control)web_draw_control(p,b);else web_draw_picture(p,b);if(!b->first)return;}
        if(b->control){use(p,b->space);web_draw_control(p,b);}
        if(b->marker){use(p,b->space);web_draw_marker(p,b);}
    }
    if(b->frag_count){lines(p,b,NULL);if(b->lines_only)return;}
    int items=b->inner==BOX_FLEX||b->inner==BOX_GRID;
    if(items){ /* in their own order when they have one */
        unsigned n=0,mixed=0;for(const web_box_t *k=b->first;k;k=k->next){n++;if(k->style->order)mixed=1;}
        web_box_t **v=mixed?malloc(n*sizeof(*v)):NULL;
        if(v){n=0;for(web_box_t *k=b->first;k;k=k->next)v[n++]=k;qsort(v,n,sizeof(*v),by_order);for(unsigned i=0;i<n;i++)if(!v[i]->layer)draw_context(p,v[i],NULL);free(v);return;}
    }
    for(web_box_t *k=b->first;k;k=k->next){
        if(k->layer||is_float(k)||k->inner==BOX_TEXT||k->inner==BOX_INLINE||k->inner==BOX_BREAK)continue;
        if(items){draw_context(p,k,NULL);continue;}
        if(k->is_inline)continue;
        use(p,k->space);if(!misses(p,k->ink))contents(p,k);
    }
}
static void outlines(web_paint_t *p,web_box_t *b){
    if(b->style->outline_style>CSS_LINE_HIDDEN&&shown(b)&&b->inner!=BOX_INLINE){use(p,b->space);web_draw_outline(p,b->style,b->ax,b->ay,b->w,b->h);}
    for(uint32_t i=0;i<b->frag_count;i++){const web_frag_t *f=&b->frags[i];if(f->type==FRAG_BOX&&f->box->style->outline_style>CSS_LINE_HIDDEN&&shown(f->box)){use(p,b->inside);web_draw_outline(p,f->box->style,b->ax+f->x,b->ay+f->y,f->w,f->h);}}
    for(web_box_t *k=b->first;k;k=k->next)if(!k->layer&&k->inner!=BOX_TEXT&&k->inner!=BOX_INLINE&&!atomic(b,k)&&!is_float(k))outlines(p,k);
}
uint32_t web_scrollbar_color(const css_style_t *s,int track,uint32_t otherwise){ /* not parsed before, few have any */
    if(!s->scrollbar_color)return otherwise;
    css_cur_t c={s->scrollbar_color,s->scrollbar_color+strlen(s->scrollbar_color)};css_env_t e={.em=16,.rem=16,.current=s->color};css_color_t a,b;int now;
    return css_read_color(&c,&e,&a,&now)&&css_read_color(&c,&e,&b,&now)?track?b:a:otherwise;
}
static void scrollbars(web_paint_t *p,const web_box_t *b){ /* thin ones over the content */
    if(b->inside->kind!=SPACE_SCROLL||b->style->scrollbar_width==2)return;
    float x,y;scrolled(p,b->inside,&x,&y);use(p,b->inside->parent);
    for(int i=0;i<2;i++){
        if(!web_box_scrolls(b,i))continue;
        float view=i?b->h-b->border[0]-b->border[2]:b->w-b->border[1]-b->border[3],all=i?b->scroll_h:b->scroll_w,size=max_f(view*view/all,24),at=all>view?(i?y:x)/(all-view)*(view-size-4)+2:2;
        float left=b->ax+b->border[3]+(i?b->w-b->border[1]-b->border[3]-8:at),top=b->ay+b->border[0]+(i?at:b->h-b->border[0]-b->border[2]-8);
        web_path_t q={0};float r[8]={3,3,3,3,3,3,3,3};web_path_round_rect(&q,left,top,i?6:size,i?size:6,r);web_brush_t c=web_brush_color(web_scrollbar_color(b->style,0,0x80808080));web_fill_path(p->to,&p->clip,&q,&p->m,0,&c,WEB_OP_OVER);web_path_free(&q);
    }
}
static void kids(web_paint_t *p,web_layer_t *l,int below){for(uint32_t i=0;i<l->kid_count;i++)if((l->kids[i]->z<0)==below&&!l->kids[i]->apart)draw_layer(p,l->kids[i]);}
/* A box with all it holds: a layer, a float, an inline-block, an item of a flex or grid box. */
static void draw_context(web_paint_t *p,web_box_t *b,web_layer_t *l){
    if(l&&l->line){
        kids(p,l,1);web_box_t *c=(web_box_t *)(uintptr_t)container_of(b);if(c)lines(p,c,l);
        kids(p,l,0);return;
    }
    use(p,b->space);int seen=!misses(p,b->ink);if(!seen&&!(l&&l->kid_count))return;
    if(seen)decorate(p,b);
    if(l)kids(p,l,1);
    if(seen){if(b->inner!=BOX_FLEX&&b->inner!=BOX_GRID){backgrounds(p,b);floats(p,b);}contents(p,b);}
    if(l)kids(p,l,0);
    if(seen){scrollbars(p,b);if(p->s->outlines)outlines(p,b);}
}
/* ---- groups ---- */
void web_matrix_saturate(float m[20],float s){const float q[15]={0.213f+0.787f*s,0.715f-0.715f*s,0.072f-0.072f*s,0,0,0.213f-0.213f*s,0.715f+0.285f*s,0.072f-0.072f*s,0,0,0.213f-0.213f*s,0.715f-0.715f*s,0.072f+0.928f*s,0,0};memcpy(m,q,sizeof(q));}
void web_matrix_hue(float m[20],float v){
    float a=v*3.14159265f/180,c=cosf(a),n=sinf(a);
    const float q[15]={0.213f+c*0.787f-n*0.213f,0.715f-c*0.715f-n*0.715f,0.072f-c*0.072f+n*0.928f,0,0,0.213f-c*0.213f+n*0.143f,0.715f+c*0.285f+n*0.140f,0.072f-c*0.072f-n*0.283f,0,0,0.213f-c*0.213f-n*0.787f,0.715f-c*0.715f+n*0.715f,0.072f+c*0.928f+n*0.072f,0,0};memcpy(m,q,sizeof(q));
}
void web_filter(web_surface_t *s,const css_filter_t *f,float k){
    for(;f;f=f->next){
        if(f->fn==CSS_F_BLUR){web_blur(s,f->v*k,f->v*k);continue;}
        if(f->fn==CSS_F_SHADOW){
            web_surface_t t;if(!web_surface_init(&t,s->width,s->height))return;
            t.x=s->x;t.y=s->y;uint32_t c=web_premultiply(f->shadow.color);int dx=(int)lrintf(f->shadow.x*k),dy=(int)lrintf(f->shadow.y*k);
            web_surface_t full=*s;web_fill_surface(&t,NULL,s->x+dx,s->y+dy,&full,1,WEB_OP_OVER);
            for(size_t i=0,n=(size_t)t.width*(size_t)t.height;i<n;i++){uint32_t a=t.px[i]>>24;if(!a)continue;uint32_t o=0;for(int q=0;q<32;q+=8)o|=(((c>>q)&255)*a+127)/255<<q;t.px[i]=o;}
            web_blur(&t,f->shadow.blur*k,f->shadow.blur*k); /* unlike box-shadow, the length is sigma itself */web_fill_surface(&t,NULL,s->x,s->y,s,1,WEB_OP_OVER);
            memcpy(s->px,t.px,(size_t)t.width*(size_t)t.height*4);web_surface_free(&t);continue;
        }
        float v=f->v,m[20]={1,0,0,0,0, 0,1,0,0,0, 0,0,1,0,0, 0,0,0,1,0};
        switch(f->fn){
        case CSS_F_BRIGHTNESS:m[0]=m[6]=m[12]=v;break;
        case CSS_F_CONTRAST:m[0]=m[6]=m[12]=v;m[4]=m[9]=m[14]=0.5f-v/2;break;
        case CSS_F_OPACITY:m[18]=v>1?1:v;break;
        case CSS_F_INVERT:v=v>1?1:v;m[0]=m[6]=m[12]=1-2*v;m[4]=m[9]=m[14]=v;break;
        case CSS_F_GRAYSCALE:web_matrix_saturate(m,1-(v>1?1:v));break;
        case CSS_F_SATURATE:web_matrix_saturate(m,v);break;
        case CSS_F_SEPIA:{float i=1-(v>1?1:v),q[20]={0.393f+0.607f*i,0.769f-0.769f*i,0.189f-0.189f*i,0,0,0.349f-0.349f*i,0.686f+0.314f*i,0.168f-0.168f*i,0,0,0.272f-0.272f*i,0.534f-0.534f*i,0.131f+0.869f*i,0,0,0,0,0,1,0};memcpy(m,q,sizeof(m));break;}
        case CSS_F_HUE:web_matrix_hue(m,v);break;
        default:continue;
        }
        web_color_matrix(s,m);
    }
}
static float reach(const css_filter_t *f,float k){float r=0;for(;f;f=f->next){if(f->fn==CSS_F_BLUR)r+=f->v*3;else if(f->fn==CSS_F_SHADOW)r+=f->shadow.blur*3+max_f(fabsf(f->shadow.x),fabsf(f->shadow.y));}return r*k;}
static void clip_shape(const web_box_t *b,float x,float y,float w,float h,web_path_t *o,int *even){
    const css_clip_t *c=b->style->clip_path;*even=0;
    if(c->type==7){web_svg_clip_path(b->svg_clip,x,y,w,h,o,even);return;}
    for(int i=c->box?c->box:CSS_BOX_BORDER;i!=CSS_BOX_BORDER;i--){ /* inwards, or out to the margins */
        const float *e=i==CSS_BOX_MARGIN?b->margin:i==CSS_BOX_PADDING?b->border:b->padding;float k=i==CSS_BOX_MARGIN?-1:1;
        x+=e[3]*k;y+=e[0]*k;w-=(e[1]+e[3])*k;h-=(e[0]+e[2])*k;if(i==CSS_BOX_MARGIN)break;
    }
    switch(c->type){
    case 1:{float t=css_len(&c->v[0],h),r=css_len(&c->v[1],w),b=css_len(&c->v[2],h),l=css_len(&c->v[3],w),q[8];for(int i=0;i<8;i++)q[i]=c->round?css_len(&c->v[4+i/2],i&1?h:w):0;if(w-l-r>0&&h-t-b>0)web_path_round_rect(o,x+l,y+t,w-l-r,h-t-b,q);break;}
    case 2:case 3:{
        float cx=css_len(&c->v[2],w),cy=css_len(&c->v[3],h),rx,ry;
        if(c->type==2){rx=ry=c->v[0].t==CSS_AUTO?min_f(min_f(cx,w-cx),min_f(cy,h-cy)):css_len(&c->v[0],hypotf(w,h)/1.41421356f);}
        else{rx=c->v[0].t==CSS_AUTO?min_f(cx,w-cx):css_len(&c->v[0],w);ry=c->v[1].t==CSS_AUTO?min_f(cy,h-cy):css_len(&c->v[1],h);}
        if(rx>0&&ry>0)web_path_arc(o,x+cx,y+cy,rx,ry,0,0,6.2831853f,0);
        web_path_close(o);break;
    }
    case 4:for(unsigned i=0;i<c->count;i++){float a=x+css_len(&c->points[i*2],w),b=y+css_len(&c->points[i*2+1],h);if(i)web_path_line(o,a,b);else web_path_move(o,a,b);}web_path_close(o);break;
    case 6:{web_path_t p={0};web_path_parse(&p,c->text,strlen(c->text));web_path_add(o,&p,&(web_matrix_t){1,0,0,1,x,y});web_path_free(&p);break;}
    case 0:web_path_rect(o,x,y,w,h);break;
    default:break;
    }
}
static void place_of(const web_layer_t *l,float *x,float *y,float *w,float *h){const web_box_t *b=l->box;*x=b->ax;*y=b->ay;*w=b->w;*h=b->h;if(l->line){*x=l->ink[0];*y=l->ink[1];*w=l->ink[2]-l->ink[0];*h=l->ink[3]-l->ink[1];}}
static void draw_group(web_paint_t *p,web_layer_t *l,const css_style_t *k){
    use(p,l->space);web_clip_t clip=p->clip;web_matrix_t m=p->m;if(web_clip_empty(&clip))return;
    float scale=(float)web_matrix_scale(&m),far=reach(k->filter,scale),bx,by,bw,bh;place_of(l,&bx,&by,&bw,&bh);
    if(l->box->svg_filter){float box[4]={bx,by,bx+bw,by+bh};web_clip_t c=clip;if(!web_svg_filter_region(l->box->svg_filter,box,&m,&c))return;far+=(float)(clip.x0-c.x0>c.x1-clip.x1?clip.x0-c.x0:c.x1-clip.x1);if(far<0)far=0;far=max_f(far,(bw>bh?bw:bh)*scale*0.2f);}
    float o[4]={(float)clip.x0-far,(float)clip.y0-far,(float)clip.x1+far,(float)clip.y1+far};
    if(!l->open){float q[4];device_box(&m,l->ink,q);o[0]=max_f(o[0],q[0]-far);o[1]=max_f(o[1],q[1]-far);o[2]=min_f(o[2],q[2]+far);o[3]=min_f(o[3],q[3]+far);}
    int x0=(int)floorf(o[0]),y0=(int)floorf(o[1]),x1=(int)ceilf(o[2]),y1=(int)ceilf(o[3]);if(x1<=x0||y1<=y0)return;
    if(k->backdrop){
        float q[4]={bx,by,bx+bw,by+bh},d[4];device_box(&m,q,d);float more=reach(k->backdrop,scale);web_clip_t c=web_clip_rect(clip,(int)floorf(d[0]),(int)floorf(d[1]),(int)ceilf(d[2]),(int)ceilf(d[3]));
        web_surface_t t;int ax=c.x0-(int)more,ay=c.y0-(int)more;if(!web_clip_empty(&c)&&web_surface_init(&t,c.x1-c.x0+2*(int)more,c.y1-c.y0+2*(int)more)){
            t.x=ax;t.y=ay;
            for(int y=0;y<t.height;y++)for(int x=0;x<t.width;x++){int sx=ax+x-p->to->x,sy=ay+y-p->to->y;sx=sx<0?0:sx>=p->to->width?p->to->width-1:sx;sy=sy<0?0:sy>=p->to->height?p->to->height-1:sy;t.px[(size_t)y*(size_t)t.stride+x]=p->to->px[(size_t)sy*(size_t)p->to->stride+sx];}
            web_filter(&t,k->backdrop,scale);
            web_frame_t f=web_frame_of(p);web_round_t r=web_round_of(&f,p,k,bx,by,bw,bh,1,1);web_path_t path={0};web_path_round_rect(&path,r.x,r.y,r.w,r.h,r.r);uint8_t *own;c=web_clip_path(c,&path,&f.m,0,&own);
            web_fill_surface(p->to,&c,ax,ay,&t,k->opacity,WEB_OP_OVER);free(own);web_path_free(&path);web_surface_free(&t);
        }
    }
    web_surface_t s;if(!web_surface_init(&s,x1-x0,y1-y0))return;
    s.x=x0;s.y=y0;web_paint_t outer=*p;p->to=&s;
    if(k->filter){ /* the blur needs what the clips around would hide */
        p->base=l->space;p->base_clip=(web_clip_t){x0,y0,x1,y1,NULL,0};p->s->serial++;l->space->serial=p->s->serial;l->space->m=m;l->space->clip=p->base_clip;
    }
    draw_context(p,l->box,l);
    if(k->filter){
        p->base=outer.base;p->base_clip=outer.base_clip;p->s->serial++;
        if(p->base){p->base->serial=p->s->serial;p->base->clip=p->base_clip;}
        if(l->box->svg_filter){float box[4]={bx,by,bx+bw,by+bh};web_svg_filter_apply(l->box->svg_filter,&s,&m,box);}
        web_filter(&s,k->filter,scale);
    }
    p->to=outer.to;web_clip_t c=k->filter?clip:(web_clip_t){x0,y0,x1,y1,NULL,0};uint8_t *own=NULL;
    c=web_clip_rect(c,p->to->x,p->to->y,p->to->x+p->to->width,p->to->y+p->to->height);
    if(k->clip_path){web_path_t path={0};int even;clip_shape(l->box,bx,by,bw,bh,&path,&even);c=web_clip_path(c,&path,&m,even,&own);web_path_free(&path);}
    if(k->mask_image){
        web_surface_t t;if(web_surface_init(&t,s.width,s.height)){
            t.x=x0;t.y=y0;css_style_t q=*k;q.bg_color=0;q.bg_image=k->mask_image;q.bg_size=k->mask_size;q.bg_position=k->mask_position;q.bg_repeat=k->mask_repeat;q.bg_attachment=NULL;
            static const css_kw_list_t whole={0};static const css_kw_list_t from={.a=CSS_BGORIGIN_BORDER};q.bg_clip=&whole;q.bg_origin=&from;
            p->to=&t;p->m=m;p->clip=(web_clip_t){x0,y0,x1,y1,NULL,0};web_frame_t f=web_frame_of(p);float zero[4]={0};web_round_t r=web_round_of(&f,p,k,bx,by,bw,bh,1,1);
            web_draw_background(p,l->box,&q,&r,&f,zero,zero,NULL,0);p->to=outer.to;web_fill_surface(&s,NULL,x0,y0,&t,1,WEB_OP_DEST_IN);web_surface_free(&t);
        }
    }
    web_fill_surface(p->to,&c,x0,y0,&s,k->opacity,k->blend);free(own);web_surface_free(&s);
}
static void draw_flat(web_paint_t *p,web_layer_t *l){
    const css_style_t *k=l->box->style;static const css_style_t plain={.opacity=1};
    if(l->effect){if(k->opacity<=0)return;draw_group(p,l,k);}
    else if(l->isolate&&l->stacking)draw_group(p,l,&plain);
    else draw_context(p,l->box,l);
}
/* ---- depth ---- */
/* From pixels of the plane, q of them in one CSS pixel, to pixels of what is around; the other way with `back`. */
static int plane_of(web_paint_t *p,web_space_node_t *n,double q,double to[9],double back[9]){
    evaluate(p,n->parent);web_matrix_t m=n->parent->m;const double *h=n->plane;double a[9];
    for(int c=0;c<3;c++){a[c]=m.a*h[c]+m.c*h[3+c]+m.e*h[6+c];a[3+c]=m.b*h[c]+m.d*h[3+c]+m.f*h[6+c];a[6+c]=h[6+c];}
    for(int r=0;r<3;r++){a[r*3]/=q;a[r*3+1]/=q;}
    memcpy(to,a,sizeof(a));double d=minor3(a);if(fabs(d)<1e-14)return 0;
    if(back){back[0]=(a[4]*a[8]-a[5]*a[7])/d;back[1]=(a[2]*a[7]-a[1]*a[8])/d;back[2]=(a[1]*a[5]-a[2]*a[4])/d;back[3]=(a[5]*a[6]-a[3]*a[8])/d;back[4]=(a[0]*a[8]-a[2]*a[6])/d;back[5]=(a[2]*a[3]-a[0]*a[5])/d;back[6]=(a[3]*a[7]-a[4]*a[6])/d;back[7]=(a[1]*a[6]-a[0]*a[7])/d;back[8]=(a[0]*a[4]-a[1]*a[3])/d;}
    return 1;
}
static int project(const double h[9],double x,double y,double *u,double *v){double w=h[6]*x+h[7]*y+h[8];if(w<1e-6)return 0;*u=(h[0]*x+h[1]*y+h[2])/w;*v=(h[3]*x+h[4]*y+h[5])/w;return 1;}
static int projected(const double h[9],const float r[4],float o[4]){ /* around a rectangle of the plane; what is behind the eye is cut off */
    double v[4][3];int any=0;o[0]=o[1]=INFINITY;o[2]=o[3]=-INFINITY;
    for(int i=0;i<4;i++){double x=r[i==1||i==2?2:0],y=r[i>1?3:1];for(int k=0;k<3;k++)v[i][k]=h[k*3]*x+h[k*3+1]*y+h[k*3+2];}
    for(int i=0;i<4;i++){
        const double *a=v[i],*b=v[(i+1)&3];double c[3];const double near=1e-3;
        for(int side=0;side<2;side++){
            if(side){if((a[2]>=near)==(b[2]>=near))break;double t=(near-a[2])/(b[2]-a[2]);for(int k=0;k<3;k++)c[k]=a[k]+(b[k]-a[k])*t;}
            else{if(a[2]<near)continue;memcpy(c,a,sizeof(c));}
            float x=(float)fmax(-FAR,fmin(FAR,c[0]/c[2])),y=(float)fmax(-FAR,fmin(FAR,c[1]/c[2]));any=1;
            if(x<o[0])o[0]=x;
            if(y<o[1])o[1]=y;
            if(x>o[2])o[2]=x;
            if(y>o[3])o[3]=y;
        }
    }
    return any;
}
static void reach_of(web_paint_t *p,web_layer_t *l,float o[4]){ /* all that is drawn of a layer, in pixels of its plane */
    use(p,l->space);
    if(l->ink[0]<l->ink[2]){float q[4];device_box(&p->m,l->ink,q);q[0]=max_f(q[0],(float)p->clip.x0);q[1]=max_f(q[1],(float)p->clip.y0);q[2]=min_f(q[2],(float)p->clip.x1);q[3]=min_f(q[3],(float)p->clip.y1);if(q[0]<q[2]&&q[1]<q[3])join(o,q);}
    if(l->open)for(uint32_t i=0;i<l->kid_count;i++){
        web_layer_t *k=l->kids[i];if(k->apart)continue;
        if(!k->space->warp){reach_of(p,k,o);continue;}
        float in[4]={INFINITY,INFINITY,-INFINITY,-INFINITY},q[4];double h[9];reach_of(p,k,in);if(in[0]<in[2]&&plane_of(p,k->space,p->v->zoom,h,NULL)&&projected(h,in,q))join(o,q);
    }
}
static uint32_t between(uint32_t a,uint32_t b,uint32_t t){ /* t: 0..256 */
    uint32_t x=(((a&0xff00ff)*(256-t)+(b&0xff00ff)*t)>>8)&0xff00ff,y=((a>>8&0xff00ff)*(256-t)+(b>>8&0xff00ff)*t)&0xff00ff00;return x|y;
}
static void draw_plane(web_paint_t *p,web_layer_t *l){ /* as a picture that is put where the eye sees it */
    web_space_node_t *n=l->space;double h[9],back[9];float in[4]={INFINITY,INFINITY,-INFINITY,-INFINITY},o[4];double zoom=p->v->zoom,q=zoom;
    if(!plane_of(p,n,zoom,h,back))return;
    use(p,n->parent);web_clip_t clip=web_clip_rect(p->clip,p->to->x,p->to->y,p->to->x+p->to->width,p->to->y+p->to->height);if(web_clip_empty(&clip))return;
    reach_of(p,l,in);if(in[0]>=in[2])return;
    for(int i=0;i<4;i++)in[i]+=i<2?-1:1;
    if(!projected(h,in,o))return;
    clip=web_clip_rect(clip,(int)floorf(o[0]),(int)floorf(o[1]),(int)ceilf(o[2])+1,(int)ceilf(o[3])+1);if(web_clip_empty(&clip))return;
    { /* only the part that is seen, as fine as it is seen */
        float r[4]={(float)clip.x0-1,(float)clip.y0-1,(float)clip.x1+1,(float)clip.y1+1},s[4]={INFINITY,INFINITY,-INFINITY,-INFINITY};int all=1;double area=0;
        for(int i=0;i<4;i++){double u,v;if(!project(back,r[i&1?2:0],r[i&2?3:1],&u,&v)){all=0;break;}float k[4]={(float)u,(float)v,(float)u,(float)v};join(s,k);}
        if(all){for(int i=0;i<2;i++){in[i]=max_f(in[i],s[i]-2);in[i+2]=min_f(in[i+2],s[i+2]+2);}if(in[0]>=in[2]||in[1]>=in[3])return;}
        for(int i=0;i<5;i++){double x=i==4?(in[0]+in[2])/2:in[i&1?2:0],y=i==4?(in[1]+in[3])/2:in[i&2?3:1],u,v,a,b,c,d;if(project(h,x,y,&u,&v)&&project(h,x+1,y,&a,&b)&&project(h,x,y+1,&c,&d))area=fmax(area,fmax(hypot(a-u,b-v),hypot(c-u,d-v)));}
        double k=area<=0?1:area<0.25?0.25:area<0.6?0.5:area<1.3?1:2,w=(in[2]-in[0])*k,t=(in[3]-in[1])*k;if(w>6000)k*=6000/w;
        if(t>6000)k*=6000/t;
        q=zoom*k;for(int i=0;i<4;i++)in[i]*=(float)k;
    }
    int x0=(int)floorf(in[0]),y0=(int)floorf(in[1]),x1=(int)ceilf(in[2]),y1=(int)ceilf(in[3]);web_surface_t s,t;if(x1<=x0||y1<=y0||!plane_of(p,n,q,h,back)||!web_surface_init(&s,x1-x0,y1-y0))return;
    s.x=x0;s.y=y0;web_paint_t outer=*p;p->to=&s;p->base=n;p->base_clip=(web_clip_t){x0,y0,x1,y1,NULL,0};p->s->serial++;n->serial=p->s->serial;n->m=(web_matrix_t){q,0,0,q,0,0};n->clip=p->base_clip;
    draw_flat(p,l);
    p->to=outer.to;p->base=outer.base;p->base_clip=outer.base_clip;p->s->serial++;if(p->base){p->base->serial=p->s->serial;p->base->clip=p->base_clip;}
    if(web_surface_init(&t,clip.x1-clip.x0,clip.y1-clip.y0)){
        t.x=clip.x0;t.y=clip.y0;
        for(int y=0;y<t.height;y++){
            uint32_t *row=t.px+(size_t)y*(size_t)t.stride;double fy=clip.y0+y+0.5,fx=clip.x0+0.5,a=back[0]*fx+back[1]*fy+back[2],b=back[3]*fx+back[4]*fy+back[5],w=back[6]*fx+back[7]*fy+back[8];
            for(int x=0;x<t.width;x++,a+=back[0],b+=back[3],w+=back[6]){
                if(w<1e-9)continue;
                double u=a/w-x0-0.5,v=b/w-y0-0.5;if(u<=-1||v<=-1||u>=s.width||v>=s.height)continue;
                int i=(int)floor(u),j=(int)floor(v);uint32_t du=(uint32_t)((u-i)*256),dv=(uint32_t)((v-j)*256);
#define AT(c,r) ((c)<0||(r)<0||(c)>=s.width||(r)>=s.height?0:s.px[(size_t)(r)*(size_t)s.stride+(size_t)(c)])
                row[x]=between(between(AT(i,j),AT(i+1,j),du),between(AT(i,j+1),AT(i+1,j+1),du),dv);
#undef AT
            }
        }
        web_fill_surface(p->to,&clip,clip.x0,clip.y0,&t,1,WEB_OP_OVER);web_surface_free(&t);
    }
    web_surface_free(&s);
}
static void draw_one(web_paint_t *p,web_layer_t *l){if(l->space->away)return;if(l->space->warp)draw_plane(p,l);else draw_flat(p,l);}
typedef struct { web_layer_t *layer; double depth; unsigned order; } plane_t;
static int by_depth(const void *a,const void *b){const plane_t *p=a,*q=b;if(fabs(p->depth-q->depth)>1e-3)return p->depth<q->depth?-1:1;return p->order<q->order?-1:1;}
static int has_apart(const web_layer_t *l){for(uint32_t i=0;i<l->kid_count;i++)if(l->kids[i]->apart)return 1;return 0;}
static void planes(web_layer_t *l,plane_t **v,unsigned *n,unsigned *room){ /* of a 3D context, in the order of drawing */
    for(uint32_t i=0;i<l->kid_count;i++)if(l->kids[i]->apart&&l->kids[i]->z<0)planes(l->kids[i],v,n,room);
    if(*n==*room){unsigned c=*room?*room*2:16;plane_t *k=realloc(*v,c*sizeof(*k));if(!k)return;*v=k;*room=c;}
    double z=0;const double *m=l->space->kind==SPACE_MOVE?l->space->full:NULL;
    if(m){double x=l->box->ax+l->box->w/2,y=l->box->ay+l->box->h/2,w=m[3]*x+m[7]*y+m[15];z=m[2]*x+m[6]*y+m[14];if(w>1e-6)z/=w;}
    (*v)[*n]=(plane_t){l,z,*n};++*n;
    for(uint32_t i=0;i<l->kid_count;i++)if(l->kids[i]->apart&&l->kids[i]->z>=0)planes(l->kids[i],v,n,room);
}
static void draw_layer(web_paint_t *p,web_layer_t *l){
    if(!has_apart(l)){draw_one(p,l);return;}
    plane_t *v=NULL;unsigned n=0,room=0;planes(l,&v,&n,&room);if(n)qsort(v,n,sizeof(*v),by_depth);
    for(unsigned i=0;i<n;i++)draw_one(p,v[i].layer);
    free(v);
}
static void start(web_paint_t *p,web_scene_t *s,web_surface_t *to,const web_clip_t *clip,const web_look_t *v){
    web_clip_t all=to?(web_clip_t){to->x,to->y,to->x+to->width,to->y+to->height,NULL,0}:(web_clip_t){-10000000,-10000000,10000000,10000000,NULL,0};
    *p=(web_paint_t){.s=s,.p=s->painter,.v=v,.to=to};p->base_clip=clip?web_clip_rect(*clip,all.x0,all.y0,all.x1,all.y1):all;s->serial++;
}
static void finish(web_paint_t *p){for(size_t i=0;i<p->mask_count;i++)free(p->masks[i]);free(p->masks);}
void web_scene_draw(web_scene_t *s,web_surface_t *to,const web_clip_t *clip,const web_look_t *v){
    web_paint_t p;start(&p,s,to,clip,v);web_brush_t c=web_brush_color(v->canvas);web_fill_rect(to,&p.base_clip,p.base_clip.x0,p.base_clip.y0,p.base_clip.x1,p.base_clip.y1,&c,WEB_OP_COPY);
    if(s->canvas){
        use(&p,s->page);const web_box_t *r=s->tree->root->first;while(r&&!r->node)r=r->next;
        if(!r)r=s->canvas;
        web_frame_t f=web_frame_of(&p);web_round_t o=web_round_of(&f,&p,s->canvas->style,r->ax,r->ay,r->w,r->h,1,1);memset(o.r,0,sizeof(o.r));
        web_draw_background(&p,s->canvas,s->canvas->style,&o,&f,r->border,r->padding,NULL,1);
    }
    draw_layer(&p,s->root);finish(&p);
}
/* ---- what is under a point ---- */
typedef struct { web_paint_t p; double x,y; const web_box_t *box; web_space_node_t *space; } probe_t;
static int inside(probe_t *h,web_space_node_t *n,float x,float y,float w,float ht){
    use(&h->p,n);const web_clip_t *c=&h->p.clip;int px=(int)floor(h->x),py=(int)floor(h->y);
    if(px<c->x0||px>=c->x1||py<c->y0||py>=c->y1||(c->mask&&c->mask[(size_t)(py-c->y0)*(size_t)c->mask_stride+(px-c->x0)]<128))return 0;
    web_matrix_t i;double a,b;if(!web_matrix_invert(h->p.m,&i))return 0;
    web_matrix_point(&i,h->x,h->y,&a,&b);return a>=x&&a<x+w&&b>=y&&b<y+ht;
}
static int takes(const web_box_t *b){return b->style->pointer_events!=1&&b->style->visibility==0;}
static int found(probe_t *h,const web_box_t *b,web_space_node_t *n){h->box=b;h->space=n;return 1;}
static int probe_layer(probe_t *,web_layer_t *);
static int probe_context(probe_t *,web_box_t *,web_layer_t *);
static int probe_lines(probe_t *h,web_box_t *b,const web_layer_t *l){
    for(uint32_t i=b->frag_count;i--;){
        const web_frag_t *f=&b->frags[i];if(b->layered&&inline_layer(f->type==FRAG_ATOM?f->box->parent:f->box)!=l)continue;
        if(f->type==FRAG_ATOM){if(!f->box->layer&&probe_context(h,f->box,NULL))return 1;continue;}
        if(f->ellipsis!=2&&takes(f->box)&&inside(h,b->inside,b->ax+f->x,b->ay+f->y,f->w,f->h))return found(h,f->box,b->inside);
    }
    return 0;
}
static int probe_contents(probe_t *h,web_box_t *b){ /* the blocks inside, without the box itself */
    if(b->frag_count&&probe_lines(h,b,NULL))return 1;
    int items=b->inner==BOX_FLEX||b->inner==BOX_GRID;
    for(web_box_t *k=b->last;k;k=k->prev){
        if(k->layer||is_float(k)||k->inner==BOX_TEXT||k->inner==BOX_INLINE||k->inner==BOX_BREAK||(k->is_inline&&!items))continue;
        if(items){if(probe_context(h,k,NULL))return 1;continue;}
        if(probe_contents(h,k))return 1;
    }
    return 0;
}
static int probe_floats(probe_t *h,web_box_t *b){
    for(web_box_t *k=b->last;k;k=k->prev){
        if((k->layer&&k->inner!=BOX_INLINE)||k->inner==BOX_TEXT||k->inner==BOX_BREAK)continue;
        if(is_float(k)){if(probe_context(h,k,NULL))return 1;continue;}
        if(k->inner==BOX_INLINE||(!atomic(b,k)&&k->inner!=BOX_FLEX&&k->inner!=BOX_GRID)){if(probe_floats(h,k))return 1;}
    }
    return 0;
}
static int probe_blocks(probe_t *h,web_box_t *b){
    if(b->inner==BOX_FLEX||b->inner==BOX_GRID)return 0;
    for(web_box_t *k=b->last;k;k=k->prev){
        if(k->layer||k->inner==BOX_TEXT||k->inner==BOX_INLINE||k->inner==BOX_BREAK||is_float(k)||atomic(b,k))continue;
        if(probe_blocks(h,k))return 1;
        if(takes(k)&&inside(h,k->space,k->ax,k->ay,k->w,k->h))return found(h,k,k->space);
    }
    return 0;
}
static int probe_context(probe_t *h,web_box_t *b,web_layer_t *l){
    if(l)for(uint32_t i=l->kid_count;i--;)if(l->kids[i]->z>=0&&!l->kids[i]->apart&&probe_layer(h,l->kids[i]))return 1;
    if(l&&l->line){web_box_t *c=(web_box_t *)(uintptr_t)container_of(b);if(c&&probe_lines(h,c,l))return 1;}
    else if(probe_contents(h,b)||probe_floats(h,b)||probe_blocks(h,b))return 1;
    if(l)for(uint32_t i=l->kid_count;i--;)if(l->kids[i]->z<0&&!l->kids[i]->apart&&probe_layer(h,l->kids[i]))return 1;
    return !(l&&l->line)&&!b->is_root&&takes(b)&&inside(h,b->space,b->ax,b->ay,b->w,b->h)?found(h,b,b->space):0;
}
static int probe_flat(probe_t *h,web_layer_t *l){
    if(l->box->style->clip_path&&l->effect){
        float x,y,w,t;place_of(l,&x,&y,&w,&t);web_path_t p={0};int even;clip_shape(l->box,x,y,w,t,&p,&even);use(&h->p,l->space);int in=web_path_contains(&p,&h->p.m,(float)h->x,(float)h->y,even);web_path_free(&p);if(!in)return 0;
    }
    return probe_context(h,l->box,l);
}
static int probe_one(probe_t *h,web_layer_t *l){
    if(l->space->away)return 0;
    if(!l->space->warp)return probe_flat(h,l);
    double to[9],back[9],x=h->x,y=h->y;use(&h->p,l->space->parent);const web_clip_t *c=&h->p.clip;int px=(int)floor(x),py=(int)floor(y);
    if(px<c->x0||px>=c->x1||py<c->y0||py>=c->y1||!plane_of(&h->p,l->space,h->p.v->zoom,to,back)||!project(back,x,y,&h->x,&h->y))return 0;
    if(probe_flat(h,l))return 1; /* the point stays in the plane where it was found */
    h->x=x;h->y=y;return 0;
}
static int probe_layer(probe_t *h,web_layer_t *l){
    if(!has_apart(l))return probe_one(h,l);
    plane_t *v=NULL;unsigned n=0,room=0;planes(l,&v,&n,&room);if(n)qsort(v,n,sizeof(*v),by_depth);
    int hit=0;while(n&&!hit)hit=probe_one(h,v[--n].layer);
    free(v);return hit;
}
static void letter_at(probe_t *h,const web_box_t *c,web_text_place_t *o){ /* the letter nearest to the point in the lines of a block */
    use(&h->p,c->inside);web_matrix_t i;double px,py;if(!web_matrix_invert(h->p.m,&i))return;
    web_matrix_point(&i,h->x,h->y,&px,&py);float x=(float)px-c->ax,y=(float)py-c->ay,best=INFINITY;const web_frag_t *f=NULL;
    for(uint32_t k=0;k<c->line_count;k++){
        const web_line_box_t *n=&c->lines[k];float dy=y<n->y?n->y-y:y>n->y+n->h?y-n->y-n->h:0;if(n->hidden)continue;
        for(uint32_t q=n->frag;q<n->frag+n->count;q++){const web_frag_t *t=&c->frags[q];if(t->type!=FRAG_TEXT||t->ellipsis==2)continue;float dx=x<t->x?t->x-x:x>t->x+t->w?x-t->x-t->w:0,d=dy*1000+dx;if(d<best){best=d;f=t;}}
    }
    if(!f)return;
    const css_style_t *s=f->box->style;const char *t=f->box->text+f->start;float want=f->reversed?f->x+f->w-x:x-f->x,last=0;uint32_t at=0;
    while(at<f->length){
        uint32_t n=at+1,count=0;while(n<f->length&&((unsigned char)t[n]&0xc0)==0x80)n++;
        float w=web_font_width(h->p.p->fonts,s,t,n);for(uint32_t q=0;q<n;q++)if(((unsigned char)t[q]&0xc0)!=0x80){count++;if(t[q]==' ')w+=f->space;}
        w+=s->letter_spacing*(float)count;if(want<(last+w)/2)break;
        last=w;at=n;
    }
    o->box=f->box;o->at=f->start+at;
}
int web_scene_hit(web_scene_t *s,const web_look_t *v,float x,float y,web_hit_t *o){
    *o=(web_hit_t){0};probe_t h={.x=x*v->zoom,.y=y*v->zoom};start(&h.p,s,NULL,NULL,v);
    if(probe_layer(&h,s->root)){
        o->box=h.box;use(&h.p,h.space);web_matrix_t i;double a,b;const web_box_t *c=container_of(h.box);
        if(web_matrix_invert(h.p.m,&i)){web_matrix_point(&i,h.x,h.y,&a,&b);o->x=(float)a-h.box->ax;o->y=(float)b-h.box->ay;}
        if(c&&!c->frag_count){ /* beside the lines: the nearest block with some */
            const web_box_t *near=NULL;float best=INFINITY;
            for(const web_box_t *k=c->first;k;){
                if(k->frag_count&&k->inside==c->inside){float d=o->y+c->ay<k->ay?k->ay-o->y-c->ay:o->y+c->ay>k->ay+k->h?o->y+c->ay-k->ay-k->h:0;if(d<best){best=d;near=k;}}
                if(k->first&&k->inner!=BOX_INLINE){k=k->first;continue;}
                while(k&&k!=c&&!k->next)k=k->parent;
                if(!k||k==c)break;
                k=k->next;
            }
            c=near;
        }
        if(c)letter_at(&h,c,&o->text);
    }
    finish(&h.p);return o->box!=NULL;
}
static void outward(web_paint_t *p,web_space_node_t *n,float r[4]){ /* from pixels of the plane that n is in to those of the window */
    for(;n;n=n->parent)if(n->kind==SPACE_MOVE&&n->warp){double h[9];float o[4];if(plane_of(p,n,p->v->zoom,h,NULL)&&projected(h,r,o))memcpy(r,o,sizeof(o));}
}
/* ---- what changes between two pictures ---- */
static void cover(web_paint_t *p,web_space_node_t *n,const float ink[4],float r[4]){
    if(!n||ink[0]>ink[2]||ink[1]>ink[3])return; /* without a space: it is nowhere in the picture */
    use(p,n);float q[4];device_box(&p->m,ink,q);
    if(q[0]<(float)p->clip.x0)q[0]=(float)p->clip.x0;
    if(q[1]<(float)p->clip.y0)q[1]=(float)p->clip.y0;
    if(q[2]>(float)p->clip.x1)q[2]=(float)p->clip.x1;
    if(q[3]>(float)p->clip.y1)q[3]=(float)p->clip.y1;
    if(q[0]<q[2]&&q[1]<q[3]){outward(p,n,q);join(r,q);}
}
static void covers(web_paint_t *p,const web_box_t *b,float r[4]){ /* boxes without a layer are in the ink of the one around them */
    for(const web_box_t *c=b->first;c;c=c->next){
        if(c->layer){if(c->layer->line)cover(p,container_of(c)->inside,c->layer->ink,r);else cover(p,c->space,c->ink,r);}
        covers(p,c,r);
    }
}
int web_scene_covers(web_scene_t *s,const web_look_t *v,const web_box_t *b,web_clip_t *o){
    for(const web_box_t *u=b;u;u=u->parent)if(u->style->opacity<=0&&u!=b)return 0;
    if(s->filters)return -1;
    web_paint_t p;start(&p,s,NULL,NULL,v);float r[4]={INFINITY,INFINITY,-INFINITY,-INFINITY};const web_box_t *c=container_of(b);if(!c)return -1;
    cover(&p,c->space,c->ink,r);covers(&p,c,r);finish(&p);
    *o=(web_clip_t){(int)max_f(r[0]-2,-1e6f),(int)max_f(r[1]-2,-1e6f),(int)min_f(r[2]+3,1e6f),(int)min_f(r[3]+3,1e6f),NULL,0};return r[0]<r[2]&&r[1]<r[3];
}
int web_scene_restyled(web_scene_t *s,const web_box_t *b,const css_style_t *old){
    const css_style_t *k=b->style;int line=b->inner==BOX_INLINE;const web_box_t *c=container_of(b);if(c&&!c->space)return 1;
    if(grouped(k)!=grouped(old)||moved(k)!=moved(old)||!k->blend!=!old->blend||k->filter||old->filter||k->backdrop||old->backdrop||k->box_shadow||old->box_shadow||k->outline_style>CSS_LINE_HIDDEN||(b->inside!=b->space&&memcmp(k->radius,old->radius,sizeof(k->radius))))return 0;
    if(!moved(k)||line)return 1;
    web_space_node_t *n=b->space;if(n->kind!=SPACE_MOVE||n->box!=b||n->deep||n->warp||k->keep_3d)return 0;
    web_space_node_t *up=n->parent;space_move(s,b,n);return n->parent==up&&!n->deep&&!n->warp;
}
int web_scene_rect(web_scene_t *s,const web_look_t *v,const web_box_t *b,web_rect_t *o){
    web_paint_t p;start(&p,s,NULL,NULL,v);const web_box_t *c=container_of(b);float r[4]={INFINITY,INFINITY,-INFINITY,-INFINITY};int any=0;if(!c)return 0;
    if(c==b){float q[4]={b->ax,b->ay,b->ax+b->w,b->ay+b->h};use(&p,b->space);device_box(&p.m,q,r);outward(&p,b->space,r);any=1;}
    else{use(&p,c->inside);for(uint32_t i=0;i<c->frag_count;i++)if(c->frags[i].box==b){const web_frag_t *f=&c->frags[i];float q[4]={c->ax+f->x,c->ay+f->y,c->ax+f->x+f->w,c->ay+f->y+f->h},d[4];device_box(&p.m,q,d);outward(&p,c->inside,d);join(r,d);any=1;}}
    finish(&p);if(!any)return 0;
    *o=(web_rect_t){r[0]/v->zoom,r[1]/v->zoom,(r[2]-r[0])/v->zoom,(r[3]-r[1])/v->zoom};return 1;
}
