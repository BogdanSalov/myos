/* The window table, the stacking order and the geometry of windows */

#include <string.h>
#include <stdlib.h>
#include "compositor.h"

static window_t initial_windows[INITIAL_WINDOWS];
desk_t desk = { .win = initial_windows, .capacity = INITIAL_WINDOWS,
                .focus = -1, .next_id = 1 };

int clamp_int(int64_t value, int low, int high) {
    return value < low ? low : value > high ? high : (int) value;
}

/* Only request.c:create calls this in production, before taking any
 * window pointer. Long-lived references are slot indices or protocol IDs. */
int window_alloc(void) {
    for(int i = 0; i < desk.capacity; i++)
        if(!desk.win[i].used)
            return i;
    if(desk.capacity >= MAX_WINDOWS) return -1;
    int old = desk.capacity, capacity = old * 2;
    if(capacity > MAX_WINDOWS) capacity = MAX_WINDOWS;
    window_t *next = calloc((size_t)capacity, sizeof(*next));
    if(!next) return -1;
    memcpy(next, desk.win, (size_t)old * sizeof(*next));
    if(desk.win != initial_windows) free(desk.win);
    desk.win = next;
    desk.capacity = capacity;
    return old;
}

void window_storage_close(void) {
    scene_graph_reset();
    if(desk.win != initial_windows) free(desk.win);
    memset(initial_windows, 0, sizeof(initial_windows));
    desk = (desk_t){ .win = initial_windows, .capacity = INITIAL_WINDOWS,
                     .focus = -1, .next_id = 1 };
}

uint32_t window_next_id(void) {
    /* At most MAX_WINDOWS live IDs; wrap without aliasing a live surface. */
    uint32_t id;
    do { id = desk.next_id++; } while(!id || window_find(id) >= 0);
    return id;
}

int window_find(uint32_t id) {
    for(int i = 0; i < desk.capacity; i++)
        if(id && desk.win[i].used && desk.win[i].id == id)
            return i;
    return -1;
}

int window_find_of(const client_t *c, uint32_t id) {
    int i = window_find(id);
    return i >= 0 && desk.win[i].owner == c ? i : -1;
}

void window_send(const window_t *w, gui_msg_t *m) {
    m->win = w->id;
    client_send(w->owner, m);
}

void window_send_simple(const window_t *w, uint32_t type, int x, int y, uint32_t code, int value) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.x = x;
    m.y = y;
    m.code = code;
    m.value = value;
    window_send(w, &m);
}

void window_send_resize(window_t *w, int width, int height) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_RESIZE;
    m.w = w->want_w = width;
    m.h = w->want_h = height;
    if(w->flags & GUI_FLAG_CONFIGURE_SERIAL) {
        /* Zero is reserved for legacy/no configuration. A new configure
         * supersedes any uncommitted acknowledgement. */
        if(++w->configure_serial == 0) ++w->configure_serial;
        w->configure_acked = 0;
        w->configure_applied = 0;
        m.ch = w->configure_serial;
    }
    window_send(w, &m);
}

/* ------------------------------------------------------------------------- */
/* Kinds and frames                                                          */
/* ------------------------------------------------------------------------- */

int window_opaque(const window_t *w) {
    return !(w->flags & GUI_FLAG_ARGB) && (!w->opacity_set || w->opacity == 255);
}

int window_layer(int role) {
    switch(role) {
        case GUI_ROLE_DESKTOP: return LAYER_DESKTOP;
        case GUI_ROLE_WINDOW:
        case GUI_ROLE_DIALOG: return LAYER_WINDOW;
        case GUI_ROLE_PANEL: return LAYER_PANEL;
        case GUI_ROLE_POPUP: return LAYER_POPUP;
        default: return -1;
    }
}

int window_framed(const window_t *w) {
    return w->role == GUI_ROLE_WINDOW || w->role == GUI_ROLE_DIALOG;
}

int window_decorated(const window_t *w) {
    return window_framed(w) && !(w->flags & GUI_FLAG_NODECOR) && !w->fullscreen;
}

int window_resizable(const window_t *w) {
    return window_framed(w) && !(w->flags & GUI_FLAG_NORESIZE);
}

gui_rect_t window_frame(const window_t *w) {
    if(!window_decorated(w))
        return (gui_rect_t){w->x, w->y, w->w, w->h};
    return (gui_rect_t){w->x - BORDER, w->y - TITLE_H - BORDER,
                        w->w + 2 * BORDER, w->h + TITLE_H + 2 * BORDER};
}

int window_box_x(const window_t *w, int n) {
    return w->x + w->w - CLOSE_W - 3 - n * (CLOSE_W + 4);
}

int window_boxes(const window_t *w) {
    int boxes = window_resizable(w) ? 3 : 2;
    if(w->role == GUI_ROLE_DIALOG)
        boxes--;                // no minimizing without its window
    while(boxes > 0 && window_box_x(w, boxes - 1) < w->x)
        boxes--;
    return boxes;
}

/* ------------------------------------------------------------------------- */
/* What is shown                                                             */
/* ------------------------------------------------------------------------- */

int window_top(void) {
    for(int k = desk.count - 1; k >= 0; k--) {
        const window_t *w = &desk.win[desk.order[k]];
        if(w->role == GUI_ROLE_WINDOW && !w->minimized)
            return desk.order[k];
    }
    return -1;
}

// A full screen window on top covers the panels too
int window_fullscreen_on_top(void) {
    int t = window_top();
    return t >= 0 && desk.win[t].fullscreen;
}

int window_shown(const window_t *w) {
    if(!w->used || w->minimized || w->dismissed)
        return 0;
    if(w->role == GUI_ROLE_SUBSURFACE)
        return w->parent >= 0 && window_drawn(&desk.win[w->parent]);
    if(w->role == GUI_ROLE_POPUP || w->role == GUI_ROLE_DIALOG)
        return w->parent >= 0 && window_shown(&desk.win[w->parent]);
    if(w->role == GUI_ROLE_PANEL || w->role == GUI_ROLE_DESKTOP)
        return !window_fullscreen_on_top();
    return 1;
}

int window_drawn(const window_t *w) {
    return w->front >= 0 && window_shown(w);
}

// The resize corner: the frame there and a bit around it, not the contents
static int at_grip(const window_t *w, int x, int y) {
    if(!window_resizable(w) || !window_decorated(w) || w->maximized || w->tiled)
        return 0;
    int right = w->x + w->w + BORDER, bottom = w->y + w->h + BORDER;
    return x >= right - GRIP && x < right + GRIP_OUT && y >= bottom - GRIP && y < bottom + GRIP_OUT &&
           (x >= w->x + w->w || y >= w->y + w->h);
}

int window_accepts_pointer(const window_t *w, int x, int y) {
    if(!w->input_region_set) return 1;
    for(int i=0; i<w->input_region_count; i++) {
        gui_rect_t r = w->input_regions[i];
        if(x >= r.x && y >= r.y && x < r.x+r.w && y < r.y+r.h) return 1;
    }
    return 0;
}

int window_at(int x, int y, int *part) {
    for(int layer = LAYER_COUNT - 1; layer >= 0; layer--) {
        for(int k = desk.count - 1; k >= 0; k--) {
            const window_t *w = &desk.win[desk.order[k]];
            if(window_layer(w->role) != layer || !window_drawn(w))
                continue;
            gui_rect_t f = window_frame(w);
            if(at_grip(w, x, y))
                *part = AT_GRIP;
            else if(x < f.x || x >= f.x + f.w || y < f.y || y >= f.y + f.h)
                continue;
            else if(x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h) {
                if(!window_accepts_pointer(w, x-w->x, y-w->y)) continue;
                *part = AT_CONTENT;
            }
            else if(y < w->y && y >= w->y - TITLE_H) {
                *part = AT_TITLE;
                for(int n = 0; n < window_boxes(w); n++)
                    if(x >= window_box_x(w, n) && x < window_box_x(w, n) + CLOSE_W)
                        *part = n == 0 ? AT_CLOSE : n == 1 && window_resizable(w) ? AT_MAX : AT_MIN;
            } else
                *part = AT_FRAME;
            return desk.order[k];
        }
    }
    *part = AT_NONE;
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Relations. The loops are bounded: parents are always older surfaces       */
/* ------------------------------------------------------------------------- */

int window_popup_root(int i) {
    while(i >= 0 && desk.win[i].role == GUI_ROLE_POPUP)
        i = desk.win[i].parent;
    return i;
}

int window_dialog_root(int i) {
    while(i >= 0 && desk.win[i].role == GUI_ROLE_DIALOG)
        i = desk.win[i].parent;
    return i;
}

int window_owner_of(int i) {
    while(i >= 0 && (desk.win[i].role == GUI_ROLE_POPUP || desk.win[i].role == GUI_ROLE_DIALOG))
        i = desk.win[i].parent;
    return i;
}

int window_popup_of(int surface, int popup) {
    while(popup >= 0 && popup != surface)
        popup = desk.win[popup].role == GUI_ROLE_POPUP ? desk.win[popup].parent : -1;
    return popup >= 0;
}

// The topmost shown dialog of i, then the topmost of that one...
int window_modal(int i) {
    int d = -1;
    while(i >= 0) {
        int next = -1;
        for(int k = desk.count - 1; k >= 0 && next < 0; k--) {
            const window_t *w = &desk.win[desk.order[k]];
            if(w->role == GUI_ROLE_DIALOG && w->parent == i && window_shown(w))
                next = desk.order[k];
        }
        if(next >= 0)
            d = next;
        i = next;
    }
    return d;
}

/* ------------------------------------------------------------------------- */
/* Stacking                                                                  */
/* ------------------------------------------------------------------------- */

int window_order_pos(int i) {
    for(int k = 0; k < desk.count; k++)
        if(desk.order[k] == i)
            return k;
    return -1;
}

void window_order_append(int i) {
    desk.order[desk.count++] = i;
    scene_window_attach(i);
}

void window_order_remove(int i) {
    int k = window_order_pos(i);
    if(k < 0)
        return;
    memmove(&desk.order[k], &desk.order[k + 1], (desk.count - k - 1) * sizeof(desk.order[0]));
    desk.count--;
    scene_window_detach(i);
    if(!desk.win[i].used) scene_window_destroy(i);
}

void window_order_place(int i, int pos) {
    window_order_remove(i);
    memmove(&desk.order[pos + 1], &desk.order[pos], (desk.count - pos) * sizeof(desk.order[0]));
    desk.order[pos] = i;
    desk.count++;
    scene_window_attach(i);
}
