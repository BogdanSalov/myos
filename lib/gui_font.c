#include <lib/gui_font.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#define GUI_FONT_CURVE_STEPS 8u

static uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static int64_t floor_div_i64(int64_t n, int64_t d) {
    int64_t q = n / d, r = n % d;
    return r < 0 ? q - 1 : q;
}

static int64_t ceil_div_i64(int64_t n, int64_t d) {
    return -floor_div_i64(-n, d);
}

static uint32_t utf8_next(const unsigned char **cursor) {
    const unsigned char *s = *cursor;
    uint32_t cp;
    if(!*s) return 0;
    if(s[0] < 0x80) {
        *cursor = s + 1;
        return s[0];
    }
    if(s[0] >= 0xc2 && s[0] <= 0xdf &&
       s[1] && (s[1] & 0xc0) == 0x80) {
        cp = ((uint32_t)(s[0] & 0x1f) << 6) | (s[1] & 0x3f);
        *cursor = s + 2;
        return cp;
    }
    if(s[0] >= 0xe0 && s[0] <= 0xef &&
       s[1] && (s[1] & 0xc0) == 0x80 &&
       s[2] && (s[2] & 0xc0) == 0x80 &&
       !(s[0] == 0xe0 && s[1] < 0xa0) &&
       !(s[0] == 0xed && s[1] >= 0xa0)) {
        cp = ((uint32_t)(s[0] & 0x0f) << 12) |
             ((uint32_t)(s[1] & 0x3f) << 6) | (s[2] & 0x3f);
        *cursor = s + 3;
        return cp;
    }
    if(s[0] >= 0xf0 && s[0] <= 0xf4 &&
       s[1] && (s[1] & 0xc0) == 0x80 &&
       s[2] && (s[2] & 0xc0) == 0x80 &&
       s[3] && (s[3] & 0xc0) == 0x80 &&
       !(s[0] == 0xf0 && s[1] < 0x90) &&
       !(s[0] == 0xf4 && s[1] >= 0x90)) {
        cp = ((uint32_t)(s[0] & 7) << 18) |
             ((uint32_t)(s[1] & 0x3f) << 12) |
             ((uint32_t)(s[2] & 0x3f) << 6) | (s[3] & 0x3f);
        *cursor = s + 4;
        return cp;
    }
    *cursor = s + 1;
    return 0xfffd;
}

static int ensure_buffer(void **buffer, size_t *capacity, size_t required) {
    void *next;
    if(required <= *capacity) return GUI_FONT_OK;
    if(required == 0) return GUI_FONT_OK;
    next = realloc(*buffer, required);
    if(!next) return GUI_FONT_E_MEMORY;
    *buffer = next;
    *capacity = required;
    return GUI_FONT_OK;
}

static int prepare_glyph(gui_font_t *font, uint16_t glyph) {
    font_ot_glyph_t info;
    size_t point_capacity, contour_capacity, vertex_capacity;
    uint64_t width, height, bitmap_bytes;
    int64_t left, right, top, bottom;
    int rc;

    /* The parser fills info before returning E_CAPACITY, so this is a
       deliberate metadata-only query and does not need scratch buffers. */
    rc = font_ot_get_glyph(&font->face, glyph, &info, 0, 0, 0, 0);
    if(rc != FONT_OT_E_CAPACITY && rc != FONT_OT_OK)
        return GUI_FONT_E_FONT;

    point_capacity = info.point_count;
    contour_capacity = info.contour_count;
    if(point_capacity > (SIZE_MAX - 1) / GUI_FONT_CURVE_STEPS)
        return GUI_FONT_E_OVERFLOW;
    vertex_capacity = point_capacity * GUI_FONT_CURVE_STEPS + 1;

    rc = ensure_buffer((void **)&font->workspace.points,
                       &font->workspace.point_capacity,
                       point_capacity * sizeof(font_ot_point_t));
    if(rc != GUI_FONT_OK) return rc;
    rc = ensure_buffer((void **)&font->workspace.contour_ends,
                       &font->workspace.contour_capacity,
                       contour_capacity * sizeof(uint16_t));
    if(rc != GUI_FONT_OK) return rc;
    /* contour_vertex_ends is indexed by contour, not by bytes. */
    {
        size_t old_count = font->workspace.contour_vertex_ends ?
                           font->workspace.contour_capacity : 0;
        if(contour_capacity > old_count) {
            size_t *next = realloc(font->workspace.contour_vertex_ends,
                                   contour_capacity * sizeof(size_t));
            if(!next) return GUI_FONT_E_MEMORY;
            font->workspace.contour_vertex_ends = next;
        }
    }
    rc = ensure_buffer((void **)&font->workspace.vertices,
                       &font->workspace.vertex_capacity,
                       vertex_capacity * sizeof(font_render_vertex_t));
    if(rc != GUI_FONT_OK) return rc;

    /* ensure_buffer capacities above are byte counts for point/vertex arrays.
       Convert them back to element counts expected by font_render. */
    font->workspace.point_capacity /= sizeof(font_ot_point_t);
    font->workspace.contour_capacity /= sizeof(uint16_t);
    font->workspace.vertex_capacity /= sizeof(font_render_vertex_t);

    if(!info.point_count || !info.contour_count)
        return GUI_FONT_OK;

    left = floor_div_i64((int64_t)info.x_min * font->pixel_size,
                         font->face.units_per_em);
    right = ceil_div_i64((int64_t)info.x_max * font->pixel_size,
                         font->face.units_per_em);
    top = ceil_div_i64((int64_t)info.y_max * font->pixel_size,
                       font->face.units_per_em);
    bottom = floor_div_i64((int64_t)info.y_min * font->pixel_size,
                           font->face.units_per_em);
    if(right < left || top < bottom || right - left > UINT32_MAX ||
       top - bottom > UINT32_MAX)
        return GUI_FONT_E_OVERFLOW;
    width = (uint64_t)(right - left);
    height = (uint64_t)(top - bottom);
    if(height && width > UINT64_MAX / height)
        return GUI_FONT_E_OVERFLOW;
    bitmap_bytes = width * height;
    if(bitmap_bytes > SIZE_MAX)
        return GUI_FONT_E_OVERFLOW;
    return ensure_buffer((void **)&font->bitmap.pixels,
                         &font->bitmap.capacity, (size_t)bitmap_bytes);
}

int gui_font_init(gui_font_t *font, const void *data, size_t size,
                  uint32_t pixel_size) {
    int rc;
    if(!font || !data || !size || !pixel_size)
        return GUI_FONT_E_ARGUMENT;
    memset(font, 0, sizeof(*font));
    font->data = malloc(size);
    if(!font->data) return GUI_FONT_E_MEMORY;
    memcpy(font->data, data, size);
    font->data_size = size;
    rc = font_ot_open(&font->face, font->data, size);
    if(rc != FONT_OT_OK) {
        gui_font_destroy(font);
        return GUI_FONT_E_FONT;
    }
    font->pixel_size = pixel_size;
    return GUI_FONT_OK;
}

int gui_font_set_size(gui_font_t *font, uint32_t pixel_size) {
    if(!font || !font->data || !pixel_size)
        return GUI_FONT_E_ARGUMENT;
    font->pixel_size = pixel_size;
    return GUI_FONT_OK;
}

void gui_font_destroy(gui_font_t *font) {
    if(!font) return;
    free(font->data);
    free(font->workspace.points);
    free(font->workspace.contour_ends);
    free(font->workspace.vertices);
    free(font->workspace.contour_vertex_ends);
    free(font->bitmap.pixels);
    memset(font, 0, sizeof(*font));
}

int gui_font_width(const gui_font_t *font, const char *utf8) {
    const unsigned char *p = (const unsigned char *)utf8;
    int64_t width = 0;
    if(!font || !font->data || !utf8) return 0;
    while(*p) {
        uint16_t glyph = font_ot_glyph_index(&font->face, utf8_next(&p));
        font_ot_metrics_t metrics;
        uint64_t advance;
        if(font_ot_get_metrics(&font->face, glyph, &metrics) != FONT_OT_OK)
            continue;
        advance = ((uint64_t)metrics.advance_width * font->pixel_size +
                   font->face.units_per_em / 2) / font->face.units_per_em;
        width += advance;
        if(width > INT_MAX) return INT_MAX;
    }
    return (int)width;
}

static uint32_t blend_pixel(uint32_t dst, uint32_t src, uint8_t alpha) {
    uint32_t inv = 255u - alpha;
    uint32_t r = (((src >> 16) & 255u) * alpha +
                  ((dst >> 16) & 255u) * inv + 127u) / 255u;
    uint32_t g = (((src >> 8) & 255u) * alpha +
                  ((dst >> 8) & 255u) * inv + 127u) / 255u;
    uint32_t b = ((src & 255u) * alpha + (dst & 255u) * inv + 127u) / 255u;
    return (r << 16) | (g << 8) | b;
}

int gui_font_draw(gui_font_t *font, gui_canvas_t *canvas, int x, int baseline,
                  const char *utf8, uint32_t color) {
    const unsigned char *p = (const unsigned char *)utf8;
    int64_t pen = x;
    if(!font || !font->data || !canvas || !canvas->pixels || !utf8 ||
       canvas->clip_depth < 1)
        return x;

    while(*p) {
        uint16_t glyph = font_ot_glyph_index(&font->face, utf8_next(&p));
        int rc = prepare_glyph(font, glyph);
        if(rc != GUI_FONT_OK)
            return pen > INT_MAX ? INT_MAX : (int)pen;
        rc = font_render_glyph(&font->face, glyph, font->pixel_size,
                               &font->bitmap, &font->workspace);
        if(rc != FONT_RENDER_OK)
            return pen > INT_MAX ? INT_MAX : (int)pen;

        int64_t gx0 = pen + font->bitmap.left;
        int64_t gy0 = (int64_t)baseline - font->bitmap.top;
        for(uint32_t row = 0; row < font->bitmap.height; row++) {
            int64_t gy = gy0 + row;
            if(gy < 0 || gy >= canvas->height) continue;
            for(uint32_t col = 0; col < font->bitmap.width; col++) {
                uint8_t alpha = font->bitmap.pixels[(size_t)row *
                                                     font->bitmap.width + col];
                int64_t gx = gx0 + col;
                if(!alpha || gx < 0 || gx >= canvas->width) continue;
                gui_rect_t clip = canvas->clip_stack[canvas->clip_depth - 1];
                if(gx < clip.x || gy < clip.y ||
                   gx >= (int64_t)clip.x + clip.w ||
                   gy >= (int64_t)clip.y + clip.h)
                    continue;
                size_t at = (size_t)gy * canvas->stride + (size_t)gx;
                canvas->pixels[at] = blend_pixel(canvas->pixels[at], color, alpha);
            }
        }
        pen += font->bitmap.advance;
        if(pen > INT_MAX) return INT_MAX;
        if(pen < INT_MIN) return INT_MIN;
    }
    return (int)pen;
}

int gui_font_draw_clipped(gui_font_t *font, gui_canvas_t *canvas,
                          int x, int baseline, int max_width,
                          const char *utf8, uint32_t color) {
    int result;
    if(!canvas || max_width <= 0 || !utf8)
        return x;
    if(gui_canvas_clip_push(canvas, x, 0, max_width, canvas->height) < 0)
        return x;
    result = gui_font_draw(font, canvas, x, baseline, utf8, color);
    gui_canvas_clip_pop(canvas);
    return result;
}
