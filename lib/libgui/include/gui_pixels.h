#ifndef GUI_PIXELS_H
#define GUI_PIXELS_H

#include <fb.h>
#include <gui_draw.h>

#ifdef __cplusplus
extern "C" {
#endif

int gui_fb_is_xrgb(const fb_info_t *fb);
uint32_t gui_fb_pack(const fb_info_t *fb, uint32_t rgb);
uint32_t gui_fb_read(const fb_info_t *fb, const uint8_t *pixel);
void gui_fb_fill(const fb_info_t *fb, uint8_t *dst, size_t count, uint32_t packed);
void gui_fb_copy(const fb_info_t *fb, int xrgb, uint8_t *dst,
                 const uint32_t *src, size_t count);

/* RGBA8 source crop. With fb == NULL, target is an XRGB canvas. Otherwise
 * target is a mapped framebuffer and canvas is unused. */
void gui_rgba_scale(gui_canvas_t *canvas, const fb_info_t *fb, uint8_t *target,
                    gui_rect_t dst, const uint8_t *rgba, uint32_t stride,
                    gui_rect_t src);

#ifdef __cplusplus
}
#endif

#endif
