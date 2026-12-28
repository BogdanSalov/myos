#ifndef GUI_LAYOUT_H
#define GUI_LAYOUT_H

#include <gui_widget.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { GUI_HORIZONTAL, GUI_VERTICAL };

/* Equal-sized children with padding and gap; hidden children keep their slots.
 * Automatically recomputed on attach, detach and resize. */
typedef struct {
    gui_widget_t widget;
    int axis, padding, gap;
} gui_box_t;
void gui_box_init(gui_box_t *, gui_rect_t, int axis, int padding, int gap);

/* Two clipped panes and a draggable divider. Attach children to first/second
 * only after attaching this container with gui_split_view_attach.
 * ratio is 0..1000. Programmatic changes are silent. */
typedef struct gui_split_view gui_split_view_t;
struct gui_split_view {
    gui_widget_t widget, first, second, divider;
    int axis, ratio, min_first, min_second;
    uint32_t color, highlight;
    void (*changed)(gui_split_view_t *);
    void *data;
};
void gui_split_view_init(gui_split_view_t *, gui_rect_t, int axis, int ratio,
                         int min_first, int min_second, void (*changed)(gui_split_view_t *), void *data);
int gui_split_view_attach(gui_widget_t *parent, gui_split_view_t *);
void gui_split_view_set(gui_split_view_t *, int ratio);

/* Clipped viewport with an application-sized content widget. Attach children
 * to content after gui_scroll_view_attach. Wheel scrolls vertically (Shift:
 * horizontal) when no child consumes it. Offsets clamp on resize. */
typedef struct {
    gui_widget_t widget, content;
    int width, height, x, y;
} gui_scroll_view_t;
void gui_scroll_view_init(gui_scroll_view_t *, gui_rect_t, int content_w, int content_h);
int gui_scroll_view_attach(gui_widget_t *parent, gui_scroll_view_t *);
void gui_scroll_view_size(gui_scroll_view_t *, int content_w, int content_h);
void gui_scroll_view_set(gui_scroll_view_t *, int x, int y);

#ifdef __cplusplus
}
#endif
#endif
