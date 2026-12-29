#ifndef COMPOSITOR_H
#define COMPOSITOR_H

/*
 * The compositor's modules. State belongs to one module each and is changed
 * through its functions:
 *
 *   compositor.c  start, the event loop, pacing of the frames
 *   client.c      connections: the table, the queue of events to each
 *   request.c     the protocol: what a client's message does
 *   buffer.c      clients' Surfaces (window buffers) mapped here
 *   window.c      the window table, stacking order, geometry (desk)
 *   policy.c      focus, popups, dialogs, work area, window states
 *   snap.c        work-area tiling geometry and pointer snap zones
 *   input.c       keyboard and mouse (input)
 *   drag.c        drag and drop between windows
 *   launch.c      the shell and the programs of the command line
 *   title.c       the font of the title bars
 *   damage.c      what has to be drawn again
 *   scene.c       which part of each window can be seen
 *   render.c      drawing (screen)
 */

#include <stdint.h>
#include <fb.h>
#include <gui.h>
#include <gui_draw.h>
#include <keymap.h>
#include <libsys.h>
#include "output.h"
#include "scene_graph.h"
#include "scene_snapshot.h"
#include "render_device.h"

#define INITIAL_CLIENTS 16
#define SYSTEM_WAIT_SLOTS 6
#define MAX_CLIENTS     ((int)MX_WAIT_MANY_MAX - SYSTEM_WAIT_SLOTS) // slot 0: shell
#define INITIAL_WINDOWS 32
#define MAX_WINDOWS     128     // bounded scene scratch space and resource policy
#define CLIENT_WINDOWS  16      // windows of one ordinary client
#define SHELL_WINDOWS   4       // places in the table only the shell gets
#define MAX_START       8
#define TITLE_H         24
#define BORDER          2
#define SHADOW_OFFSET   6
#define CLOSE_W         18      // a box on the right of the title (close, maximize, minimize)
#define GRIP            20      // the resize corner: this far along the frame...
#define GRIP_OUT        2       // ...and outside of it
#define FRAME_MS        16      // at most one composition in this time
#define HIDDEN_FRAME_MS 250     // GUI_FRAME pace of windows that are not shown

/* --- compositor.c ------------------------------------------------------- */

typedef struct {
    int optimized;              // 0: baseline, everything drawn each time
    int scene;                  // blit only the visible parts of the windows
} options_t;
extern options_t options;

/* --- client.c ----------------------------------------------------------- */

// One kind of what is dragged: a snapshot of the source's VMO
typedef struct {
    char name[GUI_TITLE_LEN];
    mx_handle_t vmo;
    uint32_t size;
} drag_kind_t;

typedef struct {
    drag_kind_t item[GUI_DRAG_KINDS];
    int count;
} drag_offer_t;

typedef struct {
    gui_msg_t m;
    mx_handle_t handle;         // goes with it, or MX_HANDLE_INVALID
} out_msg_t;

typedef struct client {
    int active;
    int dead;                   // to be dropped: gone, or it doesn't read its events
    int hello;                  // it said GUI_HELLO with our version
    int trusted;                // the shell's connection (-s): panels, the window list
    int watch;                  // GUI_WATCH: gets GUI_WINDOW / GUI_WINDOW_GONE
    mx_handle_t h;
    int windows;                // it has now
    int had_window;             // it has shown one already
    unsigned long connected;    // ticks()
    out_msg_t *out;             // events its channel had no room for
    uint32_t out_count, out_size;
    drag_offer_t offer;         // GUI_DRAG_DATA for its next GUI_DRAG_START
} client_t;
extern client_t clients[INITIAL_CLIENTS]; // stable first block, including shell
int client_capacity(void);
client_t *client_at(int index);
client_t *client_slot_acquire(int trusted);
void client_storage_close(void); // after dropping every connection

client_t *client_add(mx_handle_t channel, int trusted);     // NULL: no place
void client_drop(client_t *c);
void clients_drop_dead(void);
// Never waits and never loses a state: what the channel can't take is kept
void client_send(client_t *c, const gui_msg_t *m);
void client_send_handle(client_t *c, const gui_msg_t *m, mx_handle_t handle);   // takes the handle
void client_flush(client_t *c);
void client_forget_window(client_t *c, uint32_t id);        // its queued events
void client_send_error(client_t *c, uint32_t err, uint32_t request, uint32_t win, int slot);

/* --- buffer.c ----------------------------------------------------------- */

typedef struct {
    uint32_t *pixels;           // NULL: none
    int w, h;
    mx_handle_t vmo;           // retained import handle
    int has_vmo;
    uint64_t storage_id;
} buffer_t;

int buffer_map(mx_handle_t surface, int w, int h, int writable, buffer_t *out);     // 0 or an errno
void buffer_unmap(buffer_t *b);
/* Admission control for persistent mapped window buffers, in bytes. */
#define BUFFER_CLIENT_LIMIT (256ULL * 1024 * 1024)
#define BUFFER_GLOBAL_LIMIT (768ULL * 1024 * 1024)
#define BUFFER_SHELL_RESERVE (128ULL * 1024 * 1024)
uint64_t buffer_mapped_bytes(const client_t *client); // NULL: all clients
int buffer_budget_check(const client_t *client, const buffer_t *replaced, int w, int h);

/* --- window.c ----------------------------------------------------------- */

typedef struct {
    unsigned flags;
    int x0,y0,opacity0,x1,y1,opacity1;
    int duration,easing;
    unsigned long start;
    uint32_t cookie;
} surface_animation_t;

typedef struct {
    int used;
    uint32_t id;
    client_t *owner;
    int role;                   // GUI_ROLE_*
    int x, y;                   // top left of the contents on the screen
    int w, h;                   // of the contents: the front buffer's size
    int want_w, want_h;         // the size it was asked to have last
    buffer_t buf[GUI_BUFFERS];
    int front;                  // the one shown, -1: nothing committed yet
    uint32_t serial;            // of the last commit
    int release_events;         // explicitly negotiated per surface
    int frame_wanted;           // GUI_FRAME is due after the next composition
    unsigned long framed;       // when the last one was sent
    int flags;
    char title[GUI_TITLE_LEN];
    int urgent;                 // wanted the keyboard and didn't get it
    int fullscreen;             // GUI_FULLSCREEN: at 0,0, the size of the screen, no frame
    int saved_x, saved_y, saved_w, saved_h;     // the window before it
    int maximized;              // GUI_MAXIMIZE: the work area
    int tiled;                  // GUI_MANAGE_TILE_* or zero; shares max_* restore box
    uint32_t configure_serial, configure_acked, configure_applied;
    int placement_pending;      // requested geometry, waiting for matching client buffer
    int resize_edges, resize_anchor_x, resize_anchor_y;
    int max_x, max_y, max_w, max_h;             // the window before it
    int minimized;              // not shown, still in the window list
    int anchor, exclusive;      // panel: GUI_EDGE_*, pixels along its edge kept free
    int parent;                 // popup, dialog: index of the surface it belongs to (-1: gone)
    uint32_t ret_focus;         // popup: id of the window that had the keyboard before
    int dismissed;              // popup: GUI_POPUP_DONE sent, not shown any more
    int opacity_set, opacity, transform, dst_w, dst_h; // visual state; default opaque
    gui_rect_t viewport;       // zero extent: full source buffer
    int filter;
    int affine_set;
    gui_affine_t affine;
    surface_animation_t animation;
    int input_region_set, input_region_count, opaque_region_count;
    gui_rect_t input_regions[GUI_SURFACE_REGIONS_MAX];
    gui_rect_t opaque_regions[GUI_SURFACE_REGIONS_MAX];
    int no_pointer;             // GUI_POINTER: the pointer isn't drawn over its contents
} window_t;

typedef struct {
    window_t *win;             // grows only during creation, indices remain stable
    int capacity;
    int order[MAX_WINDOWS];     // stacking, bottom first (each role is a layer)
    int count;                  // of order
    int focus;                  // the window with the keyboard, -1: none
    gui_rect_t work;            // the screen minus the panels' zones
    uint32_t next_id;
} desk_t;
extern desk_t desk;

enum { LAYER_DESKTOP, LAYER_WINDOW, LAYER_PANEL, LAYER_POPUP, LAYER_COUNT };
enum { AT_NONE, AT_CONTENT, AT_TITLE, AT_CLOSE, AT_MAX, AT_MIN, AT_GRIP, AT_FRAME };
enum { RESIZE_LEFT=1, RESIZE_RIGHT=2, RESIZE_TOP=4, RESIZE_BOTTOM=8 };
int window_resize_edges(const window_t *w,int x,int y);
gui_rect_t resize_geometry(gui_rect_t start,int edges,int dx,int dy);
void window_request_resize(window_t *w,gui_rect_t box,int edges);
void window_resize_commit(window_t *w,int width,int height);
void window_resize_cancel_anchor(window_t *w);

void window_storage_close(void);                    // after all windows are removed
uint32_t window_next_id(void);                      // nonzero, not currently in use
int window_alloc(void);                             // a free place, -1: none
int window_find(uint32_t id);                       // index, -1: none
int window_find_of(const client_t *c, uint32_t id);
void window_send(const window_t *w, gui_msg_t *m);  // to its client, m->win filled in
void window_send_simple(const window_t *w, uint32_t type, int x, int y, uint32_t code, int value);
void window_send_resize(window_t *w, int width, int height);

int window_layer(int role);
int window_framed(const window_t *w);               // a window or a dialog
int window_decorated(const window_t *w);
int window_resizable(const window_t *w);
gui_rect_t window_frame(const window_t *w);         // contents + frame
int window_box_x(const window_t *w, int n);         // title box n (0: close)
int window_boxes(const window_t *w);

int window_top(void);                               // topmost ordinary window
int window_fullscreen_on_top(void);
int window_shown(const window_t *w);                // gets input, unless it has no contents yet
int window_drawn(const window_t *w);                // shown and has contents
int window_at(int x, int y, int *part);             // the topmost one there, part = AT_*

int window_popup_root(int i);       // what a popup belongs to in the end (window or panel)
int window_dialog_root(int i);      // the window a dialog belongs to in the end
int window_owner_of(int i);         // the same through popups and dialogs
int window_modal(int i);            // the dialog that holds window i, -1: none
int window_popup_of(int surface, int popup);    // popup is surface or opened from it

void window_order_append(int i);
void window_order_remove(int i);
void window_order_place(int i, int pos);            // pos: in the order without i
int window_order_pos(int i);

int clamp_int(int64_t value, int low, int high);

/* --- policy.c ----------------------------------------------------------- */

int policy_may_focus(const client_t *c);    // may its window come to the front by itself?
void policy_focus(int i);                   // -1: no window
void policy_activate(int i);                // shown, on top, with the keyboard
void policy_attention(int i);               // instead of that: marked in the window list
void policy_raise(int i);                   // with its dialogs
void policy_place_behind(int i);            // a new window that doesn't get the keyboard
void policy_dismiss(int i);                 // a popup and those opened from it
void policy_dismiss_children(int i);
void policy_dismiss_unrelated(int i);       // popups that don't belong to surface i's window
void policy_fullscreen(int i, int on);
void policy_maximize(int i, int on);
int policy_tile(int i, int action);         // 0 or errno, preserves normal geometry
void policy_restore(int i);                 // leave maximize or tile, not fullscreen
/* Pure geometry helpers: box includes decorations for preview, contents for resize. */
gui_rect_t snap_frame(gui_rect_t work, int action);
gui_rect_t snap_contents(gui_rect_t work, int action, int decorated);
int snap_target(gui_rect_t work, int x, int y);
void policy_minimize(int i, int on);
void policy_remove(int i);                  // the window is destroyed
void policy_workarea(void);                 // after a panel came, went or changed
void policy_panel_size(int anchor, int *w, int *h);
void policy_panel_place(window_t *p, int w, int h);
int policy_panel_edge(int anchor);
void policy_keep_reachable(window_t *w);    // its title stays in the work area
void policy_keep_inside(window_t *w);       // all of it, as far as there is room
void policy_clamp_popup(window_t *w);
void policy_announce(int i);                // to the watchers (GUI_WINDOW)
void policy_announce_all(client_t *c);

/* --- request.c ---------------------------------------------------------- */

// Reads and carries out waiting requests; the client may be marked dead
void client_requests(client_t *c);
int request_scene_apply(client_t *c, const gui_msg_t *m);
int request_surface_region(client_t *c, const gui_msg_t *m);
int request_buffer_release(client_t *c, const gui_msg_t *m);
int request_ack_configure(client_t *c, const gui_msg_t *m);
int window_accepts_pointer(const window_t *w, int x, int y);

/* --- input.c ------------------------------------------------------------ */

typedef struct {
    keymap_t keymap;
    uint32_t mods;
    int x, y;                   // the pointer
    int buttons;                // held: bit 0 left, 1 right, 2 middle
    int drag, drag_dx, drag_dy; // the window being moved, -1
    int snap;                   // pending GUI_MANAGE_TILE_* / MAXIMIZE or zero
    gui_rect_t snap_preview;    // outer frame of the pending placement
    int drag_start_x, drag_start_y;
    int sizing;                // the one being resized, -1
    int size_edges,size_start_x,size_start_y;
    gui_rect_t size_start,size_preview;
    unsigned long size_sent;
    int grab;                   // a button was pressed in this window, -1
    int hover;                  // the pointer is over its contents, -1
    unsigned long pressed;      // ticks() of the last key or button press
    int quit;                   // Ctrl+Alt+Backspace, GUI_QUIT
} input_state_t;
extern input_state_t input;

struct seat;
void input_init(void);
void input_read_seat(struct seat *seat, int keyboard);
void input_release_all(void);           // the devices went to another session
void input_forget_window(int i);        // no pointer state for it any more
void input_damage_outline(void);        // of the window being resized
void input_announce_layout(client_t *c);    // GUI_LAYOUT; NULL: to all watchers

void input_release_pointer(void);       // a drag has it now: no window
void input_refresh(void);               // as if the pointer had just come where it is

/* --- drag.c ------------------------------------------------------------- */

void drag_offer_clear(drag_offer_t *o);
// Requests: 0 or an errno
int drag_add_data(client_t *c, const gui_msg_t *m, mx_handle_t vmo);
int drag_start(client_t *c, int i, const gui_msg_t *m, mx_handle_t surface);
int drag_answer(int i, const gui_msg_t *m);
int drag_finish(int i, const gui_msg_t *m);
// While something is dragged the pointer belongs to it
int drag_active(void);
void drag_motion(void);
void drag_mods(void);                       // Ctrl or Shift may have changed
void drag_release(void);
void drag_cancel(void);
void drag_forget_window(uint32_t id);       // it is about to go
int drag_poll(unsigned long now);           // ms until it wants to be called, -1
const buffer_t *drag_picture(int *x, int *y);   // on the screen; NULL: none
int drag_badge(gui_rect_t *place, uint32_t *color, const uint16_t **rows);     // 0: none

/* --- launch.c ----------------------------------------------------------- */

void launch_shell(const char *command);
void launch_program(const char *command);
mx_handle_t launch_shell_process(void);     // to wait on for its end, or MX_HANDLE_INVALID
int launch_poll(unsigned long now);         // restarts the shell; ms until it wants to be called, -1
int launch_programs_ended(void);
void launch_wait_programs(int ms);          // when the compositor ends

/* --- title.c ------------------------------------------------------------ */

void title_load(void);                      // starts loading the font
mx_handle_t title_event(void);              // signaled when it is there, or MX_HANDLE_INVALID
void title_loaded(void);                    // after the event
int title_draw(gui_canvas_t *canvas, int x, int baseline, const char *s, uint32_t rgb);

/* --- damage.c ----------------------------------------------------------- */

void damage_all(void);
void damage_rect(int x, int y, int w, int h);
void damage_window(const window_t *w);              // with its frame and shadow
void damage_frame_of(int x, int y, int w, int h);   // a decorated window of that contents box
void damage_contents(int i, gui_rect_t r);          // part of window i, where it can be seen
void damage_pointer(int x, int y);
int damage_is_full(void);
int damage_pending(void);
int damage_regions(const gui_rect_t **out);
void damage_done(void);

/* --- scene.c ------------------------------------------------------------ */

// Follows the windows; the nodes come in painting order. -1: out of memory
int scene_update(const scene_node_t **nodes);
int scene_collect(scene_node_t nodes[MAX_SCENE_NODES]);
int scene_image(const scene_node_t *node,render_image_t *out); // painting order even without culling
int scene_has_children(void);
/* Desktop adapter: structural changes only. Geometry/buffers are still
 * supplied by the surface adapter during projection. */
void scene_window_attach(int index);
void scene_window_detach(int index);
void scene_window_destroy(int index);
void scene_graph_reset(void);
/* Internal render-only overlay primitives, independent of client windows. */
sg_id scene_solid_create(gui_rect_t r,uint32_t rgb);
int scene_solid_update(sg_id id,gui_rect_t r,uint32_t rgb);
int scene_solid_destroy(sg_id id);
int scene_map_rect(const scene_node_t *n, gui_rect_t r, span_t *out);
gui_rect_t scene_source(const window_t *w);
void scene_sample_nearest(const scene_node_t *n, int x, int y, int *sx, int *sy);
int request_viewport(client_t *c, const gui_msg_t *m);
int request_surface_filter(client_t *c, const gui_msg_t *m);
int request_surface_affine(client_t *c, const gui_msg_t *m);
int request_surface_animation(client_t *c, const gui_msg_t *m);
void animation_cancel(window_t *w);
void animation_tick(unsigned long now, unsigned long interval);
int animation_timeout(unsigned long now, int limit);
int affine_bounds(const gui_affine_t *m, int dw, int dh, span_t *out);
int affine_inverse(const scene_node_t *n, int x, int y, int64_t *u, int64_t *v);
uint32_t scene_sample_affine(const scene_node_t *n,const uint32_t *pixels,int64_t u,int64_t v);
uint32_t scene_sample_linear(const scene_node_t *n,const uint32_t *pixels,int x,int y);
int window_opaque(const window_t *w);
const span_t *scene_spans(const scene_node_t *node);
const span_t *scene_span_storage(void);

/* --- render.c ----------------------------------------------------------- */


int render_select(const render_device_t *backend); // before init only
int render_init(int fd);        // 0, or -1 (said why)
void render_title_canvas(uint32_t *pixels);
void render_close(void);
int render_compose(void);       // completes frame, 0 or negative errno
// That part of the screen, w x h pixels, as it would be drawn now, without the pointer
int render_capture(gui_rect_t r, uint32_t *pixels); // 0 or negative errno

#endif
