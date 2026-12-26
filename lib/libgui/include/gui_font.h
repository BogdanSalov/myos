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

/* Opaque font instance; implementation and rasterizer buffers stay private. */
typedef struct gui_font gui_font_t;

/* Per-process TrueType rendering profile, accumulated since reset. */
typedef struct gui_font_profile {
    uint64_t draws, glyphs, rasterize_ns, prepare_ns, blend_ns;
    uint64_t glyph_pixels, workspace_growths, workspace_bytes;
    uint64_t rasterize_max_ns, blend_max_ns;
} gui_font_profile_t;
/* Timing is opt-in to keep clock syscalls out of the glyph loop. */
void gui_font_profile_enable(int enabled);
void gui_font_profile_read(gui_font_profile_t *out);
void gui_font_profile_reset(void);

/* Copy and parse a TrueType font. The instance owns its font bytes and all
 * rasterizer scratch buffers. pixel_size is pixels per em. */
int gui_font_create(gui_font_t **out, const void *data, size_t size,
                    uint32_t pixel_size);

/* Map a read-only VMO (for example, one returned by font_open()), copy and
 * parse it, then unmap it. The caller retains ownership of the VMO handle. */
int gui_font_create_from_vmo(gui_font_t **out, mx_handle_t vmo,
                             uint32_t pixel_size);

/* Change the em size. Scratch buffers grow lazily when new glyphs are drawn. */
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

/* Same as gui_font_draw(), clipped to [x, x + max_width) horizontally;
 * returns a negative GUI_FONT_E_* value on failure. */
int gui_font_draw_clipped(gui_font_t *font, gui_canvas_t *canvas,
                          int x, int baseline, int max_width,
                          const char *utf8, uint32_t color);

#ifdef __cplusplus
}
#endif

#endif
