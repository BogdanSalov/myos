#include "compositor_internal.h"
#include <gui_regions.h>

#define MAX_REGIONS 16
static int full_redraw_required = 1;
static int count;
static gui_rect_t regions[MAX_REGIONS];

void compositor_damage_mark_full(void) {
    full_redraw_required = 1;
    count = 0;
}

int compositor_damage_requires_full(void) {
    return full_redraw_required;
}

void compositor_damage_add_window(int x, int y, int width, int height,
                                   int decorated, int screen_width, int screen_height,
                                   int border, int title_height) {
    if(full_redraw_required) return;
    int64_t x0 = x, y0 = y, x1 = x0 + width, y1 = y0 + height;
    if(decorated) {
        x0 -= border;
        y0 -= title_height + border;
        x1 += border + SHADOW_OFFSET;
        y1 += border + SHADOW_OFFSET;
    }
    if(x0 < 0) x0 = 0;
    if(y0 < 0) y0 = 0;
    if(x1 > screen_width) x1 = screen_width;
    if(y1 > screen_height) y1 = screen_height;
    if(x0 >= x1 || y0 >= y1) return;
    gui_region_add(regions, &count, MAX_REGIONS, (gui_rect_t){x0, y0, x1-x0, y1-y0});
}

int compositor_damage_regions(const gui_rect_t **out) {
    *out = regions;
    return count;
}

void compositor_damage_complete(void) {
    full_redraw_required = 0;
    count = 0;
}
