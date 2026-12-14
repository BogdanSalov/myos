#include <lib/gui_text.h>
#include <lib/font8x8.h>

int gui_text_width(const char *text, int scale) {
    if(!text) return 0;
    if(scale < 1) scale = 1;
    int64_t width = 0;
    while(*text++) {
        width += 8 * (int64_t)scale;
        if(width > 2147483647) return 2147483647;
    }
    return (int)width;
}

int gui_canvas_text(gui_canvas_t *canvas, int x, int y, const char *text, uint32_t color, int scale) {
    if(!text || !canvas) return x;
    if(scale < 1) scale = 1;
    int64_t px = x;
    for(; *text; text++) {
        const unsigned char *glyph = font8x8[(unsigned char)*text & 0x7f];
        for(int r = 0; r < 8; r++) for(int col = 0; col < 8; col++) {
            if(!(glyph[r] & (0x80 >> col))) continue;
            int64_t gx = px + (int64_t)col * scale;
            int64_t gy = (int64_t)y + (int64_t)r * scale;
            if(gx >= -2147483647LL-1 && gx <= 2147483647LL &&
               gy >= -2147483647LL-1 && gy <= 2147483647LL)
                gui_canvas_fill(canvas, (int)gx, (int)gy, scale, scale, color);
        }
        px += (int64_t)8 * scale;
        if(px > 2147483647LL) return 2147483647;
    }
    return (int)px;
}

int gui_canvas_text_clipped(gui_canvas_t *canvas, int x, int y, int max_width,
                            const char *text, uint32_t color, int scale) {
    if(!canvas || !text || max_width <= 0) return x;
    if(scale < 1) scale = 1;
    int64_t height = (int64_t)8 * scale;
    if(height > 2147483647) height = 2147483647;
    if(gui_canvas_clip_push(canvas, x, y, max_width, (int)height) < 0) return x;
    int result = gui_canvas_text(canvas, x, y, text, color, scale);
    gui_canvas_clip_pop(canvas);
    return result;
}
