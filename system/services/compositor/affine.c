/* Bounded fixed-point affine geometry. Keep the normal rectangular
 * fast path unchanged. Affine transforms are currently leaf-local. */
#include <errno.h>
#include <string.h>
#include "compositor.h"

#define Q ((int64_t)GUI_AFFINE_ONE)
#define MATRIX_MAX (4*Q)
#define TRANSLATE_MAX (GUI_MAX_W*Q)
static int64_t determinant(const gui_affine_t *m) {
    return (int64_t)m->a*m->d-(int64_t)m->b*m->c;
}
static int valid(const gui_affine_t *m) {
    if(m->a < -MATRIX_MAX || m->a > MATRIX_MAX ||
       m->b < -MATRIX_MAX || m->b > MATRIX_MAX ||
       m->c < -MATRIX_MAX || m->c > MATRIX_MAX ||
       m->d < -MATRIX_MAX || m->d > MATRIX_MAX ||
       m->tx < -TRANSLATE_MAX || m->tx > TRANSLATE_MAX ||
       m->ty < -TRANSLATE_MAX || m->ty > TRANSLATE_MAX) return 0;
    int64_t det=determinant(m);
    return det>=Q*Q/256 || det<=-Q*Q/256;
}
static int floor_q(int64_t x) { return (int)(x/Q-(x%Q<0)); }
static int ceil_q(int64_t x) { return -floor_q(-x); }

int affine_bounds(const window_t *w, int dw, int dh, span_t *out) {
    if(dw<=0 || dh<=0) return 0;
    const gui_affine_t *m=&w->affine;
    int64_t minx=m->tx,maxx=m->tx,miny=m->ty,maxy=m->ty;
    for(int i=1;i<4;i++) {
        int u=(i&1)?dw:0,v=(i&2)?dh:0;
        int64_t x=(int64_t)m->a*u+(int64_t)m->b*v+m->tx;
        int64_t y=(int64_t)m->c*u+(int64_t)m->d*v+m->ty;
        if(x<minx) minx=x;
        if(x>maxx) maxx=x;
        if(y<miny) miny=y;
        if(y>maxy) maxy=y;
    }
    *out=(span_t){floor_q(minx),floor_q(miny),ceil_q(maxx),ceil_q(maxy)};
    return out->x0<out->x1 && out->y0<out->y1;
}

/* Divide before multiplying the integer portion: avoids overflow even
 * with large coordinates and the minimum permitted determinant. */
static int64_t ratio_q(int64_t n,int64_t d) {
    return (n/d)*Q+(n%d)*Q/d;
}
int affine_inverse(const window_t *w,const scene_node_t *n,int x,int y,int64_t *u,int64_t *v) {
    const gui_affine_t *m=&w->affine;
    int64_t det=determinant(m);
    if(!det) return 0;
    int64_t px=((int64_t)x-n->origin_x)*Q+Q/2-m->tx;
    int64_t py=((int64_t)y-n->origin_y)*Q+Q/2-m->ty;
    int64_t a=(int64_t)m->d*px-(int64_t)m->b*py;
    int64_t b=(int64_t)m->a*py-(int64_t)m->c*px;
    if(det<0) { det=-det; a=-a; b=-b; }
    /* Check exact half-open domain before rounding to fixed point. */
    if(a<0 || b<0 || a>=det*n->dst_w || b>=det*n->dst_h) return 0;
    *u=ratio_q(a,det); *v=ratio_q(b,det);
    return 1;
}

int request_surface_affine(client_t *c,const gui_msg_t *m) {
    int i=window_find_of(c,m->win);
    if(i<0) return ENOENT;
    window_t *w=&desk.win[i];
    if(w->role!=GUI_ROLE_SUBSURFACE) return EPERM;
    if(m->value!=0 && m->value!=1) return EINVAL;
    gui_affine_t matrix={0};
    if(m->value) {
        memcpy(&matrix,m->text,sizeof(matrix));
        if(!valid(&matrix)) return EINVAL;
        for(int j=0;j<desk.capacity;j++)
            if(desk.win[j].used && desk.win[j].parent==i) return EBUSY;
    }
    damage_window(w);
    w->affine_set=m->value;
    w->affine=matrix;
    damage_window(w);
    gui_msg_t answer={.type=GUI_SURFACE_AFFINE_READY};
    window_send(w,&answer);
    return 0;
}
