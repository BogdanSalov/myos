#ifndef GUI_TEXT_H
#define GUI_TEXT_H
#include <gui_draw.h>
#include <font_ot.h>
#include <font_render.h>
#include <gui_font.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Default GUI text API: installed TrueType font via fontd. */
/* Explicit pixel-size API. pixel_size is the requested em size in pixels;
 * drawing coordinates use a top-left origin. */
int gui_text_width_px(const char *text, uint32_t pixel_size);
int gui_canvas_text_px(gui_canvas_t *canvas, int x, int y, const char *text,
                       uint32_t color, uint32_t pixel_size);
int gui_canvas_text_clipped_px(gui_canvas_t *canvas, int x, int y, int max_width,
                               const char *text, uint32_t color,
                               uint32_t pixel_size);

/* Legacy scale API: one scale unit means 12 px. Prefer the explicit *_px functions above. */
int gui_canvas_text_ellipsized(gui_canvas_t *canvas, int x, int y, int max_width,
                                const char *text, uint32_t color, int scale);
int gui_text_width(const char *text, int scale);

/* Shared installed font used by GUI programs and framebuffer services.
 * Returns 1 when fontd supplied a usable TrueType font, otherwise 0. */
int gui_system_font_available(void);
/* Finds that font (terminal: a monospaced one) through fontd, 12 px, or NULL.
 * It may take a while; registry is used by nobody else meanwhile. The caller
 * owns the font. */
gui_font_t *gui_font_load(mx_handle_t registry, int terminal);
int gui_system_font_draw(gui_canvas_t *canvas, int x, int baseline,
                         const char *utf8, uint32_t color, uint32_t pixel_size);
int gui_canvas_text(gui_canvas_t *canvas, int x, int y, const char *text, uint32_t color, int scale);
int gui_canvas_text_clipped(gui_canvas_t *canvas, int x, int y, int max_width,
                            const char *text, uint32_t color, int scale);

/*
 * TrueType text rendering.
 *
 * The caller owns the font bytes and opens face with font_ot_open().
 * workspace and bitmap are caller-owned scratch buffers reused for each glyph.
 * y is the text baseline; x is the pen position. color is 0xRRGGBB.
 * The renderer decodes UTF-8 and blends the glyph's 8-bit coverage into canvas.
 * Returns the final pen x (or the starting x if arguments are invalid).
 */
int gui_text_width_ot(const font_ot_face_t *face, uint32_t pixel_size,
                      const char *utf8);
int gui_canvas_text_ot(gui_canvas_t *canvas, int x, int baseline,
                       const char *utf8, uint32_t color, uint32_t pixel_size,
                       const font_ot_face_t *face,
                       font_render_bitmap_t *bitmap,
                       font_render_workspace_t *workspace);
int gui_canvas_text_ot_clipped(gui_canvas_t *canvas, int x, int baseline,
                               int max_width, const char *utf8, uint32_t color,
                               uint32_t pixel_size, const font_ot_face_t *face,
                               font_render_bitmap_t *bitmap,
                               font_render_workspace_t *workspace);

#ifdef __cplusplus
}
#endif

#endif
