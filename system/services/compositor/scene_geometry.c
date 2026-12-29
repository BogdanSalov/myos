#include "compositor.h"

gui_rect_t scene_source(const window_t *w) {
    if(w->role == GUI_ROLE_SUBSURFACE && w->viewport.w > 0 &&
       w->viewport.h > 0 && w->viewport.x >= 0 && w->viewport.y >= 0 &&
       (int64_t)w->viewport.x+w->viewport.w <= w->w &&
       (int64_t)w->viewport.y+w->viewport.h <= w->h)
        return w->viewport;
    return (gui_rect_t){0,0,w->w,w->h};
}

/* Inverse of the nearest-neighbor sampling in draw_surface(): for a
 * source half-open interval [a,b), destination pixels occupy
 * [ceil(a*dst/src),ceil(b*dst/src)). Rotate the source interval first. */
static int scale_edge(int a, int dst, int src) {
    return (int)(((int64_t)a * dst + src - 1) / src);
}

int scene_map_rect(const window_t *w, const scene_node_t *n, gui_rect_t r, span_t *out) {
    gui_rect_t src = n->source;
    if(src.w <= 0 || src.h <= 0 || n->dst_w <= 0 || n->dst_h <= 0) return 0;
    int x0 = clamp_int((int64_t)r.x-src.x, 0, src.w);
    int x1 = clamp_int((int64_t)r.x+r.w-src.x, 0, src.w);
    int y0 = clamp_int((int64_t)r.y-src.y, 0, src.h);
    int y1 = clamp_int((int64_t)r.y+r.h-src.y, 0, src.h);
    if(x0 >= x1 || y0 >= y1) return 0;
    int a, b, c, d;
    switch(w->transform) {
        case GUI_TRANSFORM_90:
            a = scale_edge(src.h-y1, n->dst_w, src.h);
            b = scale_edge(src.h-y0, n->dst_w, src.h);
            c = scale_edge(x0, n->dst_h, src.w);
            d = scale_edge(x1, n->dst_h, src.w);
            break;
        case GUI_TRANSFORM_180:
            a = scale_edge(src.w-x1, n->dst_w, src.w);
            b = scale_edge(src.w-x0, n->dst_w, src.w);
            c = scale_edge(src.h-y1, n->dst_h, src.h);
            d = scale_edge(src.h-y0, n->dst_h, src.h);
            break;
        case GUI_TRANSFORM_270:
            a = scale_edge(y0, n->dst_w, src.h);
            b = scale_edge(y1, n->dst_w, src.h);
            c = scale_edge(src.w-x1, n->dst_h, src.w);
            d = scale_edge(src.w-x0, n->dst_h, src.w);
            break;
        default:
            a = scale_edge(x0, n->dst_w, src.w);
            b = scale_edge(x1, n->dst_w, src.w);
            c = scale_edge(y0, n->dst_h, src.h);
            d = scale_edge(y1, n->dst_h, src.h);
            break;
    }
    a += n->origin_x; b += n->origin_x;
    c += n->origin_y; d += n->origin_y;
    if(a < n->x) a = n->x;
    if(b > n->x+n->w) b = n->x+n->w;
    if(c < n->y) c = n->y;
    if(d > n->y+n->h) d = n->y+n->h;
    if(a >= b || c >= d) return 0;
    *out = (span_t){a,c,b,d};
    return 1;
}


void scene_sample_nearest(const window_t *w, const scene_node_t *n,
                          int x, int y, int *sx, int *sy) {
    int u=x-n->origin_x, v=y-n->origin_y;
    int sw=n->source.w, sh=n->source.h;
    switch(w->transform) {
        case GUI_TRANSFORM_90:
            *sx=v*sw/n->dst_h; *sy=sh-1-u*sh/n->dst_w; break;
        case GUI_TRANSFORM_180:
            *sx=sw-1-u*sw/n->dst_w; *sy=sh-1-v*sh/n->dst_h; break;
        case GUI_TRANSFORM_270:
            *sx=sw-1-v*sw/n->dst_h; *sy=u*sh/n->dst_w; break;
        default:
            *sx=u*sw/n->dst_w; *sy=v*sh/n->dst_h; break;
    }
    *sx+=n->source.x;
    *sy+=n->source.y;
}
