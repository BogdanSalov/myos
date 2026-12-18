#ifndef GUI_FONT_INTERNAL_H
#define GUI_FONT_INTERNAL_H
#include <gui_font.h>
#include <font_render.h>

gui_font_t *gui_terminal_font(void);
size_t gui_font_fit_dots(const gui_font_t *, const char *, int limit, int suffix_width);
void gui_blend_glyph(gui_canvas_t *, const font_render_bitmap_t *, int64_t x, int64_t y, uint32_t color);
#endif
