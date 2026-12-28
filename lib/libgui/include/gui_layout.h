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

/* Row-major equal-cell grid. Rows are derived from the child count.
 * Hidden children retain their slots. Columns must be positive (else 1). */
typedef struct {
    gui_widget_t widget;
    int columns, padding, column_gap, row_gap;
} gui_grid_t;
void gui_grid_init(gui_grid_t *, gui_rect_t, int columns, int padding, int column_gap, int row_gap);
void gui_grid_set_columns(gui_grid_t *, int columns);

/* One-dimensional weighted layout. Specs correspond to child order and are
 * borrowed until replaced; missing specs default to {0,-1,1}. Negative max
 * means unbounded. Weight 0 keeps the minimum. If minima cannot fit, they
 * shrink proportionally; otherwise extra room is shared by weights until caps.
 * Hidden children keep their slots. Cross axis fills the padded area. */
typedef struct { int min, max, weight; } gui_flex_spec_t;
typedef struct {
    gui_widget_t widget;
    int axis, padding, gap;
    const gui_flex_spec_t *specs;
    int count;
} gui_flex_t;
void gui_flex_init(gui_flex_t *, gui_rect_t, int axis, int padding, int gap);
void gui_flex_set_specs(gui_flex_t *, const gui_flex_spec_t *, int count);

/* Accordion with fixed-height headers and application-sized bodies.
 * Attach a section using gui_accordion_add, then attach widgets to its body.
 * A short viewport clips excess content; use inside a scroll view if needed.
 * The caller owns all storage and borrowed labels. */
typedef struct gui_accordion gui_accordion_t;
typedef struct gui_accordion_section gui_accordion_section_t;
struct gui_accordion {
    gui_widget_t widget;
    int header_height, exclusive;
    uint32_t background, foreground, highlight, border;
};
struct gui_accordion_section {
    gui_widget_t widget, header, body;
    const char *label;
    int expanded, body_height;
    void (*changed)(gui_accordion_section_t *);
    void *data;
};
void gui_accordion_init(gui_accordion_t *, gui_rect_t, int header_height, int exclusive);
void gui_accordion_section_init(gui_accordion_section_t *, const char *, int body_height,
                                int expanded, void (*changed)(gui_accordion_section_t *), void *data);
int gui_accordion_add(gui_accordion_t *, gui_accordion_section_t *);
void gui_accordion_set(gui_accordion_section_t *, int expanded);
void gui_accordion_set_height(gui_accordion_section_t *, int height);

#ifdef __cplusplus
}
#endif
#endif
