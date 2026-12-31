#ifndef MYOS_GUI_FONT_H
#define MYOS_GUI_FONT_H

#include <stddef.h>
#include <stdint.h>
#include <gui_draw.h>
#include <libsys.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GUI_FONT_OK             0
#define GUI_FONT_E_ARGUMENT    -1
#define GUI_FONT_E_MEMORY      -2
#define GUI_FONT_E_FONT        -3
#define GUI_FONT_E_CAPACITY    -4
#define GUI_FONT_E_OVERFLOW    -5

/* Opaque font instance on top of FreeType: everything it reads with an outline
 * (TrueType, OpenType with CFF...). One thread at a time uses an instance. */
typedef struct gui_font gui_font_t;

/* Per-process rendering profile, accumulated since reset. */
typedef struct gui_font_profile {
    uint64_t draws, glyphs, glyph_pixels;
    uint64_t rasterize_ns, rasterize_max_ns, blend_ns, blend_max_ns;
} gui_font_profile_t;
/* Timing is opt-in to keep clock syscalls out of the glyph loop. */
void gui_font_profile_enable(int enabled);
void gui_font_profile_read(gui_font_profile_t *out);
void gui_font_profile_reset(void);

/* Copy and parse a font file. pixel_size is pixels per em. */
int gui_font_create(gui_font_t **out, const void *data, size_t size,
                    uint32_t pixel_size);

/* The same without a copy: the instance keeps the VMO mapped, so nothing may change
 * it (font_open() returns such ones). The caller can close the handle at once. */
int gui_font_create_from_vmo(gui_font_t **out, mx_handle_t vmo,
                             uint32_t pixel_size);

/* Change the em size. Costs nothing until a glyph not drawn at that size yet. */
int gui_font_set_size(gui_font_t *font, uint32_t pixel_size);

/* Release the instance and all owned memory. NULL is accepted. */
void gui_font_destroy(gui_font_t *font);

/* Higher scores prefer Ukrainian coverage and the requested spacing.
 * -1 rejects incomplete ASCII faces. 3 is a full match. */
int gui_font_preference(const gui_font_t *font, int terminal);

/* Pixel width using horizontal advances and supported pair adjustments;
 * script shaping, ligatures and bidirectional layout are not performed. */
int gui_font_width(const gui_font_t *font, const char *utf8);

/* Draw UTF-8 text. y is the baseline; color is 0xRRGGBB.
 * Returns final pen x on success, or a negative GUI_FONT_E_* error.
 * A failed glyph is never reported as a successful pen position. */
int gui_font_draw(gui_font_t *font, gui_canvas_t *canvas, int x, int baseline,
                  const char *utf8, uint32_t color);

/* Shape one UTF-8 run with HarfBuzz, if built. Not a paragraph bidi engine.
 * The legacy APIs retain their old glyph/cursor behavior. */
int gui_font_width_shaped(gui_font_t *, const char *utf8);
int gui_font_width_spaced(gui_font_t *,const char *,int letter,int word);
int gui_font_draw_spaced(gui_font_t *,gui_canvas_t *,int,int,const char *,uint32_t,int letter,int word);
int gui_font_draw_shaped(gui_font_t *, gui_canvas_t *, int x, int baseline,
                         const char *utf8, uint32_t color);

/* Same as gui_font_draw(), clipped to [x, x + max_width) horizontally;
 * returns a negative GUI_FONT_E_* value on failure. */
int gui_font_draw_clipped(gui_font_t *font, gui_canvas_t *canvas,
                          int x, int baseline, int max_width,
                          const char *utf8, uint32_t color);

#ifdef __cplusplus
}
#endif

#endif
