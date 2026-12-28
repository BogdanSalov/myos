#ifndef GUI_COMPONENTS_INTERNAL_H
#define GUI_COMPONENTS_INTERNAL_H
#include <gui_widget.h>
void gui_widget_cancel_menus(gui_widget_t *);
void gui_edit_cancel_menu(gui_widget_t *);
void gui_menubar_cancel_widget(gui_widget_t *);
int gui_menubar_route(gui_widgets_t *, const gui_event_t *);
int gui_file_dialog_auto_event(const gui_event_t *);
void gui_file_dialog_parent_destroyed(gui_window_t *);
#define GUI_FILE_WATCH_SIGNALS (MX_SIGNAL_SIGNALED | MX_SIGNAL_USER0)
mx_handle_t gui_file_dialog_watch_handle(void);
void gui_file_dialog_stop_watch(void);
int gui_file_dialog_service_watch(void);
void gui_container_layout(gui_widget_t *);
int gui_container_wheel(gui_widget_t *, const gui_event_t *);
void gui_flex_grid_layout(gui_widget_t *);
void gui_theme_forget(gui_widget_t *);
void gui_table_forget(gui_widget_t *);
void gui_event_forget(gui_widget_t *);
int gui_event_route(gui_widgets_t *, gui_widget_t *, const gui_event_t *);
void gui_accordion_layout(gui_widget_t *);
#endif
