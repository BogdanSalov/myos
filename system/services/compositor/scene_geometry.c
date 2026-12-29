#include "compositor.h"

/* Inverse of the nearest-neighbor sampling in draw_surface(): for a
 * source half-open interval [a,b), destination pixels occupy
 * [ceil(a*dst/src),ceil(b*dst/src)). Rotate the source interval first. */
static int scale_edge(int a, int dst, int src) {
    return (int)(((int64_t)a * dst + src - 1) / src);
}

int scene_map_rect(const window_t *w, const scene_node_t *n, gui_rect_t r, span_t *out) {
    if(w->w <= 0 || w->h <= 0 || n->dst_w <= 0 || n->dst_h <= 0) return 0;
    int x0 = clamp_int(r.x, 0, w->w);
    int x1 = clamp_int((int64_t)r.x + r.w, 0, w->w);
    int y0 = clamp_int(r.y, 0, w->h);
    int y1 = clamp_int((int64_t)r.y + r.h, 0, w->h);
    if(x0 >= x1 || y0 >= y1) return 0;
    int a, b, c, d;
    switch(w->transform) {
        case GUI_TRANSFORM_90:
            a = scale_edge(w->h-y1, n->dst_w, w->h);
            b = scale_edge(w->h-y0, n->dst_w, w->h);
            c = scale_edge(x0, n->dst_h, w->w);
            d = scale_edge(x1, n->dst_h, w->w);
            break;
        case GUI_TRANSFORM_180:
            a = scale_edge(w->w-x1, n->dst_w, w->w);
            b = scale_edge(w->w-x0, n->dst_w, w->w);
            c = scale_edge(w->h-y1, n->dst_h, w->h);
            d = scale_edge(w->h-y0, n->dst_h, w->h);
            break;
        case GUI_TRANSFORM_270:
            a = scale_edge(y0, n->dst_w, w->h);
            b = scale_edge(y1, n->dst_w, w->h);
            c = scale_edge(w->w-x1, n->dst_h, w->w);
            d = scale_edge(w->w-x0, n->dst_h, w->w);
            break;
        default:
            a = scale_edge(x0, n->dst_w, w->w);
            b = scale_edge(x1, n->dst_w, w->w);
            c = scale_edge(y0, n->dst_h, w->h);
            d = scale_edge(y1, n->dst_h, w->h);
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

