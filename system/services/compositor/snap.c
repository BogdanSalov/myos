/* Geometry of half/quarter tiling, independent of the window table. */
#include "compositor.h"

gui_rect_t snap_frame(gui_rect_t a, int action) {
    int left = a.w / 2, top = a.h / 2;
    switch(action) {
    case GUI_MANAGE_TILE_LEFT:
    case GUI_MANAGE_TILE_TOP_LEFT:
    case GUI_MANAGE_TILE_BOTTOM_LEFT:
        a.w = left;
        break;
    case GUI_MANAGE_TILE_RIGHT:
    case GUI_MANAGE_TILE_TOP_RIGHT:
    case GUI_MANAGE_TILE_BOTTOM_RIGHT:
        a.x += left;
        a.w -= left;
        break;
    }
    switch(action) {
    case GUI_MANAGE_TILE_TOP_LEFT:
    case GUI_MANAGE_TILE_TOP_RIGHT:
        a.h = top;
        break;
    case GUI_MANAGE_TILE_BOTTOM_LEFT:
    case GUI_MANAGE_TILE_BOTTOM_RIGHT:
        a.y += top;
        a.h -= top;
        break;
    }
    return a;
}

gui_rect_t snap_contents(gui_rect_t work, int action, int decorated) {
    gui_rect_t r = snap_frame(work, action);
    if(decorated) {
        r.x += BORDER;
        r.y += TITLE_H + BORDER;
        r.w -= 2 * BORDER;
        r.h -= TITLE_H + 2 * BORDER;
    }
    r.w = clamp_int(r.w, 1, GUI_MAX_W);
    r.h = clamp_int(r.h, 1, GUI_MAX_H);
    return r;
}

/* Corners take precedence over edges; bottom alone is intentionally neutral.
 * The pointer can be over a reserved panel while the frame stays inside work. */
int snap_target(gui_rect_t a, int x, int y) {
    const int edge = 10, corner = 36;
    if(a.w < 128 || a.h < 96) return 0;
    int left = x <= a.x + edge, right = x >= a.x + a.w - 1 - edge;
    int top = y <= a.y + edge, bottom = y >= a.y + a.h - 1 - edge;
    if(left || right) {
        if(y <= a.y + corner)
            return left ? GUI_MANAGE_TILE_TOP_LEFT : GUI_MANAGE_TILE_TOP_RIGHT;
        if(y >= a.y + a.h - 1 - corner)
            return left ? GUI_MANAGE_TILE_BOTTOM_LEFT : GUI_MANAGE_TILE_BOTTOM_RIGHT;
        return left ? GUI_MANAGE_TILE_LEFT : GUI_MANAGE_TILE_RIGHT;
    }
    if(top || bottom) {
        if(x <= a.x + corner)
            return top ? GUI_MANAGE_TILE_TOP_LEFT : GUI_MANAGE_TILE_BOTTOM_LEFT;
        if(x >= a.x + a.w - 1 - corner)
            return top ? GUI_MANAGE_TILE_TOP_RIGHT : GUI_MANAGE_TILE_BOTTOM_RIGHT;
    }
    return top ? GUI_MANAGE_MAXIMIZE : 0;
}
