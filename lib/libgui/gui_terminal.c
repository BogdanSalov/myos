#include <gui_terminal.h>

const uint32_t gui_terminal_palette[16] = {
    0x181C22, 0xCC4444, 0x44AA44, 0xCCAA33, 0x4477CC, 0xAA55AA, 0x33AAAA, 0xD0D0D0,
    0x606870, 0xFF6666, 0x66DD66, 0xFFDD55, 0x77AAFF, 0xDD88DD, 0x66DDDD, 0xFFFFFF,
};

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
    if(cell.ch && cell.ch != ' ' && gui_canvas_clip_push(canvas, x, y, w, h) == 0) {
        char utf8[5];
        int n = utf8_encode(cell.ch, utf8);
        if(n > 0 && n < (int)sizeof(utf8)) {
            utf8[n] = 0;
            gui_canvas_text(canvas, x, y, utf8, fg, scale);
        }
        gui_canvas_clip_pop(canvas);
    }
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
