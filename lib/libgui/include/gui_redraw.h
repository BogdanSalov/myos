#ifndef GUI_REDRAW_H
#define GUI_REDRAW_H

#include <gui.h>
#include <gui_renderer.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int full;
    int count;
    gui_rect_t areas[GUI_DAMAGE_MAX];
} gui_redraw_t;

void gui_redraw_add(gui_redraw_t *state, const gui_window_t *win, gui_rect_t area);
void gui_redraw_all(gui_redraw_t *state);
int gui_redraw_pending(const gui_redraw_t *state);
/* Draw with the pending clip and submit damage. Keep it pending on failure. */
int gui_redraw_run(gui_redraw_t *state, gui_window_t *win,
                   void (*draw)(gui_window_t *win));

/* Submit window damage only after the renderer has finished successfully.
 * The bound target must supply the contents of win's current surface. */
int gui_redraw_render(gui_redraw_t *, gui_window_t *, gui_renderer_t *,
                      void (*draw)(gui_window_t *, gui_renderer_t *));

/* Visible row interval intersecting the current drawing clip. */
void gui_list_clip_rows(const gui_canvas_t *canvas, int top, int row_height,
                        int visible, int *first, int *end);
int gui_list_rows(int height, int row_height);
int gui_list_scroll(int64_t offset, int count, int visible);
int gui_list_reveal(int offset, int selected, int count, int visible);
void gui_list_damage_row(gui_redraw_t *state, const gui_window_t *win,
                         int index, int offset, int visible, int top, int height);

#ifdef __cplusplus
}
#endif

#endif
