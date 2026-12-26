#ifndef SHELL_SCREENSHOT_H
#define SHELL_SCREENSHOT_H

#include <gui.h>
#include <libsys.h>
#include <sys/types.h>

/* Print Screen: the program /apps/screenshot, and a notice when it is done.
 * open_path opens the folder of the pictures (a click on the notice) */

/* GUI_HOTKEY from the compositor */
void shell_screenshot_key(const gui_event_t *ev);
/* GUI_WINDOW, GUI_WINDOW_GONE: brings the window where the area is selected to the front */
void shell_screenshot_window(const gui_event_t *ev);
/* A child of the shell ended: the notice, if it was the screenshot */
void shell_screenshot_ended(pid_t pid, int status);
/* An event of the notice: 1, used */
int shell_screenshot_event(const gui_event_t *ev, mx_status_t (*open_path)(const char *));
/* Takes the notice away when its time is over */
void shell_screenshot_update(void);

#endif
