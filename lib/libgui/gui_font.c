/* Text: FreeType finds, hints and draws the glyphs, this file keeps them and puts
 * them on the canvas. Nothing outside it sees FreeType */
#include "gui_font_internal.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_ADVANCES_H
#ifdef MYOS_HAVE_HARFBUZZ
#include <harfbuzz/hb.h>
#include <harfbuzz/hb-ft.h>
#endif
#include <sys/mman.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <time.h>

#define GUI_GLYPH_CACHE_SIZE 256u
#define CACHE_WAYS 4u
#define GUI_GLYPH_CACHE_MAX_BYTES (1024u * 1024u)
#define CHAR_CACHE_SIZE 512u
/* Hinted in height only: sharp lines, and the widths of the unhinted font */
#define LOAD_FLAGS (FT_LOAD_RENDER | FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_LIGHT)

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

static void profile_add(uint64_t start, uint64_t *sum, uint64_t *max) {
    uint64_t elapsed = profile_now_ns() - start;
    *sum += elapsed;
    if(elapsed > *max) *max = elapsed;
}

void gui_font_profile_read(gui_font_profile_t *out) {
    if(out) *out = gui_profile;
}

void gui_font_profile_reset(void) {
    memset(&gui_profile, 0, sizeof(gui_profile));
}

/* Coverage, 8 bits a pixel; left and top: from the pen on the baseline */
typedef struct {
    uint8_t *pixels;
    int width, height, pitch, left, top;
} glyph_bitmap_t;

typedef struct {
    uint16_t glyph;
    uint32_t size;
    uint64_t last_use;
    glyph_bitmap_t bitmap;
} gui_cached_glyph_t;

typedef struct {
    uint32_t code;              /* 0: empty */
    uint16_t glyph, advance;    /* the advance in font units */
} font_char_t;

struct gui_font {
    void *data;                 /* FreeType reads it as long as the face is open */
    size_t data_size;
    int mapped;                 /* data: a mapped VMO, not from malloc */
    FT_Library library;         /* one per font: threads need no lock */
    FT_Face face;
    uint32_t pixel_size, face_size;     /* asked for, set in the face */
    uint64_t clock;
    gui_cached_glyph_t cache[GUI_GLYPH_CACHE_SIZE];
    font_char_t chars[CHAR_CACHE_SIZE];
};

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

static font_char_t font_char(const gui_font_t *font, uint32_t code) {
    /* The sum keeps Latin and Cyrillic letters apart. A cache: it changes in a const font too */
    font_char_t *c = (font_char_t *)&font->chars[(code + (code >> 2)) % CHAR_CACHE_SIZE];
    if(c->code != code) {
        FT_Fixed advance = 0;
        FT_UInt glyph = FT_Get_Char_Index(font->face, code);
        if(FT_Get_Advance(font->face, glyph, FT_LOAD_NO_SCALE, &advance) != 0) advance = 0;
        *c = (font_char_t){code, glyph, advance < 0 ? 0 : advance > UINT16_MAX ? UINT16_MAX : advance};
    }
    return *c;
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
        font_char_t c = font_char(font, cp < 127 ? cp : utf8_next(&p));
        if(!c.glyph) {
            if(cp < 127) return -1;
            ukrainian = 0;
            continue;
        }
        if(cp == 32) advance = c.advance;
        if(c.advance != advance) mono = 0;
    }
    return 2 * ukrainian + (mono == terminal);
}

/* data belongs to the font from here on, also when this fails */
static int open_font(gui_font_t **out, void *data, size_t size, int mapped,
                     uint32_t pixel_size) {
    gui_font_t *font = calloc(1, sizeof(*font));
    if(!font) {
        if(mapped) munmap(data, size);
        else free(data);
        return GUI_FONT_E_MEMORY;
    }
    font->data = data;
    font->data_size = size;
    font->mapped = mapped;
    font->pixel_size = pixel_size;
    if(size > LONG_MAX || FT_Init_FreeType(&font->library) != 0 ||
       FT_New_Memory_Face(font->library, data, (FT_Long)size, 0, &font->face) != 0 ||
       !FT_IS_SCALABLE(font->face) || !font->face->units_per_EM || !font->face->charmap) {
        gui_font_destroy(font);
        return GUI_FONT_E_FONT;
    }
    *out = font;
    return GUI_FONT_OK;
}

int gui_font_create(gui_font_t **out, const void *data, size_t size,
                    uint32_t pixel_size) {
    if(!out || !data || !size || !pixel_size)
        return GUI_FONT_E_ARGUMENT;
    *out = 0;
    void *copy = malloc(size);
    if(!copy) return GUI_FONT_E_MEMORY;
    memcpy(copy, data, size);
    return open_font(out, copy, size, 0, pixel_size);
}

int gui_font_create_from_vmo(gui_font_t **out, mx_handle_t vmo,
                             uint32_t pixel_size) {
    uint64_t size = 0;
    void *mapping = 0;
    mx_status_t status;
    if(!out || vmo == MX_HANDLE_INVALID || !pixel_size)
        return GUI_FONT_E_ARGUMENT;
    *out = 0;
    status = mx_vmo_get_size(vmo, &size);
    if(status != MX_OK || !size || (uint64_t)(size_t)size != size)
        return status == MX_OK ? GUI_FONT_E_ARGUMENT : GUI_FONT_E_FONT;
    status = mx_vmo_map(vmo, 0, 0, size, MX_VM_PERM_READ, &mapping);
    if(status != MX_OK || !mapping)
        return GUI_FONT_E_FONT;
    return open_font(out, mapping, (size_t)size, 1, pixel_size);
}

int gui_font_set_size(gui_font_t *font, uint32_t pixel_size) {
    if(!font || !pixel_size)
        return GUI_FONT_E_ARGUMENT;
    font->pixel_size = pixel_size;
    return GUI_FONT_OK;
}

void gui_font_destroy(gui_font_t *font) {
    if(!font) return;
    FT_Done_FreeType(font->library);    /* and the face */
    if(font->mapped) munmap(font->data, font->data_size);
    else free(font->data);
    for(size_t i = 0; i < GUI_GLYPH_CACHE_SIZE; i++)
        free(font->cache[i].bitmap.pixels);
    free(font);
}

static int64_t scaled(const gui_font_t *font, int64_t units) {
    return scale_font_units_wide(units, font->pixel_size, font->face->units_per_EM);
}

/* What kerning adds between two glyphs, in pixels */
static int64_t pair_width(const gui_font_t *font, uint16_t left, uint16_t right) {
    FT_Vector pair;
    if(!FT_HAS_KERNING(font->face) ||
       FT_Get_Kerning(font->face, left, right, FT_KERNING_UNSCALED, &pair) != 0) return 0;
    return scaled(font, pair.x);
}

static int measure(const gui_font_t *font, const char *text, int limit,
                   int suffix_width, size_t *fit) {
    const unsigned char *start = (const unsigned char *)text, *p = start;
    uint16_t previous = 0;
    uint16_t dot = fit ? font_char(font, '.').glyph : 0;
    int64_t width = 0;
    while(*p) {
        int first = p == start;
        font_char_t c = font_char(font, utf8_next(&p));
        if(!first) width += pair_width(font, previous, c.glyph);
        width += scaled(font, c.advance);
        if(width > INT_MAX) return INT_MAX;
        if(width < INT_MIN) return INT_MIN;
        if(fit && width + pair_width(font, c.glyph, dot) + suffix_width <= limit)
            *fit = p - start;
        previous = c.glyph;
    }
    return (int)width;
}

int gui_font_width(const gui_font_t *font, const char *utf8) {
    if(!font || !utf8) return 0;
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

static void blend_glyph(gui_canvas_t *canvas, const glyph_bitmap_t *bitmap,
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
        const uint8_t *mask = bitmap->pixels + (row - y) * bitmap->pitch + (left - x);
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

/* A new glyph: drawn by FreeType and kept in the slot. One too big for the cache
 * stays in *big, good until the next one */
static const glyph_bitmap_t *rasterize(gui_font_t *font, uint16_t glyph,
                                       gui_cached_glyph_t *slot, glyph_bitmap_t *big) {
    if(font->face_size != font->pixel_size) {
        if(FT_Set_Pixel_Sizes(font->face, 0, font->pixel_size) != 0) return NULL;
        font->face_size = font->pixel_size;
    }
    if(FT_Load_Glyph(font->face, glyph, LOAD_FLAGS) != 0) return NULL;
    const FT_GlyphSlot drawn = font->face->glyph;
    const FT_Bitmap *from = &drawn->bitmap;
    if(from->rows && from->pixel_mode != FT_PIXEL_MODE_GRAY) return NULL;
    *big = (glyph_bitmap_t){from->buffer, (int)from->width, (int)from->rows, from->pitch,
                            drawn->bitmap_left, drawn->bitmap_top};
    size_t bytes = (size_t)from->width * from->rows;
    if(bytes > GUI_GLYPH_CACHE_MAX_BYTES / GUI_GLYPH_CACHE_SIZE) return big;
    uint8_t *pixels = bytes ? malloc(bytes) : NULL;
    if(bytes && !pixels) return big;
    for(int row = 0; bytes && row < big->height; row++)
        memcpy(pixels + (size_t)row * big->width, big->pixels + row * (ptrdiff_t)big->pitch, big->width);
    free(slot->bitmap.pixels);
    slot->bitmap = *big;
    slot->bitmap.pixels = pixels;
    slot->bitmap.pitch = big->width;
    slot->glyph = glyph;
    slot->size = font->pixel_size;
    slot->last_use = ++font->clock;
    return &slot->bitmap;
}

int gui_font_draw(gui_font_t *font, gui_canvas_t *canvas, int x, int baseline,
                  const char *utf8, uint32_t color) {
    const unsigned char *p = (const unsigned char *)utf8;
    int64_t pen = x;
    uint16_t previous = 0;
    if(!font || !canvas || !canvas->pixels || !utf8 || canvas->clip_depth < 1)
        return GUI_FONT_E_ARGUMENT;
    gui_profile.draws++;
    for(int first = 1; *p; first = 0) {
        font_char_t c = font_char(font, utf8_next(&p));
        if(!first) pen += pair_width(font, previous, c.glyph);
        previous = c.glyph;

        gui_cached_glyph_t *slot = cache_slot(font, c.glyph);
        const glyph_bitmap_t *bitmap = &slot->bitmap;
        glyph_bitmap_t big;
        if(slot->last_use && slot->glyph == c.glyph && slot->size == font->pixel_size) {
            slot->last_use = ++font->clock;
        } else {
            uint64_t start = profile_enabled ? profile_now_ns() : 0;
            bitmap = rasterize(font, c.glyph, slot, &big);
            if(profile_enabled)
                profile_add(start, &gui_profile.rasterize_ns, &gui_profile.rasterize_max_ns);
            if(!bitmap) return GUI_FONT_E_FONT;
        }
        gui_profile.glyphs++;
        gui_profile.glyph_pixels += (uint64_t)bitmap->width * bitmap->height;
        uint64_t start = profile_enabled ? profile_now_ns() : 0;
        blend_glyph(canvas, bitmap, pen + bitmap->left, (int64_t)baseline - bitmap->top, color);
        if(profile_enabled)
            profile_add(start, &gui_profile.blend_ns, &gui_profile.blend_max_ns);
        pen += scaled(font, c.advance);
        if(pen > INT_MAX || pen < INT_MIN) return GUI_FONT_E_OVERFLOW;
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

#ifdef MYOS_HAVE_HARFBUZZ
/* The same glyph cache and clipping as the old path. Shaping is explicitly
 * requested, so text-field cursor positions and terminal cells do not change. */
static int shaped(gui_font_t *font, gui_canvas_t *canvas, int x, int baseline,
                  const char *utf8, uint32_t color,int letter,int word) {
    if(!font || !utf8 || strlen(utf8)>65536 ||
       (canvas && (!canvas->pixels || canvas->clip_depth<1)))
        return GUI_FONT_E_ARGUMENT;
    if(font->face_size!=font->pixel_size) {
        if(FT_Set_Pixel_Sizes(font->face,0,font->pixel_size)) return GUI_FONT_E_FONT;
        font->face_size=font->pixel_size;
    }
    hb_font_t *hbfont=hb_ft_font_create_referenced(font->face);
    hb_buffer_t *buffer=hb_buffer_create();
    hb_ft_font_set_load_flags(hbfont,FT_LOAD_NO_BITMAP|FT_LOAD_TARGET_LIGHT);
    hb_buffer_add_utf8(buffer,utf8,-1,0,-1);
    hb_buffer_guess_segment_properties(buffer);
    hb_shape(hbfont,buffer,NULL,0);
    unsigned count=0;
    hb_glyph_info_t *info=hb_buffer_get_glyph_infos(buffer,&count);
    hb_glyph_position_t *pos=hb_buffer_get_glyph_positions(buffer,NULL);
    int result=GUI_FONT_E_MEMORY;
    int64_t pen=(int64_t)x*64, vertical=0;
    if(!hb_buffer_allocation_successful(buffer) || count>262144 || (count && (!info || !pos)))
        goto done;
    for(unsigned i=0;i<count;i++) {
        if(info[i].codepoint>UINT16_MAX) { result=GUI_FONT_E_FONT; goto done; }
        if(canvas) {
            uint16_t glyph=(uint16_t)info[i].codepoint;
            gui_cached_glyph_t *slot=cache_slot(font,glyph);
            glyph_bitmap_t big;
            const glyph_bitmap_t *bitmap=&slot->bitmap;
            if(slot->last_use && slot->glyph==glyph && slot->size==font->pixel_size)
                slot->last_use=++font->clock;
            else bitmap=rasterize(font,glyph,slot,&big);
            if(!bitmap) { result=GUI_FONT_E_FONT; goto done; }
            blend_glyph(canvas,bitmap,(pen+pos[i].x_offset)/64+bitmap->left,
                        (int64_t)baseline-(vertical+pos[i].y_offset)/64-bitmap->top,color);
        }
        pen+=pos[i].x_advance; vertical+=pos[i].y_advance;
        if(i+1==count||info[i].cluster!=info[i+1].cluster){if(i+1<count)pen+=(int64_t)letter*64;if(utf8[info[i].cluster]==' ')pen+=(int64_t)word*64;}
        if(pen/64>INT_MAX || pen/64<INT_MIN) { result=GUI_FONT_E_OVERFLOW; goto done; }
    }
    result=(int)(pen/64);
done:
    hb_buffer_destroy(buffer); hb_font_destroy(hbfont); return result;
}
#endif

int gui_font_width_shaped(gui_font_t *font,const char *utf8) {
#ifdef MYOS_HAVE_HARFBUZZ
    return shaped(font,NULL,0,0,utf8,0,0,0);
#else
    return gui_font_width(font,utf8);
#endif
}
int gui_font_draw_shaped(gui_font_t *font,gui_canvas_t *canvas,int x,int baseline,
                         const char *utf8,uint32_t color) {
#ifdef MYOS_HAVE_HARFBUZZ
    if(!canvas) return GUI_FONT_E_ARGUMENT;
    return shaped(font,canvas,x,baseline,utf8,color,0,0);
#else
    return gui_font_draw(font,canvas,x,baseline,utf8,color);
#endif
}

int gui_font_width_spaced(gui_font_t *font,const char *utf8,int letter,int word){
#ifdef MYOS_HAVE_HARFBUZZ
    return shaped(font,NULL,0,0,utf8,0,letter,word);
#else
    (void)letter;(void)word;return gui_font_width(font,utf8);
#endif
}
int gui_font_draw_spaced(gui_font_t *font,gui_canvas_t *canvas,int x,int baseline,const char *utf8,uint32_t color,int letter,int word){
#ifdef MYOS_HAVE_HARFBUZZ
    return shaped(font,canvas,x,baseline,utf8,color,letter,word);
#else
    (void)letter;(void)word;return gui_font_draw(font,canvas,x,baseline,utf8,color);
#endif
}
