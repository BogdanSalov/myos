#ifndef GUI_TEXT_H
#define GUI_TEXT_H
#include <lib/gui_draw.h>

int gui_text_width(const char *text, int scale);
int gui_canvas_text(gui_canvas_t *canvas, int x, int y, const char *text, uint32_t color, int scale);
int gui_canvas_text_clipped(gui_canvas_t *canvas, int x, int y, int max_width,
                            const char *text, uint32_t color, int scale);
#endif
