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

void damage_window(const window_t *w) {
    if(!window_drawn(w))
        return;
    if(w->role == GUI_ROLE_SUBSURFACE) {
        while(w->role == GUI_ROLE_SUBSURFACE && w->parent >= 0)
            w = &desk.win[w->parent];
        damage_rect(w->x, w->y, w->w, w->h);
        return;
    }
    if(window_decorated(w))
        damage_frame_of(w->x, w->y, w->w, w->h);
    else
        damage_rect(w->x, w->y, w->w, w->h);
}

void damage_contents(int i, gui_rect_t r) {
    const window_t *w = &desk.win[i];
    if(full || !window_drawn(w))
        return;
    if(w->role == GUI_ROLE_SUBSURFACE) {
        damage_window(w);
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
