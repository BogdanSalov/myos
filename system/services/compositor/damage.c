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
    add((int64_t) x - BORDER - SHADOW_OFFSET, (int64_t) y - TITLE_H - BORDER - SHADOW_OFFSET,
        (int64_t) x + w + BORDER + SHADOW_OFFSET, (int64_t) y + h + BORDER + SHADOW_OFFSET);
}

/* Children are clipped to their ancestors, so a subtree cannot draw outside
 * its collected node. Resolve the same geometry the renderer will use. */
static int child_node(const window_t *w, scene_node_t *out) {
    static scene_node_t nodes[MAX_SCENE_NODES];
    int count = scene_collect(nodes);
    for(int i = 0; i < count; i++)
        if(nodes[i].index>=0 && &desk.win[nodes[i].index] == w) {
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

static void damage_child(const window_t *w, gui_rect_t r) {
    scene_node_t n;
    span_t s;
    if(!child_node(w, &n)) return;
    if(w->affine_set || w->filter == GUI_FILTER_LINEAR) {
        /* A sample depends on neighboring source pixels. Until a filter-aware
         * damage mapper exists, conservatively redraw the visible child.
         * Pixels outside the source crop never contribute (edge clamping). */
        gui_rect_t src=n.source;
        if(r.w>0 && r.h>0 && r.x<src.x+src.w && r.y<src.y+src.h &&
           (int64_t)r.x+r.w>src.x && (int64_t)r.y+r.h>src.y)
            damage_rect(n.x,n.y,n.w,n.h);
    } else if(scene_map_rect(&n, r, &s))
        add(s.x0, s.y0, s.x1, s.y1);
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
    /* Also cover the whole hovered title button, not just the pointer. */
    damage_rect(x - CLOSE_W - 2, y - CLOSE_W - 2, 2*CLOSE_W+5, 2*CLOSE_W+5);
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
