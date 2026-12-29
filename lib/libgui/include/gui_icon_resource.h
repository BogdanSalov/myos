#ifndef GUI_ICON_RESOURCE_H
#define GUI_ICON_RESOURCE_H
#include <gui_renderer.h>
#ifdef __cplusplus
extern "C" {
#endif
#define GUI_ICON_RESOURCE_DIR "/assets/icons/tabler"
typedef struct {
    uint32_t width,height;
    uint8_t *rgba;
} gui_icon_resource_t;
/* Decode a bounded PNG using libimage. out must be empty; on failure it
 * remains empty. Free only after the last recorded frame using its pixels. */
int gui_icon_resource_load(gui_icon_resource_t *out,const char *path);
void gui_icon_resource_free(gui_icon_resource_t *);
void gui_icon_resource_draw(gui_renderer_t *,const gui_icon_resource_t *,gui_rect_t);
void gui_icon_resource_draw_tinted(gui_renderer_t *,const gui_icon_resource_t *,gui_rect_t,uint32_t);
/* Named theme mask, e.g. "folder" or "settings". No path separators.
 * Process-local cache, GUI thread only. Returns -1 on missing/invalid asset.
 * No procedural icon fallback. */
int gui_icon_draw_named(gui_renderer_t *,const char *name,gui_rect_t,uint32_t color);
#ifdef __cplusplus
}
#endif
#endif
