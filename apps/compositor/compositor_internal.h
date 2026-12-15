#ifndef COMPOSITOR_INTERNAL_H
#define COMPOSITOR_INTERNAL_H

#include <stdint.h>
#include <handle.h>
#include <libsys.h>
#include <gui.h>

#define MAX_CLIENTS 16
#define MAX_WINDOWS 32
#define MAX_START   8
#define TITLE_H     24
#define BORDER      2
#define CLOSE_W     18
#define GRIP        14
#define DOUBLE_MS   400

typedef struct {
    int active;                 // 0: free, 1: channel client
    mx_handle_t h;              // client channel
    int trusted;                // the shell's connection (-s): panels, the window list
    int watch;                  // GUI_WATCH: gets GUI_WINDOW / GUI_WINDOW_GONE
    int window_count;           // surfaces currently owned by this client
} client_t;

typedef struct {
    int used;
    uint32_t id;
    client_t *owner;            // owning GUI client; valid while this window exists
    int role;                   // GUI_ROLE_*
    int x, y;                   // top left of the contents on the screen
    int w, h;                   // the buffer
    uint32_t *buf;
    int kernel_window;          // H_TYPE_WINDOW handle; compositor owns its lifetime
    int flags;
    char title[GUI_TITLE_LEN];
    int frame_wanted;           // damage came: send GUI_FRAME after the next frame
    int fullscreen;             // GUI_FULLSCREEN: at 0,0, the size of the screen, no frame
    int saved_x, saved_y, saved_w, saved_h;     // the window before it
    int maximized;              // GUI_MAXIMIZE: the work area
    int max_x, max_y, max_w, max_h;             // the window before it
    int minimized;              // not shown, still in the window list
    int anchor, exclusive;      // panel: GUI_EDGE_*, pixels along its edge kept free
    int parent;                 // popup: index of the surface it belongs to (-1: gone)
    uint32_t ret_focus;         // popup: id of the window that had the keyboard before
    int dismissed;              // popup: GUI_POPUP_DONE sent, not shown any more
    /* Per-window composition and surface-blit telemetry. */
    uint64_t profile_frames, profile_render_ns, profile_render_min_ns, profile_render_max_ns;
    uint64_t profile_surface_ns, profile_surface_min_ns, profile_surface_max_ns;
    uint64_t profile_surface_pixels, profile_blit_calls, profile_slow_frames;
} window_t;

int compositor_window_decorated(const window_t *w);
int compositor_window_resizable(const window_t *w);
void compositor_window_frame_box(const window_t *w, int *x, int *y, int *fw, int *fh);
int compositor_window_box_x(const window_t *w, int n);
int compositor_window_boxes(const window_t *w);

int compositor_client_send(window_t *w, gui_msg_t *m);
int compositor_client_send_simple(window_t *w, uint32_t type, int x, int y, uint32_t code, int value);
int compositor_client_find_window(const window_t *windows, const client_t *client, uint32_t id);
int compositor_client_find_id(const window_t *windows, uint32_t id);
void compositor_client_send_error(client_t *client, uint32_t err, uint32_t request);

#define PROFILE_WINDOW 256

/* Shared internal helpers between compositor translation units. */
uint64_t profile_now_ns(void);
uint64_t timing_percentile(const uint64_t *samples, uint32_t count, uint32_t percentile);

#define COMPOSITOR_SCENE_MAX_NODES 32
#define COMPOSITOR_SCENE_MAX_SPANS (2 * COMPOSITOR_SCENE_MAX_NODES + 2) * (COMPOSITOR_SCENE_MAX_NODES + 1)
typedef struct {
    int x0, y0, x1, y1;
} compositor_composition_span_t;
typedef struct {
    int index, layer, order_pos;
    int decorated, resizable;
    int x, y, w, h;
    int x0, y0, x1, y1;
    uint32_t span_count;
    compositor_composition_span_t spans[COMPOSITOR_SCENE_MAX_SPANS];
} compositor_scene_node_t;

void compositor_scene_build_node(compositor_scene_node_t *node,
                                  const compositor_scene_node_t *nodes,
                                  int node_count, int screen_width, int screen_height);


typedef struct {
    int node_count;
    int node_peak;
    uint64_t scene_rebuilds;
    uint64_t scene_hits;
    uint64_t composition_rebuilds;
    uint64_t composition_hits;
} compositor_scene_cache_stats_t;

int compositor_scene_cache_begin(uint64_t signature);
void compositor_scene_cache_add_node(const compositor_scene_node_t *node);
void compositor_scene_cache_finish(int screen_width, int screen_height);
void compositor_scene_cache_invalidate(int clear_nodes);
const compositor_scene_node_t *compositor_scene_cache_nodes(int *node_count);
void compositor_scene_cache_get_stats(compositor_scene_cache_stats_t *stats);

void compositor_damage_mark_full(void);
int compositor_damage_requires_full(void);
void compositor_damage_add_window(int x, int y, int width, int height,
                                   int decorated, int screen_width, int screen_height,
                                   int border, int title_height);
int compositor_damage_get_region(int screen_width, int screen_height,
                                 int *x0, int *y0, int *x1, int *y1);
void compositor_damage_complete(void);

#endif
