#ifndef GUI_H
#define GUI_H

#include "../types.h"

/*
 * Windows of the compositor (apps/compositor) and the client library (lib/gui.c)
 *
 * A client connects to the compositor's socket. Every window has a buffer of
 * w x h pixels (XRGB8888: 0x00RRGGBB, rows of w * 4 bytes) in a memfd that the
 * client draws into and sends to the compositor with GUI_CREATE (or GUI_BUFFER
 * after a resize): both map the same pages, nothing is copied. GUI_DAMAGE says
 * a part changed; GUI_FRAME comes back when it is on the screen (draw the next
 * frame of an animation then). Input goes to the window under the pointer
 * (mouse) or the focused one (keys).
 *
 * Every message is one gui_msg_t (a stream socket, so they come whole and in
 * order); the memfd travels with GUI_CREATE / GUI_BUFFER (SCM_RIGHTS).
 */

#define GUI_SOCKET      "/tmp/.compositor"
#define GUI_MAX_W       4096
#define GUI_MAX_H       4096
#define GUI_TITLE_LEN   40

typedef struct {
    uint32_t type;          // GUI_*
    uint32_t win;           // window id (given by the compositor)
    int32_t x, y, w, h;
    uint32_t code;          // key code (KC_*), button (BTN_*), flags, error
    int32_t value;          // key: 1 pressed, 0 released, 2 repeat; button 1 / 0; wheel steps
    uint32_t ch;            // key: the character from the keymap ('a', 'A', 3 for Ctrl+C, KEY_UP...)
    uint32_t mods;          // INPUT_MOD_* (input.h)
    char text[GUI_TITLE_LEN];
} gui_msg_t;

// Client -> compositor
#define GUI_CREATE      1   // w, h, code = GUI_FLAG_*, text = title, the memfd attached
#define GUI_DAMAGE      2   // win, x, y, w, h: this part of the buffer changed
#define GUI_BUFFER      3   // win, w, h, the new memfd attached (after GUI_RESIZE)
#define GUI_TITLE       4   // win, text
#define GUI_DESTROY     5   // win
#define GUI_FULLSCREEN  6   // win, value: 1 the whole screen (no frame), 0 back to a window;
                            // the compositor decides: GUI_STATE, then GUI_RESIZE to answer
// Compositor -> client
#define GUI_CREATED     20  // win, x, y, w, h (where it is on the screen)
#define GUI_FRAME       21  // win: the damage is on the screen
#define GUI_KEY         22  // win, code, value, ch, mods (the focused window)
#define GUI_MOTION      23  // win, x, y (in the window), code = buttons held (bit 0 left)
#define GUI_BUTTON      24  // win, x, y, code = BTN_LEFT / BTN_RIGHT / BTN_MIDDLE, value
#define GUI_WHEEL       25  // win, x, y, value (+1 up)
#define GUI_FOCUS       26  // win, value: 1 got the keyboard, 0 lost it
#define GUI_CLOSE       27  // win: the close button was clicked (the client decides)
#define GUI_RESIZE      28  // win, w, h: the user resized it; answer with GUI_BUFFER
#define GUI_ENTER       29  // win, value: 1 the pointer came in, 0 went out
#define GUI_ERROR       30  // code = errno (a bad request)
#define GUI_STATE       31  // win, value: GUI_STATE_* the window has now

// GUI_CREATE flags
#define GUI_FLAG_NORESIZE   1   // fixed size
#define GUI_FLAG_NODECOR    2   // no title bar or frame

// GUI_STATE values
#define GUI_STATE_FULLSCREEN 1  // the whole screen, no frame (F11 or the program asked)

#ifndef __MYOS_KERNEL__

typedef gui_msg_t gui_event_t;

typedef struct gui_window {
    uint32_t id;
    int w, h;               // size of the buffer
    uint32_t *pixels;       // w * h, row after row
    int frame_pending;      // damage sent, GUI_FRAME not back yet
    int x, y;               // on the screen (GUI_CREATED)
    void *user;             // for the program
    int fd;                 // memfd of the buffer
    struct gui_window *next;
} gui_window_t;

// 0, or -1 with errno (ECONNREFUSED: no compositor runs)
int gui_connect(void);
void gui_disconnect(void);
int gui_fd(void);           // the socket, for poll() with other descriptors

// A new window (waits for the compositor's answer). NULL and errno on failure
gui_window_t *gui_create(const char *title, int w, int h, int flags);
void gui_destroy(gui_window_t *win);
// The buffer changed in [x, x + w) x [y, y + h); all of it if w or h is 0
int gui_damage(gui_window_t *win, int x, int y, int w, int h);
// A new buffer of w x h (the old contents are copied over), sent with GUI_BUFFER
int gui_resize(gui_window_t *win, int w, int h);
int gui_set_title(gui_window_t *win, const char *title);
// Asks for the whole screen (1) or a window again (0). The compositor answers with
// GUI_STATE and GUI_RESIZE (then gui_resize to the new size, as after a resize)
int gui_set_fullscreen(gui_window_t *win, int on);
gui_window_t *gui_window(uint32_t id);

// Next event: 1 (in *ev), 0 timeout (ms, -1: wait), -1 the compositor is gone.
// GUI_FRAME also clears win->frame_pending
int gui_event(gui_event_t *ev, int timeout_ms);
// Events waiting in the library (read from the socket already)
int gui_pending(void);

// Drawing helpers on a window buffer (clipped)
void gui_fill(gui_window_t *win, int x, int y, int w, int h, uint32_t rgb);
// 8x8 font scaled by scale (1, 2...): returns the x after the text
int gui_text(gui_window_t *win, int x, int y, const char *s, uint32_t rgb, int scale);

#endif

#endif
