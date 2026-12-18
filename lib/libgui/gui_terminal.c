#include <gui_terminal.h>
#include "gui_font_internal.h"

const uint32_t gui_terminal_palette[16] = {
    0x181C22, 0xCC4444, 0x44AA44, 0xCCAA33, 0x4477CC, 0xAA55AA, 0x33AAAA, 0xD0D0D0,
    0x606870, 0xFF6666, 0x66DD66, 0xFFDD55, 0x77AAFF, 0xDD88DD, 0x66DDDD, 0xFFFFFF,
};

void gui_terminal_glyph(gui_font_t *font, gui_canvas_t *canvas, int x, int y,
                         int scale, uint32_t cp, uint32_t color) {
    if(!font || !cp || cp == ' ' || scale < 1 || scale > 256) return;
    char text[5];
    int n = utf8_encode(cp, text);
    text[n] = 0;
    int w = 8 * scale;
    if(gui_font_set_size(font, 12 * scale) != GUI_FONT_OK) return;
    int width = gui_font_width(font, text);
    if(width > w) {
        /* A proportional face may be the only one with Ukrainian glyphs. */
        int size = 12 * scale * w / width;
        if(gui_font_set_size(font, size > 0 ? size : 1) != GUI_FONT_OK) return;
        width = gui_font_width(font, text);
    }
    if(gui_canvas_clip_push(canvas, x, y, w, 14 * scale) < 0) return;
    gui_font_draw(font, canvas, x + (w - width) / 2, y + 11 * scale, text, color);
    gui_canvas_clip_pop(canvas);
}

void gui_terminal_cell(gui_canvas_t *canvas, int x, int y, int scale,
                       vt_cell_t cell, int cursor) {
    if(scale < 1 || scale > 256) return;
    int w = 8 * scale, h = 14 * scale;
    uint32_t fg = gui_terminal_palette[cell.fg & 15];
    uint32_t bg = gui_terminal_palette[cell.bg & 15];
    if(!!(cell.attr & VT_REVERSE) != (cursor == GUI_CURSOR_BLOCK)) {
        uint32_t tmp = fg; fg = bg; bg = tmp;
    }
    gui_canvas_fill(canvas, x, y, w, h, bg);
    if(cell.ch && cell.ch != ' ')
        gui_terminal_glyph(gui_terminal_font(), canvas, x, y, scale, cell.ch, fg);
    if(cell.attr & VT_UNDERLINE)
        gui_canvas_fill(canvas, x, y + h - scale, w, scale, fg);
    if(cursor == GUI_CURSOR_OUTLINE) {
        uint32_t color = gui_terminal_palette[VT_DEF_FG];
        gui_canvas_fill(canvas, x, y, w, scale, color);
        gui_canvas_fill(canvas, x, y + h - scale, w, scale, color);
        gui_canvas_fill(canvas, x, y, scale, h, color);
        gui_canvas_fill(canvas, x + w - scale, y, scale, h, color);
    }
}
