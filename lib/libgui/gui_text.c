#include <gui_text.h>
#include "gui_font_internal.h"
#include <font.h>
#include <libsys.h>
#include <unistd.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* Only the client channel and per-face VMOs are owned by this lookup. */
static gui_font_t *find_font(mx_handle_t registry, int terminal, int tries) {
    font_client_t client = { MX_HANDLE_INVALID };
    for(int i = 1; ; i++) {
        mx_status_t status = font_connect(registry, &client);
        if(status == MX_OK) break;
        if(status != MX_ERR_NOT_FOUND || i >= tries) return NULL;
        usleep(10000);
    }
    font_info_t page[FONT_PAGE_SIZE];
    uint32_t start = 0, count, total, next;
    gui_font_t *best = NULL;
    int score = -1, gone = 0;
    do {
        if(font_list(&client, start, page, FONT_PAGE_SIZE, &count, &total, &next) != MX_OK)
            break;
        for(uint32_t i = 0; i < count && !gone; i++) {
            mx_handle_t vmo;
            gui_font_t *candidate;
            if(page[i].format != FONT_FORMAT_TTF) continue;
            mx_status_t status = font_open(&client, page[i].id, &vmo, NULL);
            /* An answer that comes too late would be taken for the next one */
            gone = status == MX_ERR_TIMED_OUT || status == MX_ERR_PEER_CLOSED;
            if(status != MX_OK) continue;
            int result = gui_font_create_from_vmo(&candidate, vmo, 12);
            mx_handle_close(vmo);
            if(result != GUI_FONT_OK) continue;
            int rank = gui_font_preference(candidate, terminal);
            if(rank > score) {
                gui_font_destroy(best);
                best = candidate;
                score = rank;
                if(score == 3) break;
            } else {
                gui_font_destroy(candidate);
            }
        }
        if(gone || score == 3 || !count || next <= start) break;
        start = next;
    } while(start < total);
    font_disconnect(&client);
    return best;
}

#define FIRST_TRIES     50          /* fontd may be starting: half a second */
#define RETRY_MIN       MX_SEC(2)
#define RETRY_MAX       MX_SEC(60)

gui_font_t *gui_font_load(mx_handle_t registry, int terminal) {
    return find_font(registry, terminal, FIRST_TRIES);
}

/* A font this process looks for when it first needs it. If there is none it
 * asks again later, less and less often, without waiting for fontd to start */
typedef struct {
    gui_font_t *font;
    int terminal;
    mx_time_t retry;                /* 0: never asked */
    mx_duration_t pause;
} shared_font_t;

static gui_font_t *shared_font(shared_font_t *f) {
    mx_handle_t root;
    if(f->font || (f->retry && mx_clock_get_monotonic() < f->retry)) return f->font;
    if(mx_svc_root(&root) == MX_OK)
        f->font = find_font(root, f->terminal, f->retry ? 1 : FIRST_TRIES);
    if(!f->font && !f->retry)
        fprintf(stderr, "No usable TrueType font in /config/fonts or /assets/fonts\n");
    f->pause = !f->retry ? RETRY_MIN : f->pause < RETRY_MAX / 2 ? f->pause * 2 : RETRY_MAX;
    f->retry = mx_clock_get_monotonic() + f->pause;
    return f->font;
}

static shared_font_t system_shared, terminal_shared = {.terminal = 1};
#define system_font system_shared.font

static int load_system_font(void) {
    return shared_font(&system_shared) != NULL;
}

gui_font_t *gui_terminal_font(void) {
    return shared_font(&terminal_shared);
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

/* Text boxes start at the top of the em square, the baseline is at
 * y + size; leave room below it for descenders (about a quarter em). */
static int text_box_height(int size) {
    return size + (size + 2) / 3;
}

static int text_pixel_size(int scale) {
    if(scale < 1) scale = 1;
    if(scale > 256) scale = 256;
    return scale * 12;
}

int gui_text_width(const char *text, int scale) {
    return gui_text_width_px(text, text_pixel_size(scale));
}

int gui_text_width_px(const char *text, uint32_t pixel_size) {
    if(!text || !pixel_size || !load_system_font() ||
       gui_font_set_size(system_font, pixel_size) != GUI_FONT_OK)
        return 0;
    return gui_font_width(system_font, text);
}

int gui_canvas_text_px(gui_canvas_t *canvas, int x, int y, const char *text,
                       uint32_t color, uint32_t pixel_size) {
    if(!canvas || !text || !pixel_size || pixel_size > INT_MAX ||
       y > INT_MAX - (int)pixel_size)
        return x;
    int pen = gui_system_font_draw(canvas, x, y + (int)pixel_size,
                                   text, color, pixel_size);
    return pen < 0 ? x : pen;
}

int gui_canvas_text_clipped_px(gui_canvas_t *canvas, int x, int y, int max_width,
                               const char *text, uint32_t color,
                               uint32_t pixel_size) {
    int result;
    if(!canvas || !text || max_width <= 0 || !pixel_size ||
       pixel_size > INT_MAX)
        return x;
    if(gui_canvas_clip_push(canvas, x, y, max_width, text_box_height((int)pixel_size)) < 0)
        return x;
    result = gui_canvas_text_px(canvas, x, y, text, color, pixel_size);
    gui_canvas_clip_pop(canvas);
    return result;
}

int gui_canvas_text(gui_canvas_t *canvas, int x, int y, const char *text,
                    uint32_t color, int scale) {
    return gui_canvas_text_px(canvas, x, y, text, color, text_pixel_size(scale));
}

static int text_intersects_clip(const gui_canvas_t *canvas,
                                int x, int y, int width, int height) {
    if(!canvas || canvas->clip_depth < 1) return 0;
    gui_rect_t clip = canvas->clip_stack[canvas->clip_depth - 1];
    return clip.w > 0 && clip.h > 0 &&
           (int64_t)x + width > clip.x && x < (int64_t)clip.x + clip.w &&
           (int64_t)y + height > clip.y && y < (int64_t)clip.y + clip.h;
}

int gui_canvas_text_clipped(gui_canvas_t *canvas, int x, int y, int max_width,
                            const char *text, uint32_t color, int scale) {
    if(!canvas || !text || max_width <= 0) return x;
    int size = text_pixel_size(scale);
    int height = text_box_height(size);
    if(!text_intersects_clip(canvas, x, y, max_width, height)) return x;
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

        gui_blend_glyph(canvas, bitmap, pen + bitmap->left, (int64_t)baseline - bitmap->top, color);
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

int gui_canvas_text_ellipsized(gui_canvas_t *canvas, int x, int y, int max_width,
                                const char *text, uint32_t color, int scale) {
    if(!text || max_width <= 0 ||
       !text_intersects_clip(canvas, x, y, max_width,
                            text_box_height(text_pixel_size(scale)))) return x;
    if(gui_text_width(text, scale) <= max_width)
        return gui_canvas_text_clipped(canvas, x, y, max_width, text, color, scale);

    const char *suffix = "...";
    int suffix_width;
    while((suffix_width = gui_text_width(suffix, scale)) > max_width) suffix++;
    if(!*suffix) return x;
    size_t low = gui_font_fit_dots(system_font, text, max_width, suffix_width);
    size_t suffix_size = strlen(suffix) + 1;
    if(low > SIZE_MAX - suffix_size) return x;
    char local[128];
    char *line = low + suffix_size <= sizeof(local) ? local : malloc(low + suffix_size);
    if(!line) return gui_canvas_text_clipped(canvas, x, y, max_width, text, color, scale);
    memcpy(line, text, low);
    memcpy(line + low, suffix, suffix_size);
    int pen = gui_canvas_text_clipped(canvas, x, y, max_width, line, color, scale);
    if(line != local) free(line);
    return pen;
}
