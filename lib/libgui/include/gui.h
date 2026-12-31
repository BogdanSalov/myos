#ifndef GUI_H
#define GUI_H

#include <types.h>
#include "gui_canvas.h"
#ifndef __MYOS_KERNEL__
#include <libsys/types.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The protocol between the compositor (system/services/compositor) and its clients.
 *
 * A client connects to the service GUI_SERVICE_NAME of init's registry; the
 * desktop shell gets its privileged channel from the compositor as a startup
 * handle, whose index is in the environment variable GUI_HANDLE_ENV. A program
 * can be the shell of a compositor it starts itself (compositor -s caller, the
 * login screen): it keeps the other end of that channel. Every
 * message in both directions is one gui_msg_t; fields not named below are 0.
 * The first request must be GUI_HELLO. A message of another size, with other
 * handles than described or before GUI_HELLO ends the connection.
 *
 * Buffers: a window has GUI_BUFFERS places for buffers (Surface objects over
 * shared memory). One of them, the last one named by GUI_DAMAGE, is on the
 * screen: the compositor may read it at any time, so the client doesn't draw
 * there. It draws in the other one, sends GUI_DAMAGE for that, and once
 * GUI_FRAME with the same serial came the first one is free again. A window is
 * shown from its first GUI_DAMAGE on; a new size comes with the first
 * GUI_DAMAGE of a buffer of that size.
 *
 * Drag and drop: whatever a program can put into a VMO goes from one window to
 * another (or to a place in the same one). The kinds of the contents have names,
 * MIME types where there is one; the same thing may be offered as several kinds,
 * the best first.
 *
 *   source                      compositor                   window under the pointer
 *   GUI_DRAG_DATA (each kind)
 *   GUI_DRAG_START         ->   GUI_DRAG_OVER (names)   ->
 *                                                       <-   GUI_DRAG_ANSWER
 *                               the button is released:
 *                               GUI_DROP (contents)     ->
 *                          <-   GUI_DRAG_END            <-   GUI_DRAG_FINISH
 *
 * Only the window the user lets go over gets the contents, only the kind it asked for,
 * and what they were when the drag started. Ctrl means copy, Shift move, Esc ends it.
 */
#define GUI_PROTOCOL_VERSION 3
#define GUI_SERVICE_NAME "gui"
#define GUI_HANDLE_ENV  "GUI_HANDLE"

#define GUI_MAX_W       4096
#define GUI_MAX_H       4096
#define GUI_TITLE_LEN   96      /* bytes of UTF-8 with the final 0 */
#define GUI_BUFFERS     2
#define GUI_DAMAGE_MAX  5
typedef struct { uint16_t x, y, w, h; } gui_damage_rect_t;
/* Destination extent (0,0 = native buffer size), opacity 0..255.
 * Positions apply only to subsurfaces. Rotation is clockwise.
 * Each entry is 24 bytes; four fit the existing 96-byte payload. */
typedef struct {
    uint32_t win;
    int32_t x, y;
    uint16_t w, h;
    uint8_t opacity, transform, flags, slot;
    uint32_t serial;
} gui_scene_change_t;

typedef struct {
    uint32_t type;
    uint32_t win;               /* the window's id */
    int32_t x, y, w, h;
    uint32_t code;
    int32_t value;
    uint32_t ch;
    uint32_t mods;
    union {
        char text[GUI_TITLE_LEN];
        gui_damage_rect_t regions[GUI_DAMAGE_MAX];
        gui_scene_change_t scene_changes[4];
    };
 } gui_msg_t;
/* Keep v3 wire compatibility even when built with another compiler. */
typedef char gui_scene_change_size_check[sizeof(gui_scene_change_t)==24 ? 1 : -1];
typedef char gui_message_size_check[sizeof(gui_msg_t)==136 ? 1 : -1];

#define GUI_NONE        0       /* from gui_event: an event libgui used itself (an open menu) */

/* --- Requests. One that can't be done is answered with GUI_ERROR -------- */

/* A new window, GUI_CREATED answers. value = GUI_ROLE_*, w, h = its size,
 * code = GUI_FLAG_*, text = title; + the Surface for buffer 0.
 * Panel: x = GUI_EDGE_*, y = pixels along its edge to keep free.
 * Popup: ch = id of the window it belongs to, x, y = position in it.
 * Dialog: ch = id of its window */
#define GUI_CREATE      1
/* The contents are in buffer value now: ch = serial, for GUI_FRAME (a counter
 * of the client), code = number of regions that changed */
#define GUI_DAMAGE      2
/* Buffer value (not the one on the screen: EBUSY) is this w x h Surface */
#define GUI_BUFFER      3
#define GUI_TITLE       4       /* text */
#define GUI_DESTROY     5
#define GUI_FULLSCREEN  6       /* value: on. GUI_STATE and GUI_RESIZE follow */
#define GUI_MAXIMIZE    7       /* value: on. The same */
#define GUI_WATCH       8       /* trusted; value: on. Sends GUI_WINDOW..., GUI_LAYOUT,
                                 * GUI_HOTKEY */
#define GUI_MANAGE      9       /* code = window id (any for the shell), value = GUI_MANAGE_* */
#define GUI_MOVE        10      /* x, y; kept in reach. Answered by a GUI_FRAME */
#define GUI_KEYBOARD    11      /* trusted: code = keyboard layout to make active */
#define GUI_HELLO       12      /* code = GUI_PROTOCOL_VERSION, GUI_WELCOME answers */
/* A picture of the screen from x, y on, w x h, into the client's Surface that
 * comes with it (of that size, WRITE right): the windows as they are now,
 * without the pointer. GUI_CAPTURED answers. Any client may: a desktop only has
 * programs of one subject (and the system's) */
#define GUI_CAPTURE     13
/* value: the pointer is drawn over the contents of the window (at first it is) */
#define GUI_POINTER     14
/* trusted: the desktop ends (the user logs out). Every client sees its channel close */
#define GUI_QUIT        19

/* What is about to be dragged as one kind: text = its name, value = bytes, + a VMO with
 * them (READ and DUPLICATE). Once for every kind, then GUI_DRAG_START takes them */
#define GUI_DRAG_DATA   15
/* The user drags that out of window win: only while the left button pressed there
 * is held (EAGAIN: it isn't any more). code = GUI_DRAG_COPY | GUI_DRAG_MOVE, what may be
 * done with it. w, h > 0: a picture that follows the pointer, + its Surface; x, y = the
 * pointer in it (it may be beside it). The window gets no release of the button but GUI_DRAG_END */
#define GUI_DRAG_START  16
/* To every GUI_DRAG_OVER: ch = its ch, code = what a drop there would do (one of
 * GUI_DRAG_*, 0: nothing), text = the kind it wants */
#define GUI_DRAG_ANSWER 17
/* To GUI_DROP: code = what was done (0: nothing). GUI_DRAG_MOVE: the window has the
 * contents, so the source removes them on its side */
#define GUI_DRAG_FINISH 18

#define GUI_DRAG_COPY   1
#define GUI_DRAG_MOVE   2
#define GUI_DRAG_KINDS  4               /* at most, their names fit in text with a space after each */
#define GUI_DRAG_MAX_SIZE (32u << 20)   /* bytes of one kind */
#define GUI_DRAG_MAX_W  256             /* of the picture */
#define GUI_DRAG_MAX_H  256

/* Kinds every program should know. UTF-8, lines end with \n */
#define GUI_KIND_TEXT   "text/plain"
/* Files and folders: absolute paths, each with its terminating 0. They are names, not
 * contents: who takes them moves them itself and answers GUI_DRAG_COPY */
#define GUI_KIND_FILES  "application/x-myos-files"

/* --- Events ------------------------------------------------------------- */

#define GUI_CREATED     20      /* x, y = position; w, h = the size it should have */
#define GUI_FRAME       21      /* ch = serial of the last GUI_DAMAGE, now on the screen */
/* mods = INPUT_MOD_* in the input events; x, y = in the window's contents */
#define GUI_KEY         22      /* code = KC_*, value = 0 up, 1 down, 2 repeat, ch = character */
#define GUI_MOTION      23      /* x, y, code = held buttons */
#define GUI_BUTTON      24      /* x, y, code = BTN_*, value = 1 down */
#define GUI_WHEEL       25      /* x, y, value > 0: away from the user */
#define GUI_FOCUS       26      /* value: has the keyboard */
#define GUI_CLOSE       27      /* the user wants it closed */
#define GUI_RESIZE      28      /* w, h: answer with a buffer of about that size */
#define GUI_ENTER       29      /* value = 1: the pointer came (x, y), 0: it left */
/* code = errno, value = the request's type, win = its window, ch = its value */
#define GUI_ERROR       30
#define GUI_STATE       31      /* value = GUI_STATE_* */
#define GUI_POPUP_DONE  32      /* the popup is not shown any more: destroy it */
/* To watchers. code = window id, value = GUI_STATE_* | GUI_WIN_*, x, y, w, h,
 * text = title: an ordinary window is there or changed */
#define GUI_WINDOW      33
#define GUI_WINDOW_GONE 34      /* code = window id */
/* To watchers: the keyboard layouts; code = the active one, value = their count,
 * text = their short names joined by ',' ("EN,UA") */
#define GUI_LAYOUT      35
#define GUI_WELCOME     36      /* code = the version, w, h = the screen */

/* To watchers: a key that is theirs whichever window has the keyboard (the
 * volume and media keys, Print Screen); code = KC_*, value = 1 down, 2 repeat, mods. No
 * window gets it */
#define GUI_HOTKEY      37
#define GUI_CAPTURED    38      /* the picture GUI_CAPTURE asked for is ready */

/* Something is dragged over the contents of the window: x, y, mods, code = what the user
 * lets be done with it (GUI_DRAG_*), text = the names of its kinds, each with a space
 * after it, ch = for GUI_DRAG_ANSWER. No other pointer events come during a drag */
#define GUI_DRAG_OVER   39
#define GUI_DRAG_LEAVE  40      /* not any more, and it wasn't dropped here */
/* Dropped here: x, y, mods, code = what the window answered it would do, text = the kind,
 * value = bytes, + a VMO with them (READ, MAP) */
#define GUI_DROP        41
/* To the source: code = what was done with it, GUI_DRAG_*, 0: nothing */
#define GUI_DRAG_END    42

#define GUI_FLAG_NORESIZE 1
#define GUI_FLAG_NODECOR 2
#define GUI_FLAG_ARGB    4       /* straight alpha: 0xAARRGGBB; default XRGB */
#define GUI_ROLE_SUBSURFACE 5  /* visual-only child; coordinates in parent destination */
#define GUI_SCENE_APPLY 43     /* code = count; scene_changes; no handles */
#define GUI_BUFFER_CHECKED 45 /* GUI_BUFFER with synchronous GUI_BUFFER_READY */
#define GUI_BUFFER_READY 46
#define GUI_SCENE_APPLIED 44  /* transaction accepted; not presentation feedback */
#define GUI_SCENE_MAX 4
#define GUI_SCENE_VISUAL 1
#define GUI_SCENE_BUFFER 2
#define GUI_TRANSFORM_NORMAL 0
#define GUI_TRANSFORM_90 1
#define GUI_TRANSFORM_180 2
#define GUI_TRANSFORM_270 3
#define GUI_FEATURE_SCENE 1   /* GUI_WELCOME.mods */
#define GUI_FEATURE_WINDOW_TILE 2
#define GUI_FEATURE_REGIONS 4
/* Surface-local rectangles, independent of buffer damage. code = count,
 * value = 1 resets the default (requires count=0); value=0 sets the list.
 * Empty input list makes contents click-through; default input is full.
 * Opaque hints promise alpha=255 for all pixels in the named regions.
 * Empty/default opaque list supplies no extra hints. No handles.
 * GUI_REGION_READY.value names the accepted request. */
#define GUI_INPUT_REGION 47
#define GUI_OPAQUE_REGION 48
#define GUI_REGION_READY 49
#define GUI_SURFACE_REGIONS_MAX GUI_DAMAGE_MAX
#define GUI_FEATURE_BUFFER_RELEASE 8
/* Opt in per surface; request has no payload or handle. READY acknowledges.
 * RELEASE.value is the old front slot, RELEASE.ch its last commit serial.
 * It means the compositor no longer reads that slot, not that a frame was
 * presented. Separate from GUI_FRAME. No release for an in-place commit.
 * Clients must avoid aliasing a released slot with another active surface. */
#define GUI_ENABLE_BUFFER_RELEASE 50
#define GUI_BUFFER_RELEASE_READY 51
#define GUI_BUFFER_RELEASE 52
#define GUI_FEATURE_CONFIGURE_SERIAL 16
#define GUI_FLAG_CONFIGURE_SERIAL 8 /* opt in at creation; GUI_RESIZE.ch is nonzero */
#define GUI_ACK_CONFIGURE 53       /* ch = latest GUI_RESIZE.ch */
#define GUI_CONFIGURE_ACKED 54     /* ch = accepted configuration serial */
#define GUI_FEATURE_VIEWPORT 32
#define GUI_VIEWPORT 55       /* child only; x,y,w,h source crop; all zero resets */
#define GUI_VIEWPORT_READY 56
#define GUI_FEATURE_SURFACE_FILTER 64
#define GUI_SURFACE_FILTER 57 /* child only; value = GUI_FILTER_* */
#define GUI_SURFACE_FILTER_READY 58
#define GUI_FILTER_NEAREST 0
#define GUI_FILTER_LINEAR 1
#define GUI_FEATURE_AFFINE 128
#define GUI_SURFACE_AFFINE 59 /* child leaf only; value=0 reset, 1 matrix in payload */
#define GUI_SURFACE_AFFINE_READY 60
#define GUI_FEATURE_ANIMATION 256
#define GUI_SURFACE_ANIMATE 61 /* code=properties (0 cancels), x,y,target opacity=value,
                                * w=duration ms,h=easing,ch=client cookie */
#define GUI_ANIMATION_READY 62
#define GUI_FEATURE_WINDOW_METRICS 512
#define GUI_SUBSCRIBE_METRICS 64 /* owned top-level window; value=1 subscribe, 0 unsubscribe */
#define GUI_WINDOW_METRICS 65 /* frame x,y,w,h; code/value=work w/h; ch/mods=screen w/h */
#define GUI_ANIMATION_DONE 63 /* ch=cookie, value=1 completed, 0 canceled; not presentation */
#define GUI_ANIMATE_POSITION 1
#define GUI_ANIMATE_OPACITY 2
#define GUI_EASE_LINEAR 0
#define GUI_EASE_SMOOTH 1
#define GUI_EASE_OUT_CUBIC 2
#define GUI_ANIMATION_MAX_MS 10000
#define GUI_AFFINE_ONE 65536
/* Signed 16.16 coefficients: x'=a*x+b*y+tx, y'=c*x+d*y+ty.
 * Applied after crop, quarter-turn and destination scaling, around the
 * child's existing origin. NULL resets the additional transform. */
typedef struct { int32_t a,b,c,d,tx,ty; } gui_affine_t;
#define GUI_ROLE_WINDOW 0
#define GUI_ROLE_PANEL 1
#define GUI_ROLE_POPUP 2
#define GUI_ROLE_DESKTOP 3
/* A modal window of one of the client's own windows: framed, placed over the
 * middle of it, kept above it; the parent gets no input and its activation
 * goes to the dialog while it is open. Not in the window list. */
#define GUI_ROLE_DIALOG 4
#define GUI_EDGE_TOP 1
#define GUI_EDGE_BOTTOM 2
#define GUI_EDGE_LEFT 4
#define GUI_EDGE_RIGHT 8
#define GUI_STATE_FULLSCREEN 1
#define GUI_STATE_MAXIMIZED 2
#define GUI_STATE_MINIMIZED 4
#define GUI_WIN_FOCUSED 8
#define GUI_WIN_URGENT 16       /* wanted the keyboard while the user worked elsewhere */
#define GUI_STATE_TILED 32
#define GUI_MANAGE_ACTIVATE 1
#define GUI_MANAGE_MINIMIZE 2
#define GUI_MANAGE_CLOSE 3
/* Requires GUI_FEATURE_WINDOW_TILE; same ownership rules as GUI_MANAGE. */
#define GUI_MANAGE_TILE_LEFT 4
#define GUI_MANAGE_TILE_RIGHT 5
#define GUI_MANAGE_TILE_TOP_LEFT 6
#define GUI_MANAGE_TILE_TOP_RIGHT 7
#define GUI_MANAGE_TILE_BOTTOM_LEFT 8
#define GUI_MANAGE_TILE_BOTTOM_RIGHT 9
#define GUI_MANAGE_MAXIMIZE 10
#define GUI_MANAGE_RESTORE 11  /* leave maximize/tile; activation unminimizes */

#ifndef __MYOS_KERNEL__
typedef gui_msg_t gui_event_t;

typedef struct {
    uint32_t *pixels;           /* NULL: none */
    int w, h;
    mx_handle_t surface;        /* to send it (again) */
    int sent;                   /* the compositor has it */
} gui_buffer_t;

/*
 * Draw into canvas, then call gui_damage for all that was drawn, before the
 * next gui_event: the canvas moves on to the other buffer when the frame is on
 * the screen, and only damaged parts are copied there. While frame_pending is
 * set the last frame isn't shown yet; drawing then may be seen half done.
 */
typedef struct {
    int x,y,width,height,avail_width,avail_height,screen_width,screen_height;
} gui_window_metrics_t;
typedef struct gui_window {
    uint32_t id;
    gui_canvas_t canvas;
    int frame_pending;
    gui_window_metrics_t metrics;
    int metrics_valid;
    int x, y;                   /* where it was created or put by gui_move */
    void *user;
    gui_buffer_t buf[GUI_BUFFERS];
    int draw;                   /* canvas is this buffer */
    int front;                  /* the last one damaged, -1: none yet */
    uint32_t serial;            /* of the last gui_damage */
    gui_rect_t stale[GUI_DAMAGE_MAX];   /* damaged since the buffers were the same */
    int stale_count;
    struct gui_window *next;
} gui_window_t;

gui_canvas_t *gui_canvas_from_window(gui_window_t *win);

/* Waits for the compositor's answer. ENOENT: it isn't there (yet) */
int gui_connect(void);
/* The same over a channel to a compositor that this program started (compositor
 * -s caller). It becomes the library's, or is closed */
int gui_connect_over(mx_handle_t channel);
void gui_disconnect(void);
gui_window_t *gui_create(const char *title, int w, int h, int flags);
/* Privileged surface sized to the screen reported by gui_screen_size(). */
gui_window_t *gui_create_desktop(int w, int h);
gui_window_t *gui_create_panel(const char *title, int w, int h, int anchor, int exclusive);
gui_window_t *gui_create_popup(gui_window_t *parent, int x, int y, int w, int h);
/* A modal dialog window over parent (GUI_ROLE_DIALOG); flags as gui_create. */
gui_window_t *gui_create_dialog(gui_window_t *parent, const char *title, int w, int h, int flags);
/* A visual-only child, clipped to all ancestor contents, above its parent.
 * Destroy children before their parent on the client; server removes the subtree.
 * ARGB is straight alpha; old drawing routines produce XRGB, so fill alpha explicitly. */
gui_window_t *gui_create_subsurface(gui_window_t *parent, int x, int y, int w, int h, int flags);
/* Feature bits from GUI_WELCOME; zero on an old server. */
uint32_t gui_features(void);
/* Atomically apply up to GUI_SCENE_MAX states and/or new buffers.
 * flags = GUI_SCENE_VISUAL and/or GUI_SCENE_BUFFER; libgui fills slot/serial.
 * For buffer entries, draw into the canvas first and wait for prior GUI_FRAME.
 * Waits for acceptance, not display. Scaling/rotation/position are child-only;
 * non-child visual entries require x=y=w=h=transform=0. */
int gui_scene_commit(const gui_scene_change_t *changes, int count);
/* Convenience for visual-only updates; flags, slot and serial are ignored. */
int gui_scene_apply(const gui_scene_change_t *changes, int count);
/* Set contents input rectangles in buffer coordinates (non-child surfaces).
 * count=-1 resets to default; count=0 accepts no pointer input. Decorations
 * and existing pointer grabs retain their normal behavior. */
int gui_set_input_region(gui_window_t *win, const gui_rect_t *rects, int count);
/* Optional alpha=255 promise in buffer coordinates, including subsurfaces.
 * count=0 clears hints. Clear obsolete hints before committing translucent
 * pixels; add new hints only when current and future buffers satisfy them.
 * Regions persist across resize, clipped to the current buffer. */
int gui_set_opaque_region(gui_window_t *win, const gui_rect_t *rects, int count);
/* Crop a visual subsurface in buffer coordinates; NULL resets. The existing
 * scene destination extent scales the crop; zero extent uses crop size.
 * A later buffer too small for the crop resets it. Immediate, acknowledged. */
int gui_set_viewport(gui_window_t *win, const gui_rect_t *source);
/* Opt-in bilinear sampling of a visual subsurface; nearest is default. */
int gui_set_surface_filter(gui_window_t *win, int filter);
int gui_set_surface_affine(gui_window_t *win, const gui_affine_t *matrix);
/* Animate the selected visual properties from their current values. Position
 * is child-only. Opacity is contents-only, not decorations or input. Replacing
 * or manually changing visual state cancels the old animation. flags=0 cancels.
 * Completion is an ordinary gui_event, not a frame presentation guarantee. */
int gui_animate_surface(gui_window_t *win, unsigned flags, int x, int y,
                        int opacity, int duration_ms, int easing, uint32_t cookie);
/* Subscribe to explicit release events, delivered by gui_event().
 * The default libgui drawing/canvas API still paces drawing with GUI_FRAME. */
int gui_enable_buffer_release(gui_window_t *win);
void gui_destroy(gui_window_t *win);
int gui_damage_regions(gui_window_t *win, const gui_rect_t *regions, int count);
int gui_damage(gui_window_t *win, int x, int y, int w, int h);
/* A canvas of the new size with the old contents where they fit. The screen
 * shows it with the next gui_damage */
int gui_resize(gui_window_t *win, int w, int h);
/* For windows created with GUI_FLAG_CONFIGURE_SERIAL. Acknowledge the latest
 * GUI_RESIZE.ch before committing a buffer of the requested dimensions.
 * A superseded serial fails with EAGAIN. ACK alone does not apply geometry.
 * Legacy windows do not need to acknowledge. */
int gui_ack_configure(gui_window_t *win, uint32_t serial);
int gui_set_title(gui_window_t *win, const char *title);
int gui_move(gui_window_t *win, int x, int y);
int gui_set_fullscreen(gui_window_t *win, int on);
int gui_set_maximized(gui_window_t *win, int on);
int gui_minimize(gui_window_t *win);
/* Whether the mouse pointer is seen over the contents (0: a film on the full screen) */
int gui_show_pointer(gui_window_t *win, int on);
int gui_watch_windows(int on);
int gui_quit(void);             /* GUI_QUIT */
int gui_manage(uint32_t id, int action);
/* Trusted: makes keyboard layout `group` active (GUI_LAYOUT tells the watchers) */
int gui_set_keyboard_layout(int group);
void gui_screen_size(int *w, int *h);
/* One initial subscription round trip; subsequent updates arrive as events. */
int gui_subscribe_window_metrics(gui_window_t *win);
int gui_get_window_metrics(const gui_window_t *win,gui_window_metrics_t *out);
/* A picture of this part of the screen, all of it inside; waits for it. The
 * caller frees it with gui_buffer_free */
int gui_capture(int x, int y, int w, int h, gui_buffer_t *out);
/* w x h zeroed pixels: the picture of a drag (0, or -1 with errno) */
int gui_buffer_create(gui_buffer_t *b, int w, int h);
void gui_buffer_free(gui_buffer_t *b);
gui_window_t *gui_window(uint32_t id);
int gui_event(gui_event_t *ev, int timeout_ms);
int gui_pending(void);
/* The connection, for programs using their own port (READABLE, PEER_CLOSED;
 * then gui_event). Events may be queued already: gui_pending().
 * Prefer gui_wait_sources for library-owned service notifications as well. */
mx_handle_t gui_handle(void);
/* One native wait for GUI, internal notifications and up to
 * MX_WAIT_MANY_MAX-2 borrowed application handles (flags must be zero).
 * Queued GUI events make the wait nonblocking. On 1, drain gui_event(ev, 0)
 * when *gui_ready is nonzero; inspect each source.pending and acknowledge its
 * signal using the native object API. 0: timeout/interruption; -1: errno.
 * Single-threaded event-loop API; never transfers or closes caller handles. */
int gui_wait_sources(mx_wait_item_t *sources, uint32_t count, int timeout_ms, int *gui_ready);
/* Same wait with a native nanosecond duration, e.g. a video frame deadline. */
int gui_wait_sources_for(mx_wait_item_t *sources, uint32_t count, mx_duration_t timeout, int *gui_ready);

/* Drag and drop, as the protocol above has it. Programs start with gui_drag.h; the
 * widgets with text need no code for it. */
typedef struct {
    const char *kind;           /* GUI_KIND_* or another name */
    const void *data;
    size_t size;
} gui_drag_data_t;

/* From a GUI_MOTION of win with the left button held. 0: GUI_DRAG_END will come (also
 * when the button was released meanwhile). picture: may be NULL, else x, y = the pointer in
 * it; it can be freed at once */
int gui_drag_start(gui_window_t *win, const gui_drag_data_t *data, int count, unsigned actions,
                   gui_buffer_t *picture, int x, int y);
/* The window of this program that is the source of the drag now, else 0 */
uint32_t gui_drag_source(void);
/* The answer to the last GUI_DRAG_OVER, before the next gui_event (which says no in its
 * place): a drop here takes this kind and does action. */
int gui_drag_answer(const char *kind, unsigned action);
/* The contents that came with the last GUI_DROP, until the next gui_event: malloc'd, with
 * a 0 after them (not counted in size), NULL: no memory */
char *gui_drop_read(size_t *size);
/* What was done with them: before the next gui_event, else it was nothing */
void gui_drop_finish(unsigned action);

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

#ifdef __cplusplus
}
#endif

#endif
