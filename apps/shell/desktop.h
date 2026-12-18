#ifndef SHELL_DESKTOP_H
#define SHELL_DESKTOP_H

#include <gui.h>
#include <libsys.h>

gui_window_t *shell_desktop_create(void);
void shell_desktop_update(gui_window_t *desktop, int panel_height);
void shell_desktop_event(gui_window_t *desktop, const gui_event_t *event,
                         int panel_height, mx_status_t (*open_path)(const char *));
void shell_desktop_close(void);

#endif
