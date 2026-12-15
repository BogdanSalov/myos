#include <lib/gui_text.h>
#include <lib/gui_font.h>
#include <font.h>
#include <libsys.h>
#include <lib/font8x8.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>

static uint32_t utf8_next(const unsigned char **cursor) {
    const unsigned char *s = *cursor;
    uint32_t cp;
    if(!*s) return 0;
    if(s[0] < 0x80) {
        *cursor = s + 1;
        return s[0];
    }
    if(s[0] >= 0xc2 && s[0] <= 0xdf && (s[1] & 0xc0) == 0x80) {
        cp = ((uint32_t)(s[0] & 0x1f) << 6) | (s[1] & 0x3f);
        *cursor = s + 2;
        return cp;
    }
    if(s[0] >= 0xe0 && s[0] <= 0xef &&
       s[1] && (s[1] & 0xc0) == 0x80 && s[2] &&
       (s[2] & 0xc0) == 0x80 &&
       !(s[0] == 0xe0 && s[1] < 0xa0) &&
       !(s[0] == 0xed && s[1] >= 0xa0)) {
        cp = ((uint32_t)(s[0] & 0x0f) << 12) |
             ((uint32_t)(s[1] & 0x3f) << 6) | (s[2] & 0x3f);
        *cursor = s + 3;
        return cp;
    }
    if(s[0] >= 0xf0 && s[0] <= 0xf4 &&
       s[1] && (s[1] & 0xc0) == 0x80 && s[2] &&
       (s[2] & 0xc0) == 0x80 && s[3] &&
       (s[3] & 0xc0) == 0x80 &&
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

static int scaled_advance(const font_ot_face_t *face, uint16_t glyph,
                          uint32_t pixel_size) {
    font_ot_metrics_t metrics;
    uint64_t advance;
    if(font_ot_get_metrics(face, glyph, &metrics) != FONT_OT_OK ||
       !face->units_per_em)
        return 0;
    advance = ((uint64_t)metrics.advance_width * pixel_size +
               face->units_per_em / 2) / face->units_per_em;
    return advance > INT_MAX ? INT_MAX : (int)advance;
}

/*
 * GUI text defaults to the first installed TrueType face from fontd.  The
 * 8x8 bitmap remains a fallback for early boot, missing fonts and unsupported
 * font files; callers keep the same API and do not depend on fontd directly.
 */
static gui_font_t *system_font;
static int system_font_attempted;
static int system_font_draw_failure_logged;

static int load_system_font(void) {
    mx_handle_t root = MX_HANDLE_INVALID;
    mx_handle_t vmo = MX_HANDLE_INVALID;
    font_client_t client = { MX_HANDLE_INVALID };
    font_info_t page[FONT_PAGE_SIZE];
    uint32_t start = 0, count = 0, total = 0, next = UINT32_MAX;
    mx_status_t status;

    if(system_font || system_font_attempted)
        return system_font != 0;
    fprintf(stderr, "gui_text: looking up system font service\n");
    status = mx_svc_root(&root);
    if(status != MX_OK) {
        fprintf(stderr, "gui_text: mx_svc_root failed (%d)\n", status);
        return 0;
    }
    status = font_connect(root, &client);
    mx_handle_close(root);
    if(status != MX_OK) {
        fprintf(stderr, "gui_text: font_connect failed (%d)\n", status);
        return 0;
    }
    fprintf(stderr, "gui_text: connected to fontd\n");
    system_font_attempted = 1;

    do {
        status = font_list(&client, start, page, FONT_PAGE_SIZE,
                           &count, &total, &next);
        if(status != MX_OK) {
            fprintf(stderr, "gui_text: font_list(start=%u) failed (%d)\n",
                    start, status);
            break;
        }
        fprintf(stderr, "gui_text: font_list returned %u/%u entries (next=%u)\n",
                count, total, next);
        for(uint32_t i = 0; i < count; i++) {
            fprintf(stderr, "gui_text: candidate '%s' format=%u id=%llu size=%llu\n",
                    page[i].filename, page[i].format,
                    (unsigned long long)page[i].id,
                    (unsigned long long)page[i].size);
            if(page[i].format != FONT_FORMAT_TTF) {
                fprintf(stderr, "gui_text: skipping '%s': not TTF\n",
                        page[i].filename);
                continue;
            }
            status = font_open(&client, page[i].id, &vmo, 0);
            if(status != MX_OK) {
                fprintf(stderr, "gui_text: font_open('%s') failed (%d)\n",
                        page[i].filename, status);
                continue;
            }
            fprintf(stderr, "gui_text: font_open('%s') returned VMO\n",
                    page[i].filename);
            int create_status = gui_font_create_from_vmo(&system_font, vmo, 12);
            if(create_status != GUI_FONT_OK) {
                fprintf(stderr, "gui_text: gui_font_create_from_vmo('%s') failed (%d)\n",
                        page[i].filename, create_status);
                system_font = 0;
            } else {
                fprintf(stderr, "gui_text: loaded system font '%s' at 12px\n",
                        page[i].filename);
            }
            mx_handle_close(vmo);
            vmo = MX_HANDLE_INVALID;
            if(system_font)
                break;
        }
        if(system_font || next == UINT32_MAX || count == 0)
            break;
        start = next;
    } while(start < total);

    if(vmo != MX_HANDLE_INVALID)
        mx_handle_close(vmo);
    font_disconnect(&client);
    if(!system_font)
        fprintf(stderr, "gui_text: no usable system font; using 8x8 fallback\n");
    return system_font != 0;
}

int gui_system_font_available(void) {
    return load_system_font();
}

int gui_system_font_draw(gui_canvas_t *canvas, int x, int baseline,
                         const char *utf8, uint32_t color, uint32_t pixel_size) {
    if(!canvas || !utf8 || !pixel_size || !load_system_font())
        return -1;
    if(gui_font_set_size(system_font, pixel_size) != GUI_FONT_OK)
        return -1;
    return gui_font_draw(system_font, canvas, x, baseline, utf8, color);
}

static int text_pixel_size(int scale) {
    if(scale < 1) scale = 1;
    if(scale > 256) scale = 256;
    return scale * 12;
}

int gui_text_width(const char *text, int scale) {
    if(!text) return 0;
    int size = text_pixel_size(scale);
    if(load_system_font() &&
       gui_font_set_size(system_font, (uint32_t)size) == GUI_FONT_OK)
        return gui_font_width(system_font, text);
    if(scale < 1) scale = 1;
    if(scale > 256) scale = 256;
    int64_t width = 0;
    while(*text++) {
        width += 8 * (int64_t)scale;
        if(width > INT_MAX) return INT_MAX;
    }
    return (int)width;
}


int gui_text_width_px(const char *text, uint32_t pixel_size) {
    if(!text || !pixel_size) return 0;
    if(load_system_font() &&
       gui_font_set_size(system_font, pixel_size) == GUI_FONT_OK)
        return gui_font_width(system_font, text);
    uint64_t width = 0;
    for(const unsigned char *p = (const unsigned char *)text; *p; p++) {
        width += pixel_size;
        if(width > INT_MAX) return INT_MAX;
    }
    return (int)width;
}

/* The bitmap fallback scales its 8x8 source glyph to an exact
 * pixel_size-by-pixel_size cell, including non-multiples of eight. */
static int draw_bitmap_text_px(gui_canvas_t *canvas, int x, int y,
                               const char *text, uint32_t color,
                               uint32_t pixel_size) {
    int64_t pen = x;
    for(const unsigned char *p = (const unsigned char *)text; *p; p++) {
        const unsigned char *glyph = font8x8[*p & 0x7f];
        for(uint32_t dy = 0; dy < pixel_size; dy++) {
            unsigned src_y = (unsigned)(((uint64_t)dy * 8u) / pixel_size);
            for(uint32_t dx = 0; dx < pixel_size; dx++) {
                unsigned src_x = (unsigned)(((uint64_t)dx * 8u) / pixel_size);
                if(glyph[src_y] & (0x80u >> src_x)) {
                    int64_t px = pen + dx, py = (int64_t)y + dy;
                    if(px >= INT_MIN && px <= INT_MAX &&
                       py >= INT_MIN && py <= INT_MAX)
                        gui_canvas_pixel(canvas, (int)px, (int)py, color);
                }
            }
        }
        pen += pixel_size;
        if(pen > INT_MAX) return INT_MAX;
    }
    return (int)pen;
}

int gui_canvas_text_px(gui_canvas_t *canvas, int x, int y, const char *text,
                       uint32_t color, uint32_t pixel_size) {
    int result;
    if(!canvas || !text || !pixel_size || pixel_size > INT_MAX ||
       y > INT_MAX - (int)pixel_size)
        return x;
    result = gui_system_font_draw(canvas, x, y + (int)pixel_size,
                                  text, color, pixel_size);
    if(result >= 0) return result;
    if(!system_font_draw_failure_logged) {
        fprintf(stderr, "gui_text: system font draw failed (%d); using bitmap fallback\\n",
                result);
        system_font_draw_failure_logged = 1;
    }
    return draw_bitmap_text_px(canvas, x, y, text, color, pixel_size);
}

int gui_canvas_text_clipped_px(gui_canvas_t *canvas, int x, int y, int max_width,
                               const char *text, uint32_t color,
                               uint32_t pixel_size) {
    int result;
    if(!canvas || !text || max_width <= 0 || !pixel_size ||
       pixel_size > INT_MAX)
        return x;
    if(gui_canvas_clip_push(canvas, x, y, max_width, (int)pixel_size) < 0)
        return x;
    result = gui_canvas_text_px(canvas, x, y, text, color, pixel_size);
    gui_canvas_clip_pop(canvas);
    return result;
}

int gui_canvas_text(gui_canvas_t *canvas, int x, int y, const char *text,
                    uint32_t color, int scale) {
    if(!text || !canvas) return x;
    int size = text_pixel_size(scale);
    int font_result = gui_system_font_draw(canvas, x, y + size, text, color,
                                           (uint32_t)size);
    if(font_result >= 0)
        return font_result;
    if(!system_font_draw_failure_logged) {
        fprintf(stderr, "gui_text: system font draw failed (%d); switching to 8x8 fallback\n",
                font_result);
        system_font_draw_failure_logged = 1;
    }

    if(scale < 1) scale = 1;
    if(scale > 256) scale = 256;
    int64_t px = x;
    for(; *text; text++) {
        const unsigned char *glyph = font8x8[(unsigned char)*text & 0x7f];
        for(int r = 0; r < 8; r++) for(int col = 0; col < 8; col++) {
            if(!(glyph[r] & (0x80 >> col))) continue;
            int64_t gx = px + (int64_t)col * scale;
            int64_t gy = (int64_t)y + (int64_t)r * scale;
            if(gx >= INT_MIN && gx <= INT_MAX && gy >= INT_MIN && gy <= INT_MAX)
                gui_canvas_fill(canvas, (int)gx, (int)gy, scale, scale, color);
        }
        px += (int64_t)8 * scale;
        if(px > INT_MAX) return INT_MAX;
    }
    return (int)px;
}

int gui_canvas_text_clipped(gui_canvas_t *canvas, int x, int y, int max_width,
                            const char *text, uint32_t color, int scale) {
    if(!canvas || !text || max_width <= 0) return x;
    int size = text_pixel_size(scale);
    int height = size;
    if(height <= 0) return x;
    if(gui_canvas_clip_push(canvas, x, y, max_width, height) < 0) return x;
    int result = gui_canvas_text(canvas, x, y, text, color, scale);
    gui_canvas_clip_pop(canvas);
    return result;
}

int gui_text_width_ot(const font_ot_face_t *face, uint32_t pixel_size,
                      const char *utf8) {
    const unsigned char *p = (const unsigned char *)utf8;
    int64_t width = 0;
    if(!face || !face->data || !pixel_size || !utf8) return 0;
    while(*p) {
        uint32_t cp = utf8_next(&p);
        uint16_t glyph = font_ot_glyph_index(face, cp);
        width += scaled_advance(face, glyph, pixel_size);
        if(width > INT_MAX) return INT_MAX;
    }
    return (int)width;
}

static uint32_t blend_rgb(uint32_t dst, uint32_t src, uint8_t alpha) {
    uint32_t inv = 255u - alpha;
    uint32_t r = (((src >> 16) & 255u) * alpha +
                  ((dst >> 16) & 255u) * inv + 127u) / 255u;
    uint32_t g = (((src >> 8) & 255u) * alpha +
                  ((dst >> 8) & 255u) * inv + 127u) / 255u;
    uint32_t b = ((src & 255u) * alpha + (dst & 255u) * inv + 127u) / 255u;
    return (r << 16) | (g << 8) | b;
}

int gui_canvas_text_ot(gui_canvas_t *canvas, int x, int baseline,
                       const char *utf8, uint32_t color, uint32_t pixel_size,
                       const font_ot_face_t *face,
                       font_render_bitmap_t *bitmap,
                       font_render_workspace_t *workspace) {
    const unsigned char *p = (const unsigned char *)utf8;
    int64_t pen = x;
    if(!canvas || !utf8 || !face || !bitmap || !workspace || !pixel_size ||
       !face->data || !canvas->pixels || canvas->clip_depth < 1)
        return x;

    while(*p) {
        uint32_t cp = utf8_next(&p);
        uint16_t glyph = font_ot_glyph_index(face, cp);
        int rc = font_render_glyph(face, glyph, pixel_size, bitmap, workspace);
        if(rc != FONT_RENDER_OK) return pen > INT_MAX ? INT_MAX : (int)pen;

        int64_t gx0 = pen + bitmap->left;
        int64_t gy0 = (int64_t)baseline - bitmap->top;
        for(uint32_t row = 0; row < bitmap->height; row++) {
            int64_t gy = gy0 + row;
            if(gy < INT_MIN || gy > INT_MAX) continue;
            for(uint32_t col = 0; col < bitmap->width; col++) {
                uint8_t alpha = bitmap->pixels[(size_t)row * bitmap->width + col];
                int64_t gx = gx0 + col;
                if(!alpha || gx < INT_MIN || gx > INT_MAX ||
                   gx < 0 || gy < 0 || gx >= canvas->width || gy >= canvas->height)
                    continue;
                gui_rect_t clip = canvas->clip_stack[canvas->clip_depth - 1];
                if(gx < clip.x || gy < clip.y ||
                   gx >= (int64_t)clip.x + clip.w ||
                   gy >= (int64_t)clip.y + clip.h)
                    continue;
                size_t at = (size_t)gy * canvas->stride + (size_t)gx;
                canvas->pixels[at] = blend_rgb(canvas->pixels[at], color, alpha);
            }
        }
        pen += bitmap->advance;
        if(pen > INT_MAX) return INT_MAX;
        if(pen < INT_MIN) return INT_MIN;
    }
    return (int)pen;
}

int gui_canvas_text_ot_clipped(gui_canvas_t *canvas, int x, int baseline,
                               int max_width, const char *utf8, uint32_t color,
                               uint32_t pixel_size, const font_ot_face_t *face,
                               font_render_bitmap_t *bitmap,
                               font_render_workspace_t *workspace) {
    if(!canvas || !utf8 || max_width <= 0) return x;
    if(!pixel_size || !face || !face->units_per_em) return x;
    int64_t height = (int64_t)pixel_size * 2 + 2;
    int64_t clip_y = (int64_t)baseline - height / 2;
    if(height > INT_MAX) height = INT_MAX;
    if(clip_y < INT_MIN) clip_y = INT_MIN;
    if(clip_y > INT_MAX) clip_y = INT_MAX;
    if(gui_canvas_clip_push(canvas, x, (int)clip_y,
                            max_width, (int)height) < 0)
        return x;
    int result = gui_canvas_text_ot(canvas, x, baseline, utf8, color,
                                    pixel_size, face, bitmap, workspace);
    gui_canvas_clip_pop(canvas);
    return result;
}
