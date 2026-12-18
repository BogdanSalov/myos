#include <gui_regions.h>

gui_rect_t gui_region_bounds(gui_rect_t a, gui_rect_t b) {
    int x = a.x < b.x ? a.x : b.x, y = a.y < b.y ? a.y : b.y;
    int right = a.x + a.w, bottom = a.y + a.h;
    if(right < b.x + b.w) right = b.x + b.w;
    if(bottom < b.y + b.h) bottom = b.y + b.h;
    return (gui_rect_t){x, y, right - x, bottom - y};
}

static int64_t pixels(gui_rect_t r) {
    return (int64_t)r.w * r.h;
}

void gui_region_add(gui_rect_t *regions, int *count, int capacity, gui_rect_t r) {
    if(r.w <= 0 || r.h <= 0 || capacity <= 0) return;
    /* Merge overlaps and aligned neighbours. On overflow absorb the new
     * rectangle into the region with the smallest extra pixel cost. */
    for(;;) {
        int best = -1;
        int64_t cost = 0;
        for(int i = 0; i < *count; i++) {
            gui_rect_t a = regions[i], box = gui_region_bounds(a, r);
            int64_t extra = pixels(box) - pixels(a) - pixels(r);
            if(extra <= 0 || (box.w < (int64_t)a.w + r.w && box.h < (int64_t)a.h + r.h)) {
                best = i;
                break;
            }
            if(*count == capacity && (best < 0 || extra < cost)) {
                best = i;
                cost = extra;
            }
        }
        if(best < 0) break;
        r = gui_region_bounds(r, regions[best]);
        regions[best] = regions[--*count];
    }
    regions[(*count)++] = r;
}
