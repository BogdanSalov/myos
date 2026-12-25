#include "compositor_internal.h"

int compositor_layer(int role) {
    switch(role) {
        case GUI_ROLE_DESKTOP: return LAYER_DESKTOP;
        case GUI_ROLE_WINDOW:
        case GUI_ROLE_DIALOG: return LAYER_WINDOW;
        case GUI_ROLE_PANEL: return LAYER_PANEL;
        case GUI_ROLE_POPUP: return LAYER_POPUP;
        default: return -1;
    }
}

static int framed(const window_t *w) {
    return w->role == GUI_ROLE_WINDOW || w->role == GUI_ROLE_DIALOG;
}

int compositor_window_decorated(const window_t *w) {
    return framed(w) && !(w->flags & GUI_FLAG_NODECOR) && !w->fullscreen;
}

int compositor_window_resizable(const window_t *w) {
    return framed(w) && !(w->flags & GUI_FLAG_NORESIZE);
}

void compositor_window_frame_box(const window_t *w, int *x, int *y, int *fw, int *fh) {
    int d = compositor_window_decorated(w);
    *x = w->x - (d ? BORDER : 0);
    *y = w->y - (d ? TITLE_H + BORDER : 0);
    *fw = w->w + (d ? 2 * BORDER : 0);
    *fh = w->h + (d ? TITLE_H + 2 * BORDER : 0);
}

int compositor_window_box_x(const window_t *w, int n) {
    return w->x + w->w - CLOSE_W - 3 - n * (CLOSE_W + 4);
}

int compositor_window_boxes(const window_t *w) {
    int boxes = compositor_window_resizable(w) ? 3 : 2;
    if(w->role == GUI_ROLE_DIALOG) boxes--;
    while(boxes > 0 && compositor_window_box_x(w, boxes - 1) < w->x) boxes--;
    return boxes;
}
