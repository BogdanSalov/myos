#include "gui_font_internal.h"
#include <font_ot.h>
#include <font_render.h>
#include <sys/mman.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <time.h>

#define GUI_FONT_CURVE_STEPS 64u
#define GUI_GLYPH_CACHE_SIZE 256u
#define CACHE_WAYS 4u
#define GUI_GLYPH_CACHE_MAX_BYTES (1024u * 1024u)

static gui_font_profile_t gui_profile;
static int profile_enabled;

void gui_font_profile_enable(int enabled) {
    profile_enabled = enabled != 0;
}


static uint64_t profile_now_ns(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

void gui_font_profile_read(gui_font_profile_t *out) {
    if(out) *out = gui_profile;
}

void gui_font_profile_reset(void) {
    memset(&gui_profile, 0, sizeof(gui_profile));
}

typedef struct {
    uint16_t glyph;
    uint32_t size;
    uint64_t last_use;
    font_render_bitmap_t bitmap;
} gui_cached_glyph_t;

struct gui_font {
    uint8_t *data;
    size_t data_size;
    font_ot_face_t face;
    uint32_t pixel_size;
    font_render_workspace_t workspace;
    font_render_bitmap_t bitmap;
    uint64_t clock;
    gui_cached_glyph_t cache[GUI_GLYPH_CACHE_SIZE];
};

static int64_t floor_div_i64(int64_t n, int64_t d) {
    int64_t q = n / d, r = n % d;
    return r < 0 ? q - 1 : q;
}
static int64_t ceil_div_i64(int64_t n, int64_t d) {
    return -floor_div_i64(-n, d);
}

static int64_t scale_font_units_wide(int64_t units, uint32_t pixel_size,
                                     uint16_t units_per_em) {
    int64_t value;
    int64_t half = units_per_em / 2;
    if(pixel_size && units>INT64_MAX/(int64_t)pixel_size) return INT64_MAX;
    if(pixel_size && units<INT64_MIN/(int64_t)pixel_size) return INT64_MIN;
    value=units*(int64_t)pixel_size;
    if(value < 0)
        return -((-value + half) / units_per_em);
    return (value + half) / units_per_em;
}

static uint32_t utf8_next(const unsigned char **cursor) {
    const unsigned char *s = *cursor;
    uint32_t cp;
    if(!*s) return 0;
    if(s[0] < 0x80) { *cursor = s + 1; return s[0]; }
    if(s[0] >= 0xc2 && s[0] <= 0xdf &&
       s[1] && (s[1] & 0xc0) == 0x80) {
        cp = ((uint32_t)(s[0] & 0x1f) << 6) | (s[1] & 0x3f);
        *cursor = s + 2; return cp;
    }
    if(s[0] >= 0xe0 && s[0] <= 0xef &&
       s[1] && (s[1] & 0xc0) == 0x80 &&
       s[2] && (s[2] & 0xc0) == 0x80 &&
       !(s[0] == 0xe0 && s[1] < 0xa0) &&
       !(s[0] == 0xed && s[1] >= 0xa0)) {
        cp = ((uint32_t)(s[0] & 15) << 12) |
             ((uint32_t)(s[1] & 63) << 6) | (s[2] & 63);
        *cursor = s + 3; return cp;
    }
    if(s[0] >= 0xf0 && s[0] <= 0xf4 &&
       s[1] && (s[1] & 0xc0) == 0x80 &&
       s[2] && (s[2] & 0xc0) == 0x80 &&
       s[3] && (s[3] & 0xc0) == 0x80 &&
       !(s[0] == 0xf0 && s[1] < 0x90) &&
       !(s[0] == 0xf4 && s[1] >= 0x90)) {
        cp = ((uint32_t)(s[0] & 7) << 18) |
             ((uint32_t)(s[1] & 63) << 12) |
             ((uint32_t)(s[2] & 63) << 6) | (s[3] & 63);
        *cursor = s + 4; return cp;
    }
    *cursor = s + 1;
    return 0xfffd;
}

/* Score actual cmap coverage and advances, independent of the filename. */
int gui_font_preference(const gui_font_t *font, int terminal) {
    static const char alphabet[] =
        "АБВГҐДЕЄЖЗИІЇЙКЛМНОПРСТУФХЦЧШЩЬЮЯ"
        "абвгґдеєжзиіїйклмнопрстуфхцчшщьюя";
    const unsigned char *p = (const unsigned char *)alphabet;
    int ukrainian = 1, mono = 1;
    uint16_t advance = 0;
    for(unsigned cp = 32; cp < 127 || *p; cp++) {
        uint32_t code = cp < 127 ? cp : utf8_next(&p);
        uint16_t glyph = font_ot_glyph_index(&font->face, code);
        font_ot_metrics_t metrics;
        if(!glyph || font_ot_get_metrics(&font->face, glyph, &metrics) != FONT_OT_OK) {
            if(cp < 127) return -1;
            ukrainian = 0;
            continue;
        }
        if(cp == 32) advance = metrics.advance_width;
        if(metrics.advance_width != advance) mono = 0;
    }
    return 2 * ukrainian + (mono == terminal);
}

static int ensure_array(void **buffer, size_t *capacity,
                        size_t required, size_t element_size) {
    void *next;
    if(required <= *capacity) return GUI_FONT_OK;
    if(required == 0) return GUI_FONT_OK;
    if(required > SIZE_MAX / element_size) return GUI_FONT_E_OVERFLOW;
    next = realloc(*buffer, required * element_size);
    if(!next) return GUI_FONT_E_MEMORY;
    *buffer = next;
    *capacity = required;
    gui_profile.workspace_growths++;
    gui_profile.workspace_bytes += required * element_size;
    return GUI_FONT_OK;
}

static int prepare_glyph(gui_font_t *font, uint16_t glyph) {
    font_ot_glyph_t info;
    size_t points = 64, contours = 16, vertices;
    uint64_t width, height, bitmap_bytes;
    int64_t left, right, top, bottom;
    int rc;

    /* Composite outlines have no cheap point-count header. Grow caller-owned
     * scratch arrays until the bounded recursive parser can expand the glyph. */
    for(;;) {
        rc = ensure_array((void **)&font->workspace.points,
                          &font->workspace.point_capacity,
                          points, sizeof(font_ot_point_t));
        if(rc != GUI_FONT_OK) return rc;
        rc = ensure_array((void **)&font->workspace.contour_ends,
                          &font->workspace.contour_capacity,
                          contours, sizeof(uint16_t));
        if(rc != GUI_FONT_OK) return rc;
        rc = ensure_array((void **)&font->workspace.contour_vertex_ends,
                          &font->workspace.contour_vertex_capacity,
                          contours, sizeof(size_t));
        if(rc != GUI_FONT_OK) return rc;
        rc = font_ot_get_glyph(&font->face, glyph, &info,
                               font->workspace.points, points,
                               font->workspace.contour_ends, contours);
        if(rc == FONT_OT_OK) break;
        if(rc != FONT_OT_E_CAPACITY) return GUI_FONT_E_FONT;
        if(points >= 65535u && contours >= 65535u)
            return GUI_FONT_E_OVERFLOW;
        points = points > 32767u ? 65535u : points * 2u;
        contours = contours > 32767u ? 65535u : contours * 2u;
    }

    vertices = (size_t)info.point_count * (size_t)GUI_FONT_CURVE_STEPS + 1u;
    rc = ensure_array((void **)&font->workspace.vertices,
                      &font->workspace.vertex_capacity,
                      vertices, sizeof(font_render_vertex_t));
    if(rc != GUI_FONT_OK) return rc;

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
    return ensure_array((void **)&font->bitmap.pixels,
                        &font->bitmap.capacity,
                        bitmap_bytes ? (size_t)bitmap_bytes : 1, 1);
}

int gui_font_create(gui_font_t **out, const void *data, size_t size,
                    uint32_t pixel_size) {
    gui_font_t *font;
    if(!out || !data || !size || !pixel_size)
        return GUI_FONT_E_ARGUMENT;
    *out = 0;
    font = calloc(1, sizeof(*font));
    if(!font) return GUI_FONT_E_MEMORY;
    font->data = malloc(size);
    if(!font->data) { free(font); return GUI_FONT_E_MEMORY; }
    memcpy(font->data, data, size);
    font->data_size = size;
    if(font_ot_open(&font->face, font->data, size) != FONT_OT_OK) {
        gui_font_destroy(font);
        return GUI_FONT_E_FONT;
    }
    font->pixel_size = pixel_size;
    *out = font;
    return GUI_FONT_OK;
}

int gui_font_create_from_vmo(gui_font_t **out, mx_handle_t vmo,
                             uint32_t pixel_size) {
    uint64_t size = 0;
    void *mapping = 0;
    mx_status_t status;
    int rc;
    if(!out || vmo == MX_HANDLE_INVALID || !pixel_size)
        return GUI_FONT_E_ARGUMENT;
    *out = 0;
    status = mx_vmo_get_size(vmo, &size);
    if(status != MX_OK || !size || (uint64_t)(size_t)size != size)
        return status == MX_OK ? GUI_FONT_E_ARGUMENT : GUI_FONT_E_FONT;
    status = mx_vmo_map(vmo, 0, 0, size, MX_VM_PERM_READ, &mapping);
    if(status != MX_OK || !mapping)
        return GUI_FONT_E_FONT;
    rc = gui_font_create(out, mapping, (size_t)size, pixel_size);
    munmap(mapping, (size_t)size);
    return rc;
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
    free(font->workspace.contour_vertex_ends);
    free(font->workspace.vertices);
    free(font->bitmap.pixels);
    for(size_t i = 0; i < GUI_GLYPH_CACHE_SIZE; i++)
        free(font->cache[i].bitmap.pixels);
    memset(font, 0, sizeof(*font));
    free(font);
}

static int64_t pair_width(const gui_font_t *font, uint16_t left, uint16_t right) {
    font_ot_pair_adjustment_t pair = {0};
    (void)font_ot_get_pair_adjustment(&font->face, left, right, &pair);
    return scale_font_units_wide((int64_t)pair.first.x_advance + pair.second.x_advance,
                                 font->pixel_size, font->face.units_per_em);
}

static int measure(const gui_font_t *font, const char *text, int limit,
                   int suffix_width, size_t *fit) {
    const unsigned char *start = (const unsigned char *)text, *p = start;
    uint16_t previous = 0;
    uint16_t dot = fit ? font_ot_glyph_index(&font->face, '.') : 0;
    int64_t width = 0;
    while(*p) {
        int first = p == start;
        uint16_t glyph = font_ot_glyph_index(&font->face, utf8_next(&p));
        font_ot_metrics_t metrics;
        if(!first) width += pair_width(font, previous, glyph);
        if(font_ot_get_metrics(&font->face, glyph, &metrics) == FONT_OT_OK)
            width += ((uint64_t)metrics.advance_width * font->pixel_size +
                      font->face.units_per_em / 2) / font->face.units_per_em;
        if(width > INT_MAX) return INT_MAX;
        if(width < INT_MIN) return INT_MIN;
        if(fit && width + pair_width(font, glyph, dot) + suffix_width <= limit)
            *fit = p - start;
        previous = glyph;
    }
    return (int)width;
}

int gui_font_width(const gui_font_t *font, const char *utf8) {
    if(!font || !font->data || !utf8) return 0;
    return measure(font, utf8, 0, 0, NULL);
}

size_t gui_font_fit_dots(const gui_font_t *font, const char *text, int limit, int suffix_width) {
    size_t fit = 0;
    if(font && text) measure(font, text, limit, suffix_width, &fit);
    return fit;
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

void gui_blend_glyph(gui_canvas_t *canvas, const font_render_bitmap_t *bitmap,
                     int64_t x, int64_t y, uint32_t color) {
    gui_rect_t clip = canvas->clip_stack[canvas->clip_depth - 1];
    int64_t left = clip.x < 0 ? 0 : clip.x, top = clip.y < 0 ? 0 : clip.y;
    int64_t right = (int64_t)clip.x + clip.w, bottom = (int64_t)clip.y + clip.h;
    if(right > canvas->width) right = canvas->width;
    if(bottom > canvas->height) bottom = canvas->height;
    if(left < x) left = x;
    if(top < y) top = y;
    if(right > x + bitmap->width) right = x + bitmap->width;
    if(bottom > y + bitmap->height) bottom = y + bitmap->height;
    if(left >= right || top >= bottom) return;
    for(int64_t row = top; row < bottom; row++) {
        const uint8_t *mask = bitmap->pixels + (size_t)(row - y) * bitmap->width + (left - x);
        uint32_t *dst = canvas->pixels + (size_t)row * canvas->stride + left;
        for(int col = 0; col < right - left; col++) {
            uint8_t a = mask[col];
            if(a == 255) dst[col] = color & 0xffffff;
            else if(a) dst[col] = blend_pixel(dst[col], color, a);
        }
    }
}

static gui_cached_glyph_t *cache_slot(gui_font_t *font, uint16_t glyph) {
    unsigned set = (glyph ^ (glyph >> 6) ^ (font->pixel_size * 31u)) %
                   (GUI_GLYPH_CACHE_SIZE / CACHE_WAYS);
    gui_cached_glyph_t *slots = &font->cache[set * CACHE_WAYS], *oldest = slots;
    for(unsigned n = 0; n < CACHE_WAYS; n++) {
        gui_cached_glyph_t *slot = slots + n;
        if(slot->last_use && slot->glyph == glyph && slot->size == font->pixel_size)
            return slot;
        if(slot->last_use < oldest->last_use) oldest = slot;
    }
    return oldest;
}

int gui_font_draw(gui_font_t *font, gui_canvas_t *canvas, int x, int baseline,
                  const char *utf8, uint32_t color) {
    const unsigned char *p=(const unsigned char *)utf8;
    int64_t pen=x;
    font_ot_pair_adjustment_t previous_pair;
    int have_previous=0;
    memset(&previous_pair,0,sizeof(previous_pair));
    if(!font || !font->data || !canvas || !canvas->pixels || !utf8 ||
       canvas->clip_depth<1) return GUI_FONT_E_ARGUMENT;
    gui_profile.draws++;
    while(*p) {
        uint16_t glyph=font_ot_glyph_index(&font->face,utf8_next(&p));
        font_ot_pair_adjustment_t current_pair;
        int64_t xplacement,yplacement;
        const unsigned char *look=p;
        int has_next=*p!=0;
        memset(&current_pair,0,sizeof(current_pair));
        if(has_next) {
            uint16_t next=font_ot_glyph_index(&font->face,utf8_next(&look));
            (void)font_ot_get_pair_adjustment(&font->face,glyph,next,&current_pair);
        }
        xplacement=(int64_t)(have_previous?previous_pair.second.x_placement:0)+
                   current_pair.first.x_placement;
        yplacement=(int64_t)(have_previous?previous_pair.second.y_placement:0)+
                   current_pair.first.y_placement;
        int64_t gxbase=pen+scale_font_units_wide(xplacement,
                                             font->pixel_size,font->face.units_per_em);
        int64_t adjusted_baseline=(int64_t)baseline-
                   scale_font_units_wide(yplacement,font->pixel_size,
                                    font->face.units_per_em);
        if(gxbase>INT_MAX || gxbase<INT_MIN ||
           adjusted_baseline>INT_MAX || adjusted_baseline<INT_MIN)
            return GUI_FONT_E_OVERFLOW;
        gui_cached_glyph_t *entry = cache_slot(font, glyph);
        font_render_bitmap_t *bitmap = &font->bitmap;
        if(entry->last_use && entry->glyph == glyph && entry->size == font->pixel_size) {
            bitmap = &entry->bitmap;
        } else {
            uint64_t prepare_start = profile_enabled ? profile_now_ns() : 0;
            int rc=prepare_glyph(font,glyph);
            uint64_t prepare_end = profile_enabled ? profile_now_ns() : 0;
            if(prepare_end >= prepare_start) gui_profile.prepare_ns += prepare_end - prepare_start;
            if(rc!=GUI_FONT_OK) return rc;
            uint64_t raster_start = prepare_end;
            rc=font_render_glyph(&font->face,glyph,font->pixel_size,
                                 &font->bitmap,&font->workspace);
            uint64_t raster_end = profile_enabled ? profile_now_ns() : 0;
            if(raster_end >= raster_start) {
                uint64_t elapsed = raster_end - raster_start;
                gui_profile.rasterize_ns += elapsed;
                if(elapsed > gui_profile.rasterize_max_ns) gui_profile.rasterize_max_ns = elapsed;
            }
            if(rc!=FONT_RENDER_OK) return GUI_FONT_E_FONT;
            size_t bytes = (size_t)font->bitmap.width * font->bitmap.height;
            if(bytes <= GUI_GLYPH_CACHE_MAX_BYTES / GUI_GLYPH_CACHE_SIZE) {
                uint8_t *pixels = bytes ? malloc(bytes) : NULL;
                if(!bytes || pixels) {
                    if(bytes) memcpy(pixels, font->bitmap.pixels, bytes);
                    free(entry->bitmap.pixels);
                    entry->bitmap = font->bitmap;
                    entry->bitmap.pixels = pixels;
                    entry->bitmap.capacity = bytes;
                    entry->glyph = glyph;
                    entry->size = font->pixel_size;
                    bitmap = &entry->bitmap;
                }
            }
        }
        if(bitmap == &entry->bitmap) entry->last_use = ++font->clock;
        gui_profile.glyphs++;
        gui_profile.glyph_pixels += (uint64_t)bitmap->width * bitmap->height;
        uint64_t blend_start = profile_enabled ? profile_now_ns() : 0;
        gui_blend_glyph(canvas, bitmap, gxbase + bitmap->left,
                        adjusted_baseline - bitmap->top, color);
        uint64_t blend_end = profile_enabled ? profile_now_ns() : 0;
        if(blend_end >= blend_start) {
            uint64_t elapsed = blend_end - blend_start;
            gui_profile.blend_ns += elapsed;
            if(elapsed > gui_profile.blend_max_ns) gui_profile.blend_max_ns = elapsed;
        }
        pen+=bitmap->advance;
        pen+=scale_font_units_wide((int64_t)current_pair.first.x_advance+
                                   (have_previous?previous_pair.second.x_advance:0),
                                   font->pixel_size,font->face.units_per_em);
        if(pen>INT_MAX || pen<INT_MIN) return GUI_FONT_E_OVERFLOW;
        previous_pair=current_pair;
        have_previous=1;
    }
    return (int)pen;
}

int gui_font_draw_clipped(gui_font_t *font, gui_canvas_t *canvas,
                          int x, int baseline, int max_width,
                          const char *utf8, uint32_t color) {
    int result;
    if(!canvas || max_width <= 0 || !utf8) return GUI_FONT_E_ARGUMENT;
    if(gui_canvas_clip_push(canvas, x, 0, max_width, canvas->height) < 0)
        return GUI_FONT_E_ARGUMENT;
    result = gui_font_draw(font, canvas, x, baseline, utf8, color);
    gui_canvas_clip_pop(canvas);
    return result;
}
