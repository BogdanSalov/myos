#ifndef GUI_TEXT_H
#define GUI_TEXT_H
#include <gui_draw.h>
#include <gui_font.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Default GUI text API: installed font via fontd. */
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
 * Returns 1 when fontd supplied a usable font, otherwise 0. */
int gui_system_font_available(void);
/* Finds that font (terminal: a monospaced one) through fontd, 12 px, or NULL.
 * It may take a while; registry is used by nobody else meanwhile. The caller
 * owns the font. */
gui_font_t *gui_font_load(mx_handle_t registry, int terminal);
/* Opt-in shaping and font selection through the installed font registry. */
gui_font_t *gui_font_load_match(mx_handle_t registry,const char *family,unsigned weight,
                               int italic,const uint32_t *required,size_t count,uint32_t pixel_size);
int gui_text_width_shaped(const char *text,int scale);
/* Cached process-owned matched face. Borrowed until process termination. */
gui_font_t *gui_text_face(const char *family,unsigned weight,int italic);
int gui_text_face_width(gui_font_t *,const char *,unsigned px);
int gui_canvas_text_shaped(gui_canvas_t *,int x,int y,int width,const char *,uint32_t color,int scale);
int gui_system_font_draw(gui_canvas_t *canvas, int x, int baseline,
                         const char *utf8, uint32_t color, uint32_t pixel_size);
int gui_canvas_text(gui_canvas_t *canvas, int x, int y, const char *text, uint32_t color, int scale);
int gui_canvas_text_clipped(gui_canvas_t *canvas, int x, int y, int max_width,
                            const char *text, uint32_t color, int scale);

#ifdef __cplusplus
}
#endif

#endif
