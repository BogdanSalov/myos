#ifndef GUI_TOOLTIP_H
#define GUI_TOOLTIP_H
#include <gui_widget.h>
#include <gui_timing.h>
#ifdef __cplusplus
extern "C" {
#endif
/* One noninteractive overlay per controller. Poll using monotonic milliseconds
 * after input and at its timeout; paint after gui_widgets_paint. The tree and
 * label storage must outlive the controller; clear before releasing the target.
 * Only the hovered target (or a descendant) opens the tooltip. */
typedef struct {
    gui_widgets_t *tree;
    gui_widget_t *target;
    const char *text;
    uint32_t delay_ms, background, foreground, border;
    uint64_t since;
    int tracking, visible;
    gui_rect_t bounds;
} gui_tooltip_t;
void gui_tooltip_init(gui_tooltip_t *, gui_widgets_t *, uint32_t delay_ms);
void gui_tooltip_set(gui_tooltip_t *, gui_widget_t *, const char *text);
void gui_tooltip_update(gui_tooltip_t *, uint64_t now_ms);
int gui_tooltip_timeout(const gui_tooltip_t *, uint64_t now_ms);
/* Absolute native timer deadline, or GUI_DEADLINE_NONE when idle. */
uint64_t gui_tooltip_deadline(const gui_tooltip_t *);
void gui_tooltip_paint(const gui_tooltip_t *, gui_renderer_t *);
#ifdef __cplusplus
}
#endif
#endif
