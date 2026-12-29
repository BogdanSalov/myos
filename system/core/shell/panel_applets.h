#include <gui_theme.h>
#ifndef SHELL_PANEL_APPLETS_H
#define SHELL_PANEL_APPLETS_H

#include <gui_redraw.h>
#include <gui_text.h>
#include <libsys.h>

#define SHELL_PANEL_BG (gui_theme_default()->colors[GUI_COLOR_BACKGROUND])
#define SHELL_PANEL_HOVER (gui_theme_default()->colors[GUI_COLOR_SELECTION])
#define SHELL_PANEL_TEXT (gui_theme_default()->colors[GUI_COLOR_TEXT])
#define SHELL_PANEL_MUTED (gui_theme_default()->colors[GUI_COLOR_MUTED])
#define SHELL_PANEL_LINE (gui_theme_default()->colors[GUI_COLOR_BORDER])

typedef struct {
    int width;
    unsigned interval_ms;
    unsigned (*interval)(void); /* Optional: overrides interval_ms while busy. */
    /* Optional: a handle that is READABLE (or PEER_CLOSED) when update has
     * something to read: it runs then, not only after the interval. */
    mx_handle_t (*event_handle)(void);
    int (*update)(void); /* Return nonzero when the displayed state changes. */
    void (*draw)(gui_canvas_t *canvas, gui_rect_t area);
    int details_width, details_height;
    /* Optional: size for a popup about to open (defaults to the fields above). */
    void (*details_size)(int *width, int *height);
    void (*open_details)(gui_window_t *popup, gui_redraw_t *dirty);
    void (*draw_details)(gui_window_t *popup);
    int (*event_details)(gui_window_t *popup, gui_redraw_t *dirty,
                         const gui_event_t *ev);
    void (*close_details)(void);
    /* Optional, for applets without details: a click; nonzero when used. */
    int (*click)(void);
} shell_applet_t;

extern const shell_applet_t shell_clock_applet;
extern const shell_applet_t shell_battery_applet;
extern const shell_applet_t shell_network_applet;
extern const shell_applet_t shell_keyboard_applet;
extern const shell_applet_t shell_volume_applet;

/* GUI_LAYOUT from the compositor: the keyboard layouts */
void shell_keyboard_layout_event(const gui_event_t *ev);

/* GUI_HOTKEY from the compositor: a volume key */
void shell_volume_key_event(const gui_event_t *ev);

void shell_applets_layout(const gui_window_t *panel, int left_limit);
int shell_applets_left(void);
void shell_applets_update(gui_window_t *panel, gui_redraw_t *dirty);
/* Sleeps until the compositor or an applet's handle has something, or timeout_ms */
void shell_applets_wait(int timeout_ms);
void shell_applets_draw(gui_canvas_t *canvas);
void shell_applets_motion(gui_window_t *panel, gui_redraw_t *dirty, int x, int y);
int shell_applets_click(gui_window_t *panel, gui_redraw_t *dirty, int x, int y);
int shell_applets_event(gui_window_t *panel, gui_redraw_t *dirty, const gui_event_t *ev);
void shell_applets_close(gui_window_t *panel, gui_redraw_t *dirty);
/* Run the applet's update on the next pass of the panel loop. */
void shell_applets_refresh(const shell_applet_t *applet);
void shell_applet_center_text(gui_canvas_t *canvas, gui_rect_t area, int y,
                             const char *label, uint32_t color);

#endif
