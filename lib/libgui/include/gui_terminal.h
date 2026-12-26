#ifndef GUI_TERMINAL_H
#define GUI_TERMINAL_H

#include <gui_text.h>
#include <gui_font.h>
#include <vtscreen.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const uint32_t gui_terminal_palette[16];

enum { GUI_CURSOR_NONE, GUI_CURSOR_BLOCK, GUI_CURSOR_OUTLINE };
/* Draw the foreground of one fixed-width terminal cell. */
void gui_terminal_glyph(gui_font_t *font, gui_canvas_t *canvas, int x, int y,
                         int scale, uint32_t cp, uint32_t color);
void gui_terminal_cell(gui_canvas_t *canvas, int x, int y, int scale,
                       vt_cell_t cell, int cursor);

#ifdef __cplusplus
}
#endif

#endif
