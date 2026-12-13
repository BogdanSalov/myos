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
 *
 * Roles (GUI_CREATE value): an ordinary window, a panel or a popup.
 *  - GUI_ROLE_PANEL: a bar of the desktop shell (taskbar, dock). Anchored to
 *    screen edges, no frame, always above the windows, never takes the
 *    keyboard, not in the window list. Its exclusive zone is kept free of
 *    maximized and new windows. Only a privileged client may make one.
 *  - GUI_ROLE_POPUP: a menu of one of the client's own surfaces, placed
 *    relative to it (kept on the screen), no frame, above everything, gets
 *    the keyboard while it is open. A press anywhere outside it and outside
 *    the content of its parent chain dismisses it (GUI_POPUP_DONE; the
 *    client then destroys it). Any client may make one.
 * Privileged = the connection the compositor made itself for the program it
 * started as the shell (compositor -s): the descriptor number is in the
 * environment variable GUI_FD, which gui_connect takes (and removes, so the
 * programs the shell starts are ordinary clients). Such a client may also
 * watch the list of windows (GUI_WATCH -> GUI_WINDOW / GUI_WINDOW_GONE) and
 * activate, minimize or close any window (GUI_MANAGE); every client may do
 * that to its own windows.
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
#define GUI_CREATE      1   // w, h, code = GUI_FLAG_*, value = GUI_ROLE_*, text = title, the memfd attached;
                            // panel: x = GUI_EDGE_* it is anchored to, y = exclusive zone (pixels);
                            // popup: ch = the parent (a surface of this client), x, y in the parent
#define GUI_DAMAGE      2   // win, x, y, w, h: this part of the buffer changed
#define GUI_BUFFER      3   // win, w, h, the new memfd attached (after GUI_RESIZE)
#define GUI_TITLE       4   // win, text
#define GUI_DESTROY     5   // win
#define GUI_FULLSCREEN  6   // win, value: 1 the whole screen (no frame), 0 back to a window;
                            // the compositor decides: GUI_STATE, then GUI_RESIZE to answer
#define GUI_MAXIMIZE    7   // win, value: 1 the work area (screen minus the panels), 0 back; like GUI_FULLSCREEN
#define GUI_WATCH       8   // value 1: send GUI_WINDOW for every window now and on each change (privileged)
#define GUI_MANAGE      9   // code = a window id (GUI_WINDOW), value = GUI_MANAGE_* (privileged, or own window)
// Compositor -> client
#define GUI_CREATED     20  // win, x, y, w, h (where it is on the screen); code, value = screen width, height
#define GUI_FRAME       21  // win: the damage is on the screen
#define GUI_KEY         22  // win, code, value, ch, mods (the focused window)
#define GUI_MOTION      23  // win, x, y (in the window), code = buttons held (bit 0 left)
#define GUI_BUTTON      24  // win, x, y, code = BTN_LEFT / BTN_RIGHT / BTN_MIDDLE, value
#define GUI_WHEEL       25  // win, x, y, value (+1 up)
#define GUI_FOCUS       26  // win, value: 1 got the keyboard, 0 lost it
#define GUI_CLOSE       27  // win: the close button was clicked (the client decides)
#define GUI_RESIZE      28  // win, w, h: the user resized it; answer with GUI_BUFFER
#define GUI_ENTER       29  // win, value: 1 the pointer came in, 0 went out
#define GUI_ERROR       30  // code = errno (a bad request), value = the request type
#define GUI_STATE       31  // win, value: GUI_STATE_* the window has now
#define GUI_POPUP_DONE  32  // win: the popup was dismissed (no longer shown): destroy it
#define GUI_WINDOW      33  // code = window id, value = GUI_STATE_* | GUI_WIN_FOCUSED, text = title,
                            // x, y, w, h: a window appeared or changed (GUI_WATCH)
#define GUI_WINDOW_GONE 34  // code = window id: it was destroyed (GUI_WATCH)

// GUI_CREATE flags
#define GUI_FLAG_NORESIZE   1   // fixed size
#define GUI_FLAG_NODECOR    2   // no title bar or frame

// GUI_CREATE roles
#define GUI_ROLE_WINDOW     0
#define GUI_ROLE_PANEL      1
#define GUI_ROLE_POPUP      2

// Panel anchors: an edge the panel touches. Both opposite edges = the whole
// width / height of the screen (the compositor sends GUI_RESIZE)
#define GUI_EDGE_TOP        1
#define GUI_EDGE_BOTTOM     2
#define GUI_EDGE_LEFT       4
#define GUI_EDGE_RIGHT      8

// GUI_STATE values (bits)
#define GUI_STATE_FULLSCREEN 1  // the whole screen, no frame (F11 or the program asked)
#define GUI_STATE_MAXIMIZED  2  // the work area
#define GUI_STATE_MINIMIZED  4  // not shown (the taskbar or the minimize box)
#define GUI_WIN_FOCUSED      8  // GUI_WINDOW only: it has the keyboard

// GUI_MANAGE actions
#define GUI_MANAGE_ACTIVATE 1   // show (if minimized), raise, focus
#define GUI_MANAGE_MINIMIZE 2
#define GUI_MANAGE_CLOSE    3   // the owner gets GUI_CLOSE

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
// (GUI_FD in the environment: the descriptor the compositor gave its shell)
int gui_connect(void);
void gui_disconnect(void);
int gui_fd(void);           // the socket, for poll() with other descriptors

// A new window (waits for the compositor's answer). NULL and errno on failure
gui_window_t *gui_create(const char *title, int w, int h, int flags);
// A panel (privileged clients only, else EPERM): anchor = GUI_EDGE_*, exclusive =
// pixels along its edge kept free of windows. Its size may differ from w x h:
// GUI_RESIZE follows then (stretched to the screen along both anchored edges)
gui_window_t *gui_create_panel(const char *title, int w, int h, int anchor, int exclusive);
// A popup (menu) of parent at x, y of the parent's contents (moved to stay on the
// screen: see win->x, win->y). It gets the keyboard; GUI_POPUP_DONE: destroy it
gui_window_t *gui_create_popup(gui_window_t *parent, int x, int y, int w, int h);
void gui_destroy(gui_window_t *win);
// The buffer changed in [x, x + w) x [y, y + h); all of it if w or h is 0
int gui_damage(gui_window_t *win, int x, int y, int w, int h);
// A new buffer of w x h (the old contents are copied over), sent with GUI_BUFFER
int gui_resize(gui_window_t *win, int w, int h);
int gui_set_title(gui_window_t *win, const char *title);
// Asks for the whole screen (1) or a window again (0). The compositor answers with
// GUI_STATE and GUI_RESIZE (then gui_resize to the new size, as after a resize)
int gui_set_fullscreen(gui_window_t *win, int on);
// The same for the work area (GUI_STATE_MAXIMIZED)
int gui_set_maximized(gui_window_t *win, int on);
int gui_minimize(gui_window_t *win);
// The window list (privileged): GUI_WINDOW / GUI_WINDOW_GONE events from now on
int gui_watch_windows(int on);
// GUI_MANAGE_* on any window id from GUI_WINDOW (privileged) or an own one
int gui_manage(uint32_t id, int action);
// The screen size from the last GUI_CREATED (0 before the first window)
void gui_screen_size(int *w, int *h);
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
