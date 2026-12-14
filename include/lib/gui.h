#ifndef GUI_H
#define GUI_H

#include "../types.h"

#define GUI_CLIP_MAX 16
typedef struct { int x, y, w, h; } gui_rect_t;

/* Windows of the compositor (apps/compositor) and the client library (lib/gui.c).
 * Client buffers are XRGB8888 memfds shared with the compositor. GUI_DAMAGE
 * announces changes; GUI_FRAME acknowledges presentation. */
#define GUI_SOCKET "/tmp/.compositor"
#define GUI_MAX_W 4096
#define GUI_MAX_H 4096
#define GUI_TITLE_LEN 40

typedef struct {
    uint32_t type;
    uint32_t win;
    int32_t x, y, w, h;
    uint32_t code;
    int32_t value;
    uint32_t ch;
    uint32_t mods;
    char text[GUI_TITLE_LEN];
} gui_msg_t;

#define GUI_CREATE 1
#define GUI_DAMAGE 2
#define GUI_BUFFER 3
#define GUI_TITLE 4
#define GUI_DESTROY 5
#define GUI_FULLSCREEN 6
#define GUI_MAXIMIZE 7
#define GUI_WATCH 8
#define GUI_MANAGE 9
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

#define GUI_FLAG_NORESIZE 1
#define GUI_FLAG_NODECOR 2
#define GUI_ROLE_WINDOW 0
#define GUI_ROLE_PANEL 1
#define GUI_ROLE_POPUP 2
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
    int w, h;
    uint32_t *pixels;
    gui_rect_t clip_stack[GUI_CLIP_MAX];
    int clip_depth;
    int frame_pending;
    int x, y;
    void *user;
    int fd;
    struct gui_window *next;
} gui_window_t;

int gui_connect(void);
void gui_disconnect(void);
int gui_fd(void);
gui_window_t *gui_create(const char *title, int w, int h, int flags);
gui_window_t *gui_create_panel(const char *title, int w, int h, int anchor, int exclusive);
gui_window_t *gui_create_popup(gui_window_t *parent, int x, int y, int w, int h);
void gui_destroy(gui_window_t *win);
int gui_damage(gui_window_t *win, int x, int y, int w, int h);
int gui_resize(gui_window_t *win, int w, int h);
int gui_set_title(gui_window_t *win, const char *title);
int gui_set_fullscreen(gui_window_t *win, int on);
int gui_set_maximized(gui_window_t *win, int on);
int gui_minimize(gui_window_t *win);
int gui_watch_windows(int on);
int gui_manage(uint32_t id, int action);
void gui_screen_size(int *w, int *h);
gui_window_t *gui_window(uint32_t id);
int gui_event(gui_event_t *ev, int timeout_ms);
int gui_pending(void);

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
