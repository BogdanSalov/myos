#ifndef GUI_REGIONS_H
#define GUI_REGIONS_H
#include <gui_canvas.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Input rectangles are clipped to the same nonnegative surface. */
gui_rect_t gui_region_bounds(gui_rect_t a, gui_rect_t b);
void gui_region_add(gui_rect_t *regions, int *count, int capacity, gui_rect_t r);

#ifdef __cplusplus
}
#endif

#endif
