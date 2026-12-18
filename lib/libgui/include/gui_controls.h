#ifndef GUI_CONTROLS_H
#define GUI_CONTROLS_H

#include <gui_widget.h>

typedef struct {
    gui_widget_t widget;
    const char *text;
    uint32_t color;
} gui_label_t;

/* Text is borrowed. Invalidate the label after changing the contents in place. */
void gui_label_init(gui_label_t *, gui_rect_t, const char *, uint32_t color);

typedef struct {
    gui_widget_t widget;
    int row_height, count, offset, selected;
    int inset, scrollbar;
    uint32_t selection, stripe, track, thumb;
    void (*paint_row)(gui_renderer_t *, gui_rect_t bounds, int index, int selected);
    void (*select_row)(int index);
} gui_list_view_t;

/* The application owns the data and selection. Supply their current values
 * before recording a frame. The view draws only the rows inside the clip. */
void gui_list_view_init(gui_list_view_t *, int row_height,
                        void (*paint_row)(gui_renderer_t *, gui_rect_t, int, int),
                        void (*select_row)(int));
void gui_list_view_update(gui_list_view_t *, int count, int offset, int selected);

#endif
