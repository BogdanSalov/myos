#ifndef GUI_COMPONENTS_INTERNAL_H
#define GUI_COMPONENTS_INTERNAL_H
#include <gui_widget.h>
void gui_combo_cancel_subtree(gui_widget_t *);
void gui_container_layout(gui_widget_t *);
int gui_container_wheel(gui_widget_t *, const gui_event_t *);
void gui_flex_grid_layout(gui_widget_t *);
void gui_theme_forget(gui_widget_t *);
void gui_event_forget(gui_widget_t *);
int gui_event_route(gui_widgets_t *, gui_widget_t *, const gui_event_t *);
void gui_accordion_layout(gui_widget_t *);
#endif
