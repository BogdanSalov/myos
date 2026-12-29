/* What has to be drawn again: some rectangles of the screen, or all of it */

#include <gui_regions.h>
#include "compositor.h"

#define MAX_REGIONS 16
#define MAX_CLIP_SPANS 8        // a window cut into more parts: its damage isn't clipped

static int full = 1;
static int count;
static gui_rect_t regions[MAX_REGIONS];

void damage_all(void) {
    full = 1;
    count = 0;
}

static void add(int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
    if(full)
        return;
    if(!options.optimized) {
        damage_all();
        return;
    }
    if(x0 < 0) x0 = 0;
    if(y0 < 0) y0 = 0;
    if(x1 > SCREEN_W) x1 = SCREEN_W;
    if(y1 > SCREEN_H) y1 = SCREEN_H;
    if(x0 < x1 && y0 < y1)
        gui_region_add(regions, &count, MAX_REGIONS, (gui_rect_t){x0, y0, x1 - x0, y1 - y0});
}

void damage_rect(int x, int y, int w, int h) {
    add(x, y, (int64_t) x + w, (int64_t) y + h);
}

void damage_frame_of(int x, int y, int w, int h) {
    add((int64_t) x - BORDER, (int64_t) y - TITLE_H - BORDER,
        (int64_t) x + w + BORDER + SHADOW_OFFSET, (int64_t) y + h + BORDER + SHADOW_OFFSET);
}

/* Children are clipped to their ancestors, so a subtree cannot draw outside
 * its collected node. Resolve the same geometry the renderer will use. */
static int child_node(const window_t *w, scene_node_t *out) {
    scene_node_t nodes[MAX_WINDOWS];
    int count = scene_collect(nodes);
    for(int i = 0; i < count; i++)
        if(&desk.win[nodes[i].index] == w) {
            *out = nodes[i];
            return 1;
        }
    return 0;
}

void damage_window(const window_t *w) {
    if(!window_drawn(w))
        return;
    if(w->role == GUI_ROLE_SUBSURFACE) {
        scene_node_t node;
        if(child_node(w, &node))
            damage_rect(node.x, node.y, node.w, node.h);
        return;
    }
    if(window_decorated(w))
        damage_frame_of(w->x, w->y, w->w, w->h);
    else
        damage_rect(w->x, w->y, w->w, w->h);
}

/* Inverse of the nearest-neighbor sampling in draw_surface(): for a
 * source half-open interval [a,b), destination pixels occupy
 * [ceil(a*dst/src),ceil(b*dst/src)). Rotate the source interval first. */
static int scale_edge(int a, int dst, int src) {
    return (int)(((int64_t)a * dst + src - 1) / src);
}

static void damage_child(const window_t *w, gui_rect_t r) {
    scene_node_t n;
    if(w->w <= 0 || w->h <= 0 || !child_node(w, &n)) return;
    int x0 = clamp_int(r.x, 0, w->w);
    int x1 = clamp_int((int64_t)r.x + r.w, 0, w->w);
    int y0 = clamp_int(r.y, 0, w->h);
    int y1 = clamp_int((int64_t)r.y + r.h, 0, w->h);
    if(x0 >= x1 || y0 >= y1) return;
    int a, b, c, d;
    switch(w->transform) {
        case GUI_TRANSFORM_90:
            a = scale_edge(w->h-y1, n.dst_w, w->h);
            b = scale_edge(w->h-y0, n.dst_w, w->h);
            c = scale_edge(x0, n.dst_h, w->w);
            d = scale_edge(x1, n.dst_h, w->w);
            break;
        case GUI_TRANSFORM_180:
            a = scale_edge(w->w-x1, n.dst_w, w->w);
            b = scale_edge(w->w-x0, n.dst_w, w->w);
            c = scale_edge(w->h-y1, n.dst_h, w->h);
            d = scale_edge(w->h-y0, n.dst_h, w->h);
            break;
        case GUI_TRANSFORM_270:
            a = scale_edge(y0, n.dst_w, w->h);
            b = scale_edge(y1, n.dst_w, w->h);
            c = scale_edge(w->w-x1, n.dst_h, w->w);
            d = scale_edge(w->w-x0, n.dst_h, w->w);
            break;
        default:
            a = scale_edge(x0, n.dst_w, w->w);
            b = scale_edge(x1, n.dst_w, w->w);
            c = scale_edge(y0, n.dst_h, w->h);
            d = scale_edge(y1, n.dst_h, w->h);
            break;
    }
    a += n.origin_x; b += n.origin_x;
    c += n.origin_y; d += n.origin_y;
    if(a < n.x) a = n.x;
    if(b > n.x+n.w) b = n.x+n.w;
    if(c < n.y) c = n.y;
    if(d > n.y+n.h) d = n.y+n.h;
    add(a, c, b, d);
}

void damage_contents(int i, gui_rect_t r) {
    const window_t *w = &desk.win[i];
    if(full || !window_drawn(w))
        return;
    if(w->role == GUI_ROLE_SUBSURFACE) {
        damage_child(w, r);
        return;
    }
    r.x += w->x;
    r.y += w->y;
    if(options.optimized && options.scene) {
        const scene_node_t *nodes;
        int n = scene_update(&nodes);
        for(int k = 0; k < n; k++) {
            if(nodes[k].index != i || nodes[k].count > MAX_CLIP_SPANS)
                continue;
            const span_t *s = scene_spans(&nodes[k]);
            for(uint32_t j = 0; j < nodes[k].count; j++) {
                int x0 = r.x > s[j].x0 ? r.x : s[j].x0, y0 = r.y > s[j].y0 ? r.y : s[j].y0;
                int x1 = r.x + r.w < s[j].x1 ? r.x + r.w : s[j].x1;
                int y1 = r.y + r.h < s[j].y1 ? r.y + r.h : s[j].y1;
                add(x0, y0, x1, y1);
            }
            return;
        }
    }
    damage_rect(r.x, r.y, r.w, r.h);
}

void damage_pointer(int x, int y) {
    damage_rect(x - 1, y - 1, 14, 18);
}

int damage_is_full(void) {
    return full;
}

int damage_pending(void) {
    return full || count > 0;
}

int damage_regions(const gui_rect_t **out) {
    *out = regions;
    return count;
}

void damage_done(void) {
    full = 0;
    count = 0;
}
