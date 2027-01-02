/* Where the boxes of an element are: for scripts, scrolling to an element
 * and container queries. Interface: box.h. */
#include "box.h"
#include <string.h>

void web_box_origin(const web_box_t *b,float *x,float *y){
    *x=*y=0;
    for(;b;b=b->parent){
        if(b->inner==BOX_INLINE||b->inner==BOX_TEXT)continue; /* boxes inside are placed in the container of the lines */
        *x+=b->x;*y+=b->y;
    }
}
static int give(web_rect_t *out,int have,int max,float x,float y,float w,float h){if(have<max)out[have]=(web_rect_t){x,y,w,h};return have+1;}
/* Blocks inside of an inline box count as its pieces. */
static int held(const web_box_t *k,const web_box_t *holder,web_rect_t *out,int have,int max){
    for(;k;k=k->next){const web_box_t *h=k->holder;while(h&&h!=holder)h=h->parent;if(h){float x,y;web_box_origin(k,&x,&y);have=give(out,have,max,x,y,k->w,k->h);}}
    return have;
}
int web_tree_rects(const web_tree_t *t,const lxb_dom_node_t *n,web_rect_t *out,int max){
    int have=0;
    for(const web_box_t *b=web_map_get(&t->boxes,n);b;b=b->same){
        float x,y;
        if(b->inner==BOX_INLINE||b->inner==BOX_TEXT||b->inner==BOX_BREAK){
            if(b->hidden){if(b->holder)have=held(b->holder->first,b,out,have,max);continue;}
            const web_box_t *c=b->parent;while(c&&c->inner==BOX_INLINE)c=c->parent;
            if(!c)continue;
            web_box_origin(c,&x,&y);
            for(uint32_t i=0;i<c->frag_count;i++)if(c->frags[i].box==b)have=give(out,have,max,x+c->frags[i].x,y+c->frags[i].y,c->frags[i].w,c->frags[i].h);
            continue;
        }
        web_box_origin(b,&x,&y);have=give(out,have,max,x,y,b->w,b->h);
    }
    return have;
}
int web_tree_rect(const web_tree_t *t,const lxb_dom_node_t *n,web_rect_t *out){
    web_rect_t few[64];int count=web_tree_rects(t,n,few,64),any=0;*out=(web_rect_t){0};if(count>64)count=64;
    for(int i=0;i<count;i++){
        if(few[i].w==0&&few[i].h==0&&count>1)continue;
        if(!any){*out=few[i];any=1;continue;}
        float r=max_f(out->x+out->w,few[i].x+few[i].w),b=max_f(out->y+out->h,few[i].y+few[i].h);
        out->x=min_f(out->x,few[i].x);out->y=min_f(out->y,few[i].y);out->w=r-out->x;out->h=b-out->y;
    }
    if(!any&&count)*out=few[0];
    return count>0;
}
/* For css_media_t.container: the nearest container around the node in an earlier tree. */
int web_box_of_window(const web_box_t *b){
    const web_box_t *u=b->parent;if(!u)return 0;
    if(u->is_root)return b->node!=NULL;
    return b->node&&b->node->local_name==LXB_TAG_BODY&&u->parent&&u->parent->is_root&&u->style->overflow_x==CSS_OVERFLOW_VISIBLE&&u->style->overflow_y==CSS_OVERFLOW_VISIBLE;
}
int web_tree_container(void *tree,const lxb_dom_node_t *n,const char *name,int axis,float *w,float *h){
    const web_tree_t *t=tree;if(!t)return 0;
    while((n=t->above?t->above(n):n->parent)&&n->type==LXB_DOM_NODE_TYPE_ELEMENT){
        const web_box_t *b=web_tree_box(t,n);if(!b||!b->style->container_type||(axis==2&&b->style->container_type!=1))continue;
        if(name&&(!b->style->container_name||strcmp(b->style->container_name,name)))continue;
        if(b->inner==BOX_INLINE||(b->inner>=BOX_TABLE&&b->inner!=BOX_CAPTION))return 0; /* their sizes come from what they hold */
        *w=b->w-box_hpad(b);*h=b->style->container_type==1?b->h-box_vpad(b):-1;return 1;
    }
    return 0;
}
