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

typedef struct {
    uint64_t frames, render_ms, frame_interval_ms;
    uint64_t pixels_composed, bytes_written, fullscreen_frames;
    uint64_t render_min_ms, render_max_ms, frame_min_ms, frame_max_ms;
    uint64_t background_ms, surfaces_ms, overlays_ms, present_ms;
    uint64_t surface_blits, decorated_windows, shown_windows_total;
    uint64_t panels_total, popups_total, surface_pixels_total, surface_pixels_clipped;
    uint64_t rect_calls, rect_pixels, blit_pixels, blit_bytes, blit_converted_pixels;
    uint64_t rect_attempts, rect_profile_samples, rect_draw_samples, rect_clip_ns, rect_draw_ns;
    uint64_t blit_attempts, blit_profile_samples, blit_draw_samples, blit_clip_ns, blit_draw_ns;
    uint64_t color_pack_calls;
    uint64_t full_redraw_frames, partial_redraw_frames;
    uint64_t full_redraw_pixels, partial_redraw_pixels, partial_saved_pixels;
    uint64_t full_redraw_ns, partial_redraw_ns;
    uint64_t frame_le_1ms, frame_le_4ms, frame_le_8ms, frame_le_16ms, frame_le_33ms, frame_gt_33ms;
    uint64_t started_ms, last_frame_ms, last_report_ms;
    uint64_t render_ns_total, render_ns_min, render_ns_max;
    uint64_t interval_ns_total, interval_ns_min, interval_ns_max;
    uint64_t background_ns, surfaces_ns, overlays_ns, present_ns;
    uint64_t max_compose_pixels;
    uint64_t occlusion_pixels_saved, occlusion_spans, occlusion_surfaces;
    uint64_t background_samples, surfaces_samples, overlays_samples, present_samples;
    uint64_t text_attempts, text_samples, text_ns, text_system_ns, text_fallback_ns, text_chars;
    uint64_t wait_ns_total, wait_ns_max, wait_samples;
    uint64_t wait_frame_ns_total, wait_frame_ns_max, wait_frame_samples;
    uint64_t wait_idle_ns_total, wait_idle_ns_max, wait_idle_samples;
    uint64_t wait_frame_timeout_ns_total, wait_frame_overshoot_ns_total, wait_frame_overshoot_max;
    uint64_t wait_ready_wakes, wait_timeout_wakes;
    uint64_t precompose_ns_total, precompose_ns_max, precompose_samples;
} compositor_stats_t;

#define PROFILE_WINDOW 256

extern compositor_stats_t stats;
extern uint32_t compositor_profile_sample_rate_value;
void compositor_profile_set_sample_rate(uint32_t rate);
void compositor_profile_record_frame(uint64_t rendered_ns, uint64_t render_elapsed_ns);
void compositor_profile_scene(const window_t *windows, const int *order, int nwin,
                              int screen_width, int screen_height, int fullscreen_on_top);
void compositor_profile_report(const char *tag, uint64_t now, int screen_width, int screen_height,
                               int renderer_optimized, int scenegraph_enabled);
void compositor_profile_report_window(const window_t *window);
void compositor_profile_report_windows(const window_t *windows, int count);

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


#include <fb.h>
#include <gui_draw.h>
/* Shared compositor state consumed by the renderer module. */
extern fb_info_t fb;
extern uint8_t *screen, *back, *wallpaper;
extern int fast32;
extern client_t clients[MAX_CLIENTS];
extern window_t wins[MAX_WINDOWS];
extern int order[MAX_WINDOWS], nwin, focus, cx, cy;
extern int renderer_optimized, scenegraph_enabled;
extern int raster_clip_enabled, raster_clip_x0, raster_clip_y0, raster_clip_x1, raster_clip_y1;
extern uint64_t last_compose_pixels, last_compose_bytes;
extern int last_compose_partial;
extern int sizing, size_w, size_h;
extern uint32_t *title_pixels;
extern gui_canvas_t title_canvas;
extern uint64_t last_compose_slowest_ns, last_compose_slowest_surface_ns;
extern uint64_t last_compose_background_ns, last_compose_surfaces_ns;
extern uint64_t last_compose_overlays_ns, last_compose_present_ns, last_wait_ns;
extern uint32_t last_compose_slowest_id;
extern int last_compose_slowest_role;
extern char last_compose_slowest_title[GUI_TITLE_LEN];

uint32_t pack(uint32_t rgb);
void put(uint8_t *p, uint32_t value);
void rect(int x, int y, int w, int h, uint32_t rgb);
void compositor_render_compose(void);
int root_of(int i);
int shown(const window_t *w);
int fullscreen_on_top(void);
int top_window(void);
void scene_update(void);

#endif
