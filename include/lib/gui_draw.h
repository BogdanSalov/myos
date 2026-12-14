#ifndef GUI_DRAW_H
#define GUI_DRAW_H
#include <gui_canvas.h>

/* Coordinates are absolute within the canvas; stride is in pixels. */
int gui_canvas_init(gui_canvas_t *c, uint32_t *pixels, int width, int height, int stride);
void gui_canvas_clip_reset(gui_canvas_t *c);
int gui_canvas_clip_push(gui_canvas_t *c, int x, int y, int w, int h);
int gui_canvas_clip_pop(gui_canvas_t *c);
void gui_canvas_pixel(gui_canvas_t *c, int x, int y, uint32_t color);
void gui_canvas_fill(gui_canvas_t *c, int x, int y, int w, int h, uint32_t color);
void gui_canvas_rect(gui_canvas_t *c, int x, int y, int w, int h, uint32_t color);
void gui_canvas_line(gui_canvas_t *c, int x0, int y0, int x1, int y1, uint32_t color);
/* Blit opaque pixels; supports overlapping source/destination rectangles. */
void gui_canvas_blit(gui_canvas_t *dst, int dx, int dy,
                     const gui_canvas_t *src, int sx, int sy, int w, int h);
int gui_canvas_text(gui_canvas_t *c, int x, int y, const char *s, uint32_t color, int scale);
#endif
