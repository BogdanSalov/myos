#ifndef GUI_H
#define GUI_H

#include <types.h>
#include "gui_canvas.h"


/* Windows of the compositor and client library. Pixel storage is a shared VMO;
 * Surface capabilities and GUI messages travel over kernel channels. */
#define GUI_MAX_W 4096
#define GUI_MAX_H 4096
#define GUI_TITLE_LEN 40
#define GUI_SERVICE_NAME "gui"

#define GUI_DAMAGE_MAX 5
typedef struct { uint16_t x, y, w, h; } gui_damage_rect_t;

typedef struct {
    uint32_t type;
    uint32_t win;
    int32_t x, y, w, h;
    uint32_t code;
    int32_t value;
    uint32_t ch;
    uint32_t mods;
    union {
        char text[GUI_TITLE_LEN];
        /* GUI_DAMAGE: code is the region count, x/y/w/h retain the bounds. */
        gui_damage_rect_t regions[GUI_DAMAGE_MAX];
    };
} gui_msg_t;

#define GUI_NONE 0               /* From gui_event: an event libgui used itself (an open menu) */
#define GUI_CREATE 1
#define GUI_DAMAGE 2
#define GUI_BUFFER 3
#define GUI_TITLE 4
#define GUI_DESTROY 5
#define GUI_FULLSCREEN 6
#define GUI_MAXIMIZE 7
#define GUI_WATCH 8
#define GUI_MANAGE 9
#define GUI_MOVE 10
#define GUI_KEYBOARD 11          /* trusted: code = keyboard layout to make active */
#define GUI_CREATED 20
#define GUI_FRAME 21
#define GUI_KEY 22
#define GUI_MOTION 23
#define GUI_BUTTON 24
#define GUI_WHEEL 25
#define GUI_FOCUS 26
#define GUI_CLOSE 27
#define GUI_RESIZE 28
#define GUI_ENTER 29
#define GUI_ERROR 30
#define GUI_STATE 31
#define GUI_POPUP_DONE 32
#define GUI_WINDOW 33
#define GUI_WINDOW_GONE 34
/* To watchers: the keyboard layouts; code = the active one, value = their count,
 * text = their short names joined by ',' ("EN,UA") */
#define GUI_LAYOUT 35

#define GUI_FLAG_NORESIZE 1
#define GUI_FLAG_NODECOR 2
#define GUI_ROLE_WINDOW 0
#define GUI_ROLE_PANEL 1
#define GUI_ROLE_POPUP 2
#define GUI_ROLE_DESKTOP 3
/* A modal window of one of the client's own windows (ch = its id): framed,
 * placed over the middle of it, kept above it; the parent gets no input and
 * its activation goes to the dialog while it is open. Not in the window list. */
#define GUI_ROLE_DIALOG 4
#define GUI_EDGE_TOP 1
#define GUI_EDGE_BOTTOM 2
#define GUI_EDGE_LEFT 4
#define GUI_EDGE_RIGHT 8
#define GUI_STATE_FULLSCREEN 1
#define GUI_STATE_MAXIMIZED 2
#define GUI_STATE_MINIMIZED 4
#define GUI_WIN_FOCUSED 8
#define GUI_MANAGE_ACTIVATE 1
#define GUI_MANAGE_MINIMIZE 2
#define GUI_MANAGE_CLOSE 3

#ifndef __MYOS_KERNEL__
typedef gui_msg_t gui_event_t;
typedef struct gui_window {
    uint32_t id;
    gui_canvas_t canvas;
    int frame_pending;
    int x, y;
    void *user;
    int vmo;                    // client-side VMO handle
    int surface;                // client-side Surface resource
    struct gui_window *next;
} gui_window_t;

gui_canvas_t *gui_canvas_from_window(gui_window_t *win);

int gui_connect(void);
void gui_disconnect(void);
gui_window_t *gui_create(const char *title, int w, int h, int flags);
/* Privileged surface sized to the screen reported by gui_screen_size(). */
gui_window_t *gui_create_desktop(int w, int h);
gui_window_t *gui_create_panel(const char *title, int w, int h, int anchor, int exclusive);
gui_window_t *gui_create_popup(gui_window_t *parent, int x, int y, int w, int h);
/* A modal dialog window over parent (GUI_ROLE_DIALOG); flags as gui_create. */
gui_window_t *gui_create_dialog(gui_window_t *parent, const char *title, int w, int h, int flags);
void gui_destroy(gui_window_t *win);
int gui_damage_regions(gui_window_t *win, const gui_rect_t *regions, int count);
int gui_damage(gui_window_t *win, int x, int y, int w, int h);
int gui_resize(gui_window_t *win, int w, int h);
int gui_set_title(gui_window_t *win, const char *title);
int gui_move(gui_window_t *win, int x, int y);
int gui_set_fullscreen(gui_window_t *win, int on);
int gui_set_maximized(gui_window_t *win, int on);
int gui_minimize(gui_window_t *win);
int gui_watch_windows(int on);
int gui_manage(uint32_t id, int action);
/* Trusted: makes keyboard layout `group` active (GUI_LAYOUT tells the watchers) */
int gui_set_keyboard_layout(int group);
void gui_screen_size(int *w, int *h);
gui_window_t *gui_window(uint32_t id);
int gui_event(gui_event_t *ev, int timeout_ms);
int gui_pending(void);
/* For libgui itself (gui_menu.c): sees every event before gui_event returns it;
 * one it uses (nonzero) reaches the program as GUI_NONE. */
void gui_set_event_filter(int (*filter)(const gui_event_t *));

/* Clip coordinates are absolute in the window. Push intersects with the top.
 * A zero-sized clip suppresses drawing. The base clip cannot be popped.
 * Resize resets the stack to the new framebuffer bounds. */
void gui_clip_reset(gui_window_t *win);
int gui_clip_push(gui_window_t *win, int x, int y, int w, int h);
int gui_clip_pop(gui_window_t *win);
void gui_pixel(gui_window_t *win, int x, int y, uint32_t rgb);
void gui_fill(gui_window_t *win, int x, int y, int w, int h, uint32_t rgb);
int gui_text(gui_window_t *win, int x, int y, const char *s, uint32_t rgb, int scale);
#endif
#endif
