#ifndef GUI_COMPONENTS_INTERNAL_H
#define GUI_COMPONENTS_INTERNAL_H
#include <gui_widget.h>
void gui_combo_cancel_subtree(gui_widget_t *);
void gui_container_layout(gui_widget_t *);
int gui_container_wheel(gui_widget_t *, const gui_event_t *);
#endif
