/* Bilinear sampling with pixel-center coordinates and edge clamping.
 * Interpolate premultiplied colors, then return straight ARGB for the
 * compositor's existing source-over blender. No floating point required. */
#include "compositor.h"

#define SUBPIXEL 256

static int center(int pos, int src, int dst) {
    int64_t p=((int64_t)(2*pos+1)*src*SUBPIXEL)/(2*dst)-SUBPIXEL/2;
    return clamp_int(p,0,(src-1)*SUBPIXEL);
}

uint32_t scene_sample_linear(const window_t *w, const scene_node_t *n, int x, int y) {
    int u=x-n->origin_x, v=y-n->origin_y;
    int sw=n->source.w, sh=n->source.h, sx, sy;
    switch(w->transform) {
        case GUI_TRANSFORM_90:
            sx=center(v,sw,n->dst_h); sy=(sh-1)*SUBPIXEL-center(u,sh,n->dst_w); break;
        case GUI_TRANSFORM_180:
            sx=(sw-1)*SUBPIXEL-center(u,sw,n->dst_w);
            sy=(sh-1)*SUBPIXEL-center(v,sh,n->dst_h); break;
        case GUI_TRANSFORM_270:
            sx=(sw-1)*SUBPIXEL-center(v,sw,n->dst_h); sy=center(u,sh,n->dst_w); break;
        default:
            sx=center(u,sw,n->dst_w); sy=center(v,sh,n->dst_h); break;
    }
    int ix=sx/SUBPIXEL, iy=sy/SUBPIXEL, fx=sx%SUBPIXEL, fy=sy%SUBPIXEL;
    int nx=ix+1<sw ? ix+1 : ix, ny=iy+1<sh ? iy+1 : iy;
    const uint32_t *src=w->buf[w->front].pixels+(size_t)n->source.y*w->w+n->source.x;
    uint32_t p[4]={src[(size_t)iy*w->w+ix],src[(size_t)iy*w->w+nx],
                   src[(size_t)ny*w->w+ix],src[(size_t)ny*w->w+nx]};
    unsigned weight[4]={(SUBPIXEL-fx)*(SUBPIXEL-fy),fx*(SUBPIXEL-fy),
                        (SUBPIXEL-fx)*fy,fx*fy};
    unsigned alpha=0;
    uint64_t rgb[3]={0};
    for(int i=0;i<4;i++) {
        unsigned a=(w->flags & GUI_FLAG_ARGB) ? p[i]>>24 : 255;
        unsigned aw=a*weight[i];
        alpha+=aw;
        for(int k=0;k<3;k++) rgb[k]+=(uint64_t)((p[i]>>(8*k))&255)*aw;
    }
    if(!alpha) return 0;
    uint32_t result=((alpha+32768u)/65536u)<<24;
    for(int k=0;k<3;k++)
        result|=(uint32_t)((rgb[k]+alpha/2)/alpha)<<(8*k);
    return result;
}
