#ifndef SHELL_DESKTOP_H
#define SHELL_DESKTOP_H

#include <gui.h>
#include <libsys.h>

/* The desktop: wallpaper and the items of the desktop directory as icons in
 * cells of an invisible grid; an icon can be dragged to another cell, into a
 * folder or a window, and files from there here.
 * open_path opens an item (double click). */
gui_window_t *shell_desktop_create(mx_status_t (*open_path)(const char *));
void shell_desktop_update(gui_window_t *desktop, int panel_height);
void shell_desktop_event(gui_window_t *desktop, const gui_event_t *event);
void shell_desktop_close(void);
/* Borrowed absolute desktop directory for the Start menu. */
const char *shell_desktop_directory(void);

#endif
