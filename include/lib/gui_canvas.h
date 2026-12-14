#ifndef GUI_CANVAS_H
#define GUI_CANVAS_H

#include "../types.h"

#define GUI_CLIP_MAX 16
typedef struct { int x, y, w, h; } gui_rect_t;

typedef struct {
    uint32_t *pixels;
    int width, height, stride;
    gui_rect_t clip_stack[GUI_CLIP_MAX];
    int clip_depth;
} gui_canvas_t;

#endif
