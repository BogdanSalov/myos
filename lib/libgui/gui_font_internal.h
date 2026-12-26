#ifndef GUI_FONT_INTERNAL_H
#define GUI_FONT_INTERNAL_H
#include <gui_font.h>

gui_font_t *gui_terminal_font(void);
size_t gui_font_fit_dots(const gui_font_t *, const char *, int limit, int suffix_width);
#endif
