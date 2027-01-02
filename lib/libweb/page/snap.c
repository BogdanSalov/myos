/* Where scrolling ends: scroll-snap-*, scroll-margin-* and scroll-padding-*,
 * and whether it goes on around the element (overscroll-behavior). These
 * properties are only kept (style/kept.c) and read here when something
 * scrolls. Interface: page.h. */
#include "page.h"
#include "../script/script.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define NODE(n) ((web_node_t *)(uintptr_t)(n))
static int kept_is(web_page_t *p,const web_node_t *n,const char *name,const char *value){char *v=web_kept(p,NODE(n),name);int r=v&&!strcmp(v,value);free(v);return r;}
void web_snap_edges(web_page_t *p,const web_node_t *n,int padding,float w,float h,float o[4]){
    static const char *const names[2][4]={{"scroll-margin-top","scroll-margin-right","scroll-margin-bottom","scroll-margin-left"},{"scroll-padding-top","scroll-padding-right","scroll-padding-bottom","scroll-padding-left"}};
    for(int i=0;i<4;i++){char *v=web_kept(p,NODE(n),names[padding][i]),*e;o[i]=0;if(v){double d=strtod(v,&e);if(e!=v)o[i]=(float)(*e=='%'?d*(i&1?w:h)/100:d);}free(v);}
}
int web_snap_stays(web_page_t *p,const web_node_t *n,int axis){return !kept_is(p,n,axis?"overscroll-behavior-y":"overscroll-behavior-x","auto");}
typedef struct { const web_node_t *root; web_rect_t view; float pad[4],at[2]; } snap_t; /* view: the scrolled box without its borders, in the window */
/* The place nearest to `to`; a step that is too small for the next one still gets there. */
static float nearest(web_page_t *p,const snap_t *s,int axis,float from,float to,float most,int must,int step){
    float best=to,far=INFINITY,room=(axis?s->view.h-s->pad[0]-s->pad[2]:s->view.w-s->pad[1]-s->pad[3]),start=axis?s->pad[0]:s->pad[3];int seen=0;
    for(const web_node_t *n=web_next(s->root,s->root);n&&seen<400;n=web_next(n,s->root)){
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT||!web_tree_box(p->tree,n))continue;
        seen++;char *v=web_kept(p,NODE(n),"scroll-snap-align");if(!v)continue;
        const char *k=v;if(!axis&&strchr(v,' '))k=strchr(v,' ')+1; /* the block direction stands first */
        int how=!strncmp(k,"start",5)?0:!strncmp(k,"center",6)?1:!strncmp(k,"end",3)?2:-1;free(v);web_rect_t r;if(how<0||!web_page_rect(p,n,&r))continue;
        float m[4];web_snap_edges(p,n,0,0,0,m);
        float a=axis?r.y-s->view.y-m[0]+s->at[1]:r.x-s->view.x-m[3]+s->at[0],size=axis?r.h+m[0]+m[2]:r.w+m[1]+m[3],at=how==0?a-start:how==1?a+size/2-room/2-start:a+size-room-start;
        at=max_f(0,min_f(at,most));float d=fabsf(at-to);
        if(step&&((to>from+0.5f&&at<=from+0.5f)||(to<from-0.5f&&at>=from-0.5f)))d+=room*2; /* it was told to move */
        if(d<far){far=d;best=at;}
    }
    return must||far<room/3?best:to;
}
void web_snap(web_page_t *p,const web_node_t *n,float *x,float *y,int step){
    web_node_t *root=web_page_root(p);if(n==root||n==(const web_node_t *)p->document)n=root;
    if(!n||!p->script)return;
    char *type=web_kept(p,NODE(n),"scroll-snap-type");if(type&&!strcmp(type,"none")&&n==root&&web_page_body(p)){free(type);return;}
    if(!type||!strcmp(type,"none")){free(type);return;}
    int must=strstr(type,"mandatory")!=NULL,both=!strncmp(type,"both",4),axes[2]={both||type[0]=='x'||!strncmp(type,"inline",6),both||type[0]=='y'||!strncmp(type,"block",5)};free(type);
    web_page_update(p);const web_box_t *b=p->tree?web_tree_box(p->tree,n):NULL;if(!b)return;
    snap_t s={.root=n};float most[2];
    if(n==root){s.view=(web_rect_t){0,0,p->width,p->height};s.at[0]=p->scroll_x;s.at[1]=p->scroll_y;most[0]=max_f(p->extent_w-p->width,0);most[1]=max_f(p->extent_h-p->height,0);}
    else{
        const web_extra_t *e=web_extra_of(n);if(!web_page_rect(p,n,&s.view))return;
        s.view.x+=b->border[3];s.view.y+=b->border[0];s.view.w=b->w-b->border[1]-b->border[3];s.view.h=b->h-b->border[0]-b->border[2];
        if(e){s.at[0]=e->scroll_x;s.at[1]=e->scroll_y;}
        most[0]=max_f(b->scroll_w-s.view.w,0);most[1]=max_f(b->scroll_h-s.view.h,0);
    }
    web_snap_edges(p,n,1,s.view.w,s.view.h,s.pad);
    if(axes[0]&&most[0]>0)*x=nearest(p,&s,0,s.at[0],max_f(0,min_f(*x,most[0])),most[0],must,step);
    if(axes[1]&&most[1]>0)*y=nearest(p,&s,1,s.at[1],max_f(0,min_f(*y,most[1])),most[1],must,step);
}
