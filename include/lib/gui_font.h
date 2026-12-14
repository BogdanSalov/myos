#ifndef MYOS_GUI_FONT_H
#define MYOS_GUI_FONT_H

#include <stddef.h>
#include <stdint.h>
#include <lib/gui_draw.h>
#include <font_ot.h>
#include <font_render.h>

#define GUI_FONT_OK             0
#define GUI_FONT_E_ARGUMENT    -1
#define GUI_FONT_E_MEMORY      -2
#define GUI_FONT_E_FONT        -3
#define GUI_FONT_E_CAPACITY    -4
#define GUI_FONT_E_OVERFLOW    -5

/*
 * A ready-to-use TrueType font instance.
 *
 * gui_font_init() copies the font bytes and owns that copy plus all rasterizer
 * scratch buffers. The instance is not thread-safe: serialize calls that use
 * the same gui_font_t, or create one instance per concurrent renderer.
 */
typedef struct gui_font {
    uint8_t *data;
    size_t data_size;
    font_ot_face_t face;
    uint32_t pixel_size;
    font_render_workspace_t workspace;
    font_render_bitmap_t bitmap;
} gui_font_t;

/* Copy and parse a TrueType font. CFF/OpenType-CFF and composite glyphs are
 * rejected by the current parser. pixel_size is pixels per em. */
int gui_font_init(gui_font_t *font, const void *data, size_t size,
                  uint32_t pixel_size);

/* Change the em size. Scratch buffers grow lazily as glyphs are rendered. */
int gui_font_set_size(gui_font_t *font, uint32_t pixel_size);

/* Release all owned memory. Safe on a zero-initialized or failed instance. */
void gui_font_destroy(gui_font_t *font);

/* Pixel width using the font's horizontal advances (no shaping/kerning). */
int gui_font_width(const gui_font_t *font, const char *utf8);

/* Draw UTF-8 text. y is the baseline; color is 0xRRGGBB.
 * Returns the final pen x. A rasterization/allocation failure stops drawing
 * and returns the pen position reached so far. */
int gui_font_draw(gui_font_t *font, gui_canvas_t *canvas, int x, int baseline,
                  const char *utf8, uint32_t color);

/* Same as gui_font_draw(), clipped to [x, x + max_width) horizontally. */
int gui_font_draw_clipped(gui_font_t *font, gui_canvas_t *canvas,
                          int x, int baseline, int max_width,
                          const char *utf8, uint32_t color);

#endif
