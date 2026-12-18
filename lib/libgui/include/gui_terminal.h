#ifndef GUI_TERMINAL_H
#define GUI_TERMINAL_H

#include <gui_text.h>
#include <vtscreen.h>

extern const uint32_t gui_terminal_palette[16];

enum { GUI_CURSOR_NONE, GUI_CURSOR_BLOCK, GUI_CURSOR_OUTLINE };
void gui_terminal_cell(gui_canvas_t *canvas, int x, int y, int scale,
                       vt_cell_t cell, int cursor);

#endif
