#include "compositor_internal.h"

static int full_redraw_required = 1;
static int partial_damage_valid;
static int damage_x0, damage_y0, damage_x1, damage_y1;

void compositor_damage_mark_full(void) {
    full_redraw_required = 1;
    partial_damage_valid = 0;
}

int compositor_damage_requires_full(void) {
    return full_redraw_required;
}

void compositor_damage_add_window(int x, int y, int width, int height,
                                   int decorated, int screen_width, int screen_height,
                                   int border, int title_height) {
    int x0 = x, y0 = y;
    int x1 = x + width, y1 = y + height;
    if(decorated) {
        x0 -= border;
        y0 -= title_height + border;
        x1 += border;
        y1 += border;
    }
    if(x0 < 0) x0 = 0;
    if(y0 < 0) y0 = 0;
    if(x1 > screen_width) x1 = screen_width;
    if(y1 > screen_height) y1 = screen_height;
    if(x0 >= x1 || y0 >= y1)
        return;
    if(!partial_damage_valid) {
        damage_x0 = x0; damage_y0 = y0;
        damage_x1 = x1; damage_y1 = y1;
        partial_damage_valid = 1;
    } else {
        if(x0 < damage_x0) damage_x0 = x0;
        if(y0 < damage_y0) damage_y0 = y0;
        if(x1 > damage_x1) damage_x1 = x1;
        if(y1 > damage_y1) damage_y1 = y1;
    }
}

int compositor_damage_get_region(int screen_width, int screen_height,
                                 int *x0, int *y0, int *x1, int *y1) {
    if(!x0 || !y0 || !x1 || !y1 ||
       full_redraw_required || !partial_damage_valid)
        return 0;
    *x0 = damage_x0; *y0 = damage_y0;
    *x1 = damage_x1; *y1 = damage_y1;
    if(*x0 < 0) *x0 = 0;
    if(*y0 < 0) *y0 = 0;
    if(*x1 > screen_width) *x1 = screen_width;
    if(*y1 > screen_height) *y1 = screen_height;
    return *x0 < *x1 && *y0 < *y1;
}

void compositor_damage_complete(void) {
    full_redraw_required = 0;
    partial_damage_valid = 0;
}
