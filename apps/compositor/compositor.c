/*
 * compositor: the window server (protocol: include/lib/gui.h)
 *
 *   compositor [-r baseline|optimized] [-g on|off] [-P sample-rate] [-t <sec>] [-w <file.png>|none] [-s <shell>|none] [program ...]
 *
 * The wallpaper: -w file, else /assets/wallpaper.png (the assets/ folder of the
 * repository, copied to every disk), else the same file on the disk the
 * compositor was started from; scaled to cover the screen (lib/png.c), the
 * gradient if there is none.
 * Gets /dev/fb and the input devices from seatd as VT 7 (include/lib/seat.h:
 * the service "seat" of init's registry, reached with the registry channel
 * the compositor was started with, e.g. from a console's shell; without one
 * it opens the devices itself) and starts the programs
 * given. Each client receives a private kernel channel and shared Surface;
 * the compositor maps the VMO-backed pages and composes the windows.
 * together on the screen with a title bar, a frame and a mouse pointer.
 * Everything is waited for in one libsys wait set: the seat and client channels.
 *
 *  - left click: raises a window and gives it the keyboard; the title bar
 *    moves it (two clicks: maximize / restore), the bottom right corner
 *    resizes it (the client gets GUI_RESIZE and answers with a new buffer),
 *    the boxes on the right of the title minimize, maximize (the work area:
 *    the screen minus the panels' zones) and ask the client to close (GUI_CLOSE)
 *  - the desktop shell: -s <program> (default "shell", "none": no shell) is
 *    started with a privileged channel: it may make panels
 *    (anchored to screen edges, no frame, above the windows, an exclusive
 *    zone), watch the window list and activate / minimize / close any window.
 *    Popups (menus) of any client sit above everything, have the keyboard
 *    while open and go away on a press elsewhere (GUI_POPUP_DONE)
 *  - keys go to the focused window, mouse events to the window under the
 *    pointer (or the one a button was pressed in, until it is released)
 *  - full screen (GUI_FULLSCREEN, F11 in the programs that offer it): the
 *    window goes to 0,0 without a frame and gets the size of the screen; while
 *    it is the top window only its buffer is copied to the screen (and the
 *    pointer), nothing else is composed
 *  - Alt+Tab: next window (minimized ones too), Alt+F4: close the focused one,
 *    Ctrl+Alt+F1..F12: another VT (the consoles: F1..F6; the compositor stops
 *    drawing until it is shown again), Ctrl+Alt+Backspace: quit (also after
 *    -t seconds)
 *  - the characters of the keys (gui_event_t.ch) come from lib/keymap.c
 *
 * The clients see their channel close when the compositor ends; the consoles
 * come back.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <fb.h>
#include <input.h>
#include <gui.h>
#include <handle.h>
#include <font8x8.h>
#include <gui_draw.h>
#include <gui_text.h>
#include <keymap.h>
#include <seat.h>
#include <libsys.h>
#include <lib/time.h>
#include <png.h>

#define MAX_CLIENTS 16
#define MAX_WINDOWS 32
#define MAX_START   8
#define TITLE_H     24
#define BORDER      2
#define CLOSE_W     18          // a box on the right of the title (close, maximize, minimize)
#define GRIP        14          // the resize corner
#define DOUBLE_MS   400         // two clicks on a title this close: maximize / restore

typedef struct {
    int active;                 // 0: free, 1: channel client
    mx_handle_t h;              // client channel
    int trusted;                // the shell's connection (-s): panels, the window list
    int watch;                  // GUI_WATCH: gets GUI_WINDOW / GUI_WINDOW_GONE
} client_t;

typedef struct {
    int used;
    uint32_t id;
    int client;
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

static fb_info_t fb;
static uint8_t *screen, *back, *wallpaper;
static int fast32;
static client_t clients[MAX_CLIENTS];
static window_t wins[MAX_WINDOWS];
static int order[MAX_WINDOWS], nwin = 0;   // stacking, bottom first (each role is a layer)
static int focus = -1;                      // window index with the keyboard
static uint32_t next_id = 1;
static int cx, cy;                          // the pointer
static int dirty = 1;
static int renderer_optimized = 1; /* 0: full-redraw baseline, 1: partial redraw */
static int scenegraph_enabled = 1; /* independent A/B switch for SceneGraph/composition cache */
static int full_redraw_required = 1, partial_damage_valid;
static int damage_x0, damage_y0, damage_x1, damage_y1;
static int raster_clip_enabled, raster_clip_x0, raster_clip_y0, raster_clip_x1, raster_clip_y1;
static uint64_t last_compose_pixels, last_compose_bytes;
static int last_compose_partial;
static int drag = -1, drag_dx, drag_dy;     // moving a window
static int sizing = -1, size_w, size_h;     // resizing: the new size so far
static int grab = -1;                       // a button was pressed in this window
static int hover = -1;
static int wa_x, wa_y, wa_w, wa_h;          // work area: the screen minus the panels' zones
static seat_t seat;
static mx_handle_t gui_service = MX_HANDLE_INVALID;
static int enabled = 0;                     // we have the screen (seatd)
static uint32_t *title_pixels;
static gui_canvas_t title_canvas;

/* Cumulative renderer telemetry. ticks() is expressed in milliseconds. */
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
static compositor_stats_t stats;
#define PROFILE_WINDOW 256
static uint64_t render_ns_samples[PROFILE_WINDOW], interval_ns_samples[PROFILE_WINDOW];
static uint32_t timing_sample_count, timing_sample_next;
static uint32_t interval_sample_count, interval_sample_next;
static uint32_t profile_sample_rate = 64;
static uint64_t last_frame_ns;
static void report_window_profile(window_t *w);
/* Most expensive visible surface in the most recent composition. */
static uint32_t last_compose_slowest_id;
static int last_compose_slowest_role;
static char last_compose_slowest_title[GUI_TITLE_LEN];
static uint64_t last_compose_slowest_ns, last_compose_slowest_surface_ns;
static uint64_t last_compose_background_ns, last_compose_surfaces_ns;
static uint64_t last_compose_overlays_ns, last_compose_present_ns, last_wait_ns;

static void mark_full_dirty(void) {
    dirty = 1;
    full_redraw_required = 1;
    partial_damage_valid = 0;
}

static void mark_damage_rect(const window_t *w) {
    int x0 = w->x, y0 = w->y;
    int x1 = w->x + w->w, y1 = w->y + w->h;
    if(w->role == GUI_ROLE_WINDOW && !(w->flags & GUI_FLAG_NODECOR) && !w->fullscreen) {
        x0 -= BORDER;
        y0 -= TITLE_H + BORDER;
        x1 += BORDER;
        y1 += BORDER;
    }
    if(x0 < 0) x0 = 0;
    if(y0 < 0) y0 = 0;
    if(x1 > (int)fb.width) x1 = (int)fb.width;
    if(y1 > (int)fb.height) y1 = (int)fb.height;
    if(x0 >= x1 || y0 >= y1)
        return;
    if(!partial_damage_valid) {
        damage_x0 = x0;
        damage_y0 = y0;
        damage_x1 = x1;
        damage_y1 = y1;
        partial_damage_valid = 1;
    } else {
        if(x0 < damage_x0) damage_x0 = x0;
        if(y0 < damage_y0) damage_y0 = y0;
        if(x1 > damage_x1) damage_x1 = x1;
        if(y1 > damage_y1) damage_y1 = y1;
    }
    dirty=1;
}

/* Sample raster calls at a configurable interval; frame/stage timing is always exact. */
static uint64_t profile_now_ns(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC_RAW, &ts) < 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint64_t timing_percentile(const uint64_t *samples, uint32_t count, uint32_t percentile) {
    uint64_t sorted[PROFILE_WINDOW];
    if(!count) return 0;
    if(count > PROFILE_WINDOW) count = PROFILE_WINDOW;
    for(uint32_t i = 0; i < count; i++) sorted[i] = samples[i];
    for(uint32_t i = 1; i < count; i++) {
        uint64_t value = sorted[i];
        uint32_t j = i;
        while(j && sorted[j - 1] > value) {
            sorted[j] = sorted[j - 1];
            j--;
        }
        sorted[j] = value;
    }
    uint32_t rank = (count * percentile + 99) / 100;
    if(!rank) rank = 1;
    if(rank > count) rank = count;
    return sorted[rank - 1];
}

static int scene_node_count;
static uint64_t scene_cache_rebuilds, scene_cache_hits;
static uint64_t composition_cache_rebuilds, composition_cache_hits;
static int scene_node_peak;

static void stats_report(const char *tag, uint64_t now) {
    uint64_t elapsed = stats.started_ms && now >= stats.started_ms ? now - stats.started_ms : 0;
    uint64_t fps_x100 = elapsed ? stats.frames * 100000ULL / elapsed : 0;
    uint64_t full_frame_pixels = (uint64_t)fb.width * fb.height;
    uint64_t coverage_x100 = stats.frames && full_frame_pixels ?
        stats.pixels_composed * 10000ULL / (stats.frames * full_frame_pixels) : 0;
    uint64_t render_p50 = timing_percentile(render_ns_samples, timing_sample_count, 50);
    uint64_t render_p95 = timing_percentile(render_ns_samples, timing_sample_count, 95);
    uint64_t render_p99 = timing_percentile(render_ns_samples, timing_sample_count, 99);
    uint64_t interval_p50 = timing_percentile(interval_ns_samples, interval_sample_count, 50);
    uint64_t interval_p95 = timing_percentile(interval_ns_samples, interval_sample_count, 95);
    uint64_t interval_p99 = timing_percentile(interval_ns_samples, interval_sample_count, 99);
    printf("compositor: stats %s renderer=%s frames=%llu runtime_ms=%llu fps=%llu.%02llu "
           "render_ms_avg=%llu render_ms_min=%llu render_ms_max=%llu "
           "frame_ms_avg=%llu frame_ms_min=%llu frame_ms_max=%llu "
           "pixels=%llu bytes=%llu fullscreen_frames=%llu "
           "windows_avg=%llu panels_avg=%llu popups_avg=%llu "
           "surface_blits=%llu decorated=%llu surface_pixels=%llu surface_clipped=%llu "
           "stage_bg_ms=%llu stage_surfaces_ms=%llu stage_overlay_ms=%llu stage_present_ms=%llu "
           "rect_calls=%llu rect_pixels=%llu blit_pixels=%llu blit_bytes=%llu blit_converted_pixels=%llu "
           "color_pack_calls=%llu blit_MBps_x100=%llu "
           "full_redraw_frames=%llu partial_redraw_frames=%llu "
           "full_redraw_pixels=%llu partial_redraw_pixels=%llu partial_saved_pixels=%llu "
           "full_redraw_ns_avg=%llu partial_redraw_ns_avg=%llu "
           "rect_samples=%llu rect_clip_ns_avg=%llu rect_draw_samples=%llu rect_draw_ns_avg=%llu "
           "blit_samples=%llu blit_clip_ns_avg=%llu blit_draw_samples=%llu blit_draw_ns_avg=%llu "
           "frame_hist_le_1ms=%llu le_4ms=%llu le_8ms=%llu le_16ms=%llu le_33ms=%llu gt_33ms=%llu\n",
           tag, renderer_optimized ? "optimized" : "baseline",
           (unsigned long long)stats.frames, (unsigned long long)elapsed,
           (unsigned long long)(fps_x100 / 100), (unsigned long long)(fps_x100 % 100),
           (unsigned long long)(stats.frames ? stats.render_ms / stats.frames : 0),
           (unsigned long long)stats.render_min_ms, (unsigned long long)stats.render_max_ms,
           (unsigned long long)(stats.frames > 1 ? stats.frame_interval_ms / (stats.frames - 1) : 0),
           (unsigned long long)stats.frame_min_ms, (unsigned long long)stats.frame_max_ms,
           (unsigned long long)stats.pixels_composed, (unsigned long long)stats.bytes_written,
           (unsigned long long)stats.fullscreen_frames,
           (unsigned long long)(stats.frames ? stats.shown_windows_total / stats.frames : 0),
           (unsigned long long)(stats.frames ? stats.panels_total / stats.frames : 0),
           (unsigned long long)(stats.frames ? stats.popups_total / stats.frames : 0),
           (unsigned long long)stats.surface_blits, (unsigned long long)stats.decorated_windows,
           (unsigned long long)stats.surface_pixels_total, (unsigned long long)stats.surface_pixels_clipped,
           (unsigned long long)stats.background_ms, (unsigned long long)stats.surfaces_ms,
           (unsigned long long)stats.overlays_ms, (unsigned long long)stats.present_ms,
           (unsigned long long)stats.rect_calls, (unsigned long long)stats.rect_pixels,
           (unsigned long long)stats.blit_pixels, (unsigned long long)stats.blit_bytes,
           (unsigned long long)stats.blit_converted_pixels, (unsigned long long)stats.color_pack_calls,
           (unsigned long long)(stats.render_ms ? stats.blit_bytes * 100ULL / (stats.render_ms * 1048576ULL) : 0),
           (unsigned long long)stats.full_redraw_frames,
           (unsigned long long)stats.partial_redraw_frames,
           (unsigned long long)stats.full_redraw_pixels,
           (unsigned long long)stats.partial_redraw_pixels,
           (unsigned long long)stats.partial_saved_pixels,
           (unsigned long long)(stats.full_redraw_frames ? stats.full_redraw_ns / stats.full_redraw_frames : 0),
           (unsigned long long)(stats.partial_redraw_frames ? stats.partial_redraw_ns / stats.partial_redraw_frames : 0),
           (unsigned long long)stats.rect_profile_samples,
           (unsigned long long)(stats.rect_profile_samples ? stats.rect_clip_ns / stats.rect_profile_samples : 0),
           (unsigned long long)stats.rect_draw_samples,
           (unsigned long long)(stats.rect_draw_samples ? stats.rect_draw_ns / stats.rect_draw_samples : 0),
           (unsigned long long)stats.blit_profile_samples,
           (unsigned long long)(stats.blit_profile_samples ? stats.blit_clip_ns / stats.blit_profile_samples : 0),
           (unsigned long long)stats.blit_draw_samples,
           (unsigned long long)(stats.blit_draw_samples ? stats.blit_draw_ns / stats.blit_draw_samples : 0),
           (unsigned long long)stats.frame_le_1ms, (unsigned long long)stats.frame_le_4ms,
           (unsigned long long)stats.frame_le_8ms, (unsigned long long)stats.frame_le_16ms,
           (unsigned long long)stats.frame_le_33ms, (unsigned long long)stats.frame_gt_33ms);
    printf("compositor: profile timing render_ns_avg=%llu render_ns_min=%llu render_ns_max=%llu "
           "render_ns_p50=%llu render_ns_p95=%llu render_ns_p99=%llu "
           "interval_ns_avg=%llu interval_ns_min=%llu interval_ns_max=%llu "
           "interval_ns_p50=%llu interval_ns_p95=%llu interval_ns_p99=%llu samples=%llu\n",
           (unsigned long long)(stats.frames ? stats.render_ns_total / stats.frames : 0),
           (unsigned long long)stats.render_ns_min, (unsigned long long)stats.render_ns_max,
           (unsigned long long)render_p50, (unsigned long long)render_p95, (unsigned long long)render_p99,
           (unsigned long long)(stats.frames > 1 ? stats.interval_ns_total / (stats.frames - 1) : 0),
           (unsigned long long)stats.interval_ns_min, (unsigned long long)stats.interval_ns_max,
           (unsigned long long)interval_p50, (unsigned long long)interval_p95, (unsigned long long)interval_p99,
           (unsigned long long)timing_sample_count);
    printf("compositor: profile work sample_rate=%llu coverage_pct_x100=%llu damage_region_max=%llu "
           "stage_bg_ns_avg=%llu stage_surfaces_ns_avg=%llu stage_overlay_ns_avg=%llu stage_present_ns_avg=%llu\n",
           (unsigned long long)profile_sample_rate, (unsigned long long)coverage_x100,
           (unsigned long long)stats.max_compose_pixels,
           (unsigned long long)(stats.background_samples ? stats.background_ns / stats.background_samples : 0),
           (unsigned long long)(stats.surfaces_samples ? stats.surfaces_ns / stats.surfaces_samples : 0),
           (unsigned long long)(stats.overlays_samples ? stats.overlays_ns / stats.overlays_samples : 0),
           (unsigned long long)(stats.present_samples ? stats.present_ns / stats.present_samples : 0));
    printf("compositor: profile detail text_samples=%llu text_ns_avg=%llu text_system_ns_avg=%llu text_fallback_ns_avg=%llu text_chars=%llu wait_ns_avg=%llu wait_ns_max=%llu wait_samples=%llu\n",
           (unsigned long long)stats.text_samples,
           (unsigned long long)(stats.text_samples ? stats.text_ns / stats.text_samples : 0),
           (unsigned long long)(stats.text_samples ? stats.text_system_ns / stats.text_samples : 0),
           (unsigned long long)(stats.text_samples ? stats.text_fallback_ns / stats.text_samples : 0),
           (unsigned long long)stats.text_chars,
           (unsigned long long)(stats.wait_samples ? stats.wait_ns_total / stats.wait_samples : 0),
           (unsigned long long)stats.wait_ns_max,
           (unsigned long long)stats.wait_samples);
    printf("compositor: profile scheduler frame_wait_ns_avg=%llu frame_wait_ns_max=%llu frame_wait_samples=%llu idle_wait_ns_avg=%llu idle_wait_ns_max=%llu idle_wait_samples=%llu requested_frame_wait_ns_avg=%llu frame_wait_overshoot_ns_avg=%llu frame_wait_overshoot_ns_max=%llu ready_wakes=%llu timeout_wakes=%llu precompose_ns_avg=%llu precompose_ns_max=%llu precompose_samples=%llu\n",
           (unsigned long long)(stats.wait_frame_samples ? stats.wait_frame_ns_total / stats.wait_frame_samples : 0),
           (unsigned long long)stats.wait_frame_ns_max,
           (unsigned long long)stats.wait_frame_samples,
           (unsigned long long)(stats.wait_idle_samples ? stats.wait_idle_ns_total / stats.wait_idle_samples : 0),
           (unsigned long long)stats.wait_idle_ns_max,
           (unsigned long long)stats.wait_idle_samples,
           (unsigned long long)(stats.wait_frame_samples ? stats.wait_frame_timeout_ns_total / stats.wait_frame_samples : 0),
           (unsigned long long)(stats.wait_frame_samples ? stats.wait_frame_overshoot_ns_total / stats.wait_frame_samples : 0),
           (unsigned long long)stats.wait_frame_overshoot_max,
           (unsigned long long)stats.wait_ready_wakes,
           (unsigned long long)stats.wait_timeout_wakes,
           (unsigned long long)(stats.precompose_samples ? stats.precompose_ns_total / stats.precompose_samples : 0),
           (unsigned long long)stats.precompose_ns_max,
           (unsigned long long)stats.precompose_samples);
    printf("compositor: profile occlusion pixels_saved=%llu surfaces=%llu spans=%llu enabled=%d\n",
           (unsigned long long)stats.occlusion_pixels_saved,
           (unsigned long long)stats.occlusion_surfaces,
           (unsigned long long)stats.occlusion_spans, renderer_optimized && scenegraph_enabled);
    printf("compositor: profile scenegraph nodes=%d rebuilds=%llu cache_hits=%llu composition_rebuilds=%llu composition_cache_hits=%llu enabled=%d\n",
           scene_node_count, (unsigned long long)scene_cache_rebuilds,
           (unsigned long long)scene_cache_hits, (unsigned long long)composition_cache_rebuilds,
           (unsigned long long)composition_cache_hits, renderer_optimized && scenegraph_enabled);
    printf("compositor: profile scenegraph_state enabled=%d current_nodes=%d peak_nodes=%d\n",
           renderer_optimized && scenegraph_enabled, scene_node_count, scene_node_peak);
    printf("compositor: renderer_features partial=%d occlusion=%d scenegraph=%d composition_cache=%d framebuffer_warmup=%d\n",
           renderer_optimized, renderer_optimized && scenegraph_enabled,
           renderer_optimized && scenegraph_enabled, renderer_optimized && scenegraph_enabled,
           renderer_optimized);
}

/* ------------------------------------------------------------------------- */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------- */

static uint32_t pack(uint32_t rgb) {
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return ((r >> (8 - fb.red_size)) << fb.red_pos) |
           ((g >> (8 - fb.green_size)) << fb.green_pos) |
           ((b >> (8 - fb.blue_size)) << fb.blue_pos);
}

static void put(uint8_t *p, uint32_t v) {
    switch(fb.bytes_per_pixel) {
        case 4: *(uint32_t *) p = v; break;
        case 3: p[0] = v; p[1] = v >> 8; p[2] = v >> 16; break;
        default: *(uint16_t *) p = (uint16_t) v; break;
    }
}

static void rect(int x, int y, int w, int h, uint32_t rgb) {
    int sample = ((stats.rect_attempts++ % profile_sample_rate) == 0);
    uint64_t sample_start = sample ? profile_now_ns() : 0;
    if(x < 0) { w += x; x = 0; }
    if(y < 0) { h += y; y = 0; }
    if(x + w > (int) fb.width) w = fb.width - x;
    if(y + h > (int) fb.height) h = fb.height - y;
    if(raster_clip_enabled) {
        if(x<raster_clip_x0){w-=raster_clip_x0-x;x=raster_clip_x0;}
        if(y<raster_clip_y0){h-=raster_clip_y0-y;y=raster_clip_y0;}
        if(x+w>raster_clip_x1)w=raster_clip_x1-x;
        if(y+h>raster_clip_y1)h=raster_clip_y1-y;
    }
    uint64_t sample_clip_end = sample ? profile_now_ns() : 0;
    if(sample) {
        stats.rect_profile_samples++;
        if(sample_clip_end >= sample_start)
            stats.rect_clip_ns += sample_clip_end - sample_start;
    }
    if(w <= 0 || h <= 0)
        return;
    stats.rect_calls++;
    stats.rect_pixels += (uint64_t)w * (uint64_t)h;
    stats.color_pack_calls++;
    uint32_t v = pack(rgb);
    for(int j = 0; j < h; j++) {
        uint8_t *line = back + (uint64_t) (y + j) * fb.pitch + (uint64_t) x * fb.bytes_per_pixel;
        if(fb.bytes_per_pixel == 4) {
            uint32_t *px = (uint32_t *) line;
            for(int i = 0; i < w; i++)
                px[i] = v;
        } else {
            for(int i = 0; i < w; i++)
                put(line + i * fb.bytes_per_pixel, v);
        }
    }
    if(sample) {
        uint64_t sample_end = profile_now_ns();
        stats.rect_draw_samples++;
        if(sample_end >= sample_clip_end)
            stats.rect_draw_ns += sample_end - sample_clip_end;
    }
}

static void outline(int x, int y, int w, int h, uint32_t rgb) {
    rect(x, y, w, 2, rgb);
    rect(x, y + h - 2, w, 2, rgb);
    rect(x, y, 2, h, rgb);
    rect(x + w - 2, y, 2, h, rgb);
}

/* Title text uses the shared system TrueType font when available.  The
 * temporary RGB canvas keeps font rasterization independent of framebuffer
 * pixel layout; the old bitmap remains the no-font fallback. */
static void text(int x, int y, const char *s, uint32_t rgb,
                 uint32_t background, int max_x) {
    int sample = ((stats.text_attempts++ % profile_sample_rate) == 0);
    uint64_t text_start_ns = sample ? profile_now_ns() : 0;
    uint64_t system_start_ns = 0, system_end_ns = 0;
    if(sample) for(const char *p = s; *p; p++) stats.text_chars++;
    if(title_pixels && max_x > x && gui_system_font_available()) {
        int title_y = y - 4;
        gui_canvas_fill(&title_canvas, 0, 0, (int)fb.width, TITLE_H, background);
        if(gui_canvas_clip_push(&title_canvas, 0, 0, max_x, TITLE_H) < 0)
            goto bitmap_fallback;
        system_start_ns = sample ? profile_now_ns() : 0;
        int pen = gui_system_font_draw(&title_canvas, x, TITLE_H - 6,
                                       s, rgb, 16);
        system_end_ns = sample ? profile_now_ns() : 0;
        gui_canvas_clip_pop(&title_canvas);
        if(pen < 0)
            goto bitmap_fallback;
        int x0 = x < 0 ? 0 : x;
        int x1 = max_x > (int)fb.width ? (int)fb.width : max_x;
        int row0 = title_y < 0 ? -title_y : 0;
        int row1 = title_y + TITLE_H > (int)fb.height ?
                   (int)fb.height - title_y : TITLE_H;
        if(raster_clip_enabled) {
            if(x0 < raster_clip_x0) x0 = raster_clip_x0;
            if(x1 > raster_clip_x1) x1 = raster_clip_x1;
            if(title_y + row0 < raster_clip_y0) row0 = raster_clip_y0 - title_y;
            if(title_y + row1 > raster_clip_y1) row1 = raster_clip_y1 - title_y;
        }
        if(row0 < 0) row0 = 0;
        if(row1 > TITLE_H) row1 = TITLE_H;
        for(int row = row0; row < row1; row++) {
            uint8_t *dst = back + (uint64_t)(title_y + row) * fb.pitch;
            for(int col = x0; col < x1; col++)
                put(dst + (uint64_t)col * fb.bytes_per_pixel,
                    pack(title_pixels[(size_t)row * fb.width + col]));
        }
        if(sample) {
            uint64_t text_end_ns = profile_now_ns();
            stats.text_samples++;
            if(text_end_ns >= text_start_ns) stats.text_ns += text_end_ns - text_start_ns;
            if(system_end_ns >= system_start_ns) stats.text_system_ns += system_end_ns - system_start_ns;
        }
        return;
    }

bitmap_fallback:
    uint64_t fallback_start_ns = sample ? profile_now_ns() : 0;
    for(; *s && x + 16 <= max_x; s++, x += 16) {
        const unsigned char *g = font8x8[(unsigned char) *s & 0x7F];
        for(int r = 0; r < 8; r++)
            for(int col = 0; col < 8; col++)
                if(g[r] & (0x80 >> col))
                    rect(x + col * 2, y + r * 2, 2, 2, rgb);
    }
    if(sample) {
        uint64_t text_end_ns = profile_now_ns();
        stats.text_samples++;
        if(text_end_ns >= text_start_ns) stats.text_ns += text_end_ns - text_start_ns;
        if(text_end_ns >= fallback_start_ns) stats.text_fallback_ns += text_end_ns - fallback_start_ns;
    }
}

static void blit(uint32_t *src, int sw, int sh, int x, int y) {
    int sample = ((stats.blit_attempts++ % profile_sample_rate) == 0);
    uint64_t sample_start = sample ? profile_now_ns() : 0;
    int x0 = x < 0 ? -x : 0, y0 = y < 0 ? -y : 0;
    int x1 = sw, y1 = sh;
    if(x + x1 > (int) fb.width) x1 = fb.width - x;
    if(y + y1 > (int) fb.height) y1 = fb.height - y;
    if(raster_clip_enabled) {
        int cx0=raster_clip_x0-x, cy0=raster_clip_y0-y;
        int cx1=raster_clip_x1-x, cy1=raster_clip_y1-y;
        if(x0 < cx0) x0 = cx0;
        if(y0 < cy0) y0 = cy0;
        if(x1 > cx1) x1 = cx1;
        if(y1 > cy1) y1 = cy1;
    }
    uint64_t sample_clip_end = sample ? profile_now_ns() : 0;
    if(sample) {
        stats.blit_profile_samples++;
        if(sample_clip_end >= sample_start)
            stats.blit_clip_ns += sample_clip_end - sample_start;
    }
    if(x0 >= x1 || y0 >= y1)
        return;
    uint64_t copied_pixels = (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
    stats.blit_pixels += copied_pixels;
    stats.blit_bytes += copied_pixels * fb.bytes_per_pixel;
    if(!fast32)
        stats.blit_converted_pixels += copied_pixels;
    for(int j = y0; j < y1; j++) {
        uint8_t *dst = back + (uint64_t) (y + j) * fb.pitch + (uint64_t) (x + x0) * fb.bytes_per_pixel;
        uint32_t *s = src + j * sw + x0;
        if(fast32) {
            memcpy(dst, s, (x1 - x0) * 4);
        } else {
            for(int i = 0; i < x1 - x0; i++)
                { stats.color_pack_calls++; put(dst + i * fb.bytes_per_pixel, pack(s[i])); }
        }
    }
    if(sample) {
        uint64_t sample_end = profile_now_ns();
        stats.blit_draw_samples++;
        if(sample_end >= sample_clip_end)
            stats.blit_draw_ns += sample_end - sample_clip_end;
    }
}

/* The default wallpaper: a vertical gradient (also under a PNG with transparency) */
static void make_wallpaper() {
    uint8_t *save = back;
    back = wallpaper;
    for(uint32_t y = 0; y < fb.height; y++) {
        uint32_t g = 40 + y * 60 / fb.height;
        rect(0, y, fb.width, 1, (g / 3) << 16 | g << 8 | (g + 30));
    }
    back = save;
}

/* The wallpaper pixel at p as 0xRRGGBB (the inverse of pack) */
static uint32_t unpack(const uint8_t *p) {
    uint32_t v;
    switch(fb.bytes_per_pixel) {
        case 4: v = *(const uint32_t *) p; break;
        case 3: v = p[0] | p[1] << 8 | p[2] << 16; break;
        default: v = *(const uint16_t *) p; break;
    }
    uint32_t r = (v >> fb.red_pos) & ((1u << fb.red_size) - 1);
    uint32_t g = (v >> fb.green_pos) & ((1u << fb.green_size) - 1);
    uint32_t b = (v >> fb.blue_pos) & ((1u << fb.blue_size) - 1);
    return (r << (8 - fb.red_size)) << 16 | (g << (8 - fb.green_size)) << 8 | b << (8 - fb.blue_size);
}

/* Reads the whole file into a malloc'd buffer; NULL if it can't */
static uint8_t *read_whole(const char *path, size_t *size) {
    FILE *f = fopen((char *) path, "rb");
    if(!f)
        return NULL;
    uint8_t *data = NULL;
    long sz = -1;
    if(fseek(f, 0, SEEK_END) == 0)
        sz = ftell(f);
    if(sz > 0 && fseek(f, 0, SEEK_SET) == 0 && (data = malloc((size_t) sz)) != NULL &&
       fread(data, 1, (size_t) sz, f) != (size_t) sz) {
        free(data);
        data = NULL;
    }
    fclose(f);
    *size = (size_t) sz;
    return data;
}

/*
 * Draws a PNG over the whole wallpaper: scaled to cover the screen (the part that
 * doesn't fit is cut off evenly on both sides), nearest neighbour, alpha blended
 * over what is already there. 0 on success, -1 (and a message) if it can't
 */
static int load_wallpaper_png(const char *path) {
    size_t sz = 0;
    uint8_t *data = read_whole(path, &sz);
    if(!data) {
        printf("compositor: %s: %s\n", path, strerror(errno));
        return -1;
    }
    PngImage img = {0};
    int rc = png_decode(data, sz, &img);
    free(data);
    if(rc != PNG_OK) {
        printf("compositor: %s: %s\n", path, png_strerror(rc));
        return -1;
    }

    // The part of the image that goes on the screen (same aspect ratio as the screen)
    uint64_t sw = img.width, sh = img.height, dw = fb.width, dh = fb.height;
    uint64_t crop_w = sw, crop_h = sh, crop_x = 0, crop_y = 0;
    if(sw * dh > sh * dw) {
        crop_w = sh * dw / dh;          // wider than the screen: cut the sides
        crop_x = (sw - crop_w) / 2;
    } else {
        crop_h = sw * dh / dw;          // taller: cut the top and the bottom
        crop_y = (sh - crop_h) / 2;
    }

    for(uint64_t y = 0; y < dh; y++) {
        uint64_t sy = crop_y + y * crop_h / dh;
        uint8_t *line = wallpaper + y * fb.pitch;
        const uint8_t *srow = img.rgba + sy * sw * 4;
        for(uint64_t x = 0; x < dw; x++) {
            const uint8_t *sp = srow + (crop_x + x * crop_w / dw) * 4;
            uint8_t *dp = line + x * fb.bytes_per_pixel;
            uint32_t r = sp[0], g = sp[1], b = sp[2], a = sp[3];
            if(a == 0)
                continue;
            if(a < 255) {
                uint32_t under = unpack(dp);
                r = (r * a + ((under >> 16) & 0xFF) * (255 - a)) / 255;
                g = (g * a + ((under >> 8) & 0xFF) * (255 - a)) / 255;
                b = (b * a + (under & 0xFF) * (255 - a)) / 255;
            }
            put(dp, pack(r << 16 | g << 8 | b));
        }
    }
    png_free(&img);
    return 0;
}

/*
 * The wallpaper file: -w path, else assets/wallpaper.png of the root and then of
 * the disk the compositor was started from (argv[0] = <disk>/apps/compositor)
 */
/* Optimized renderer only: pre-fault the buffers before measurement.
 * The baseline deliberately retains the historical lazy first-frame cost. */
static void warm_framebuffers(void) {
    unsigned long start = ticks();
    memcpy(back, wallpaper, fb.size);
    memcpy(screen, wallpaper, fb.size);
    printf("compositor: framebuffer warmup renderer=optimized bytes=%llu elapsed_ms=%llu\n",
           (unsigned long long)fb.size,
           (unsigned long long)(ticks() - start));
}

static void load_wallpaper(const char *path, const char *argv0) {
    make_wallpaper();
    if(path) {
        if(strcmp(path, "none") != 0)
            load_wallpaper_png(path);
        return;
    }
    if(access("/assets/wallpaper.png", 0) == 0) {
        load_wallpaper_png("/assets/wallpaper.png");
        return;
    }
    char other[256];
    const char *apps = NULL;
    for(const char *p = argv0; *p && !apps; p++)
        if(strncmp((char *) p, "/apps/", 6) == 0)
            apps = p;
    if(apps && apps != argv0 && (size_t) (apps - argv0) + 24 < sizeof(other)) {
        memcpy(other, argv0, apps - argv0);
        strcpy(other + (apps - argv0), "/assets/wallpaper.png");
        if(access(other, 0) == 0)
            load_wallpaper_png(other);
    }
}

/* ------------------------------------------------------------------------- */
/* Windows                                                                   */
/* ------------------------------------------------------------------------- */

static int decorated(window_t *w) {
    return w->role == GUI_ROLE_WINDOW && !(w->flags & GUI_FLAG_NODECOR) && !w->fullscreen;
}

static int resizable(window_t *w) {
    return w->role == GUI_ROLE_WINDOW && !(w->flags & GUI_FLAG_NORESIZE);
}

// The topmost ordinary window that is shown, -1 if none
static int top_window() {
    for(int k = nwin - 1; k >= 0; k--) {
        window_t *w = &wins[order[k]];
        if(w->role == GUI_ROLE_WINDOW && !w->minimized)
            return order[k];
    }
    return -1;
}

// A full screen window on top covers the panels too
static int fullscreen_on_top() {
    int t = top_window();
    return t >= 0 && wins[t].fullscreen;
}

// Drawn and gets input
static int shown(window_t *w) {
    if(!w->used || w->minimized || w->dismissed)
        return 0;
    return w->role != GUI_ROLE_PANEL || !fullscreen_on_top();
}

// The whole window on the screen, frame included
static void frame_box(window_t *w, int *x, int *y, int *fw, int *fh) {
    int d = decorated(w);
    *x = w->x - (d ? BORDER : 0);
    *y = w->y - (d ? TITLE_H + BORDER : 0);
    *fw = w->w + (d ? 2 * BORDER : 0);
    *fh = w->h + (d ? TITLE_H + 2 * BORDER : 0);
}

// Left edge of title box n (0 close, then maximize if resizable, then minimize)
static int box_x(window_t *w, int n) {
    return w->x + w->w - CLOSE_W - 3 - n * (CLOSE_W + 4);
}

static int boxes(window_t *w) {
    return resizable(w) ? 3 : 2;
}

static int send_to(window_t *w, gui_msg_t *m) {
    m->win = w->id;
    mx_handle_t channel = clients[w->client].h;
    if(channel == MX_HANDLE_INVALID) {
        errno = EPIPE;
        return -1;
    }
    return h_channel_write(channel, m, sizeof(*m), 0, 0);
}

static int send_simple(window_t *w, uint32_t type, int x, int y, uint32_t code, int value) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.x = x;
    m.y = y;
    m.code = code;
    m.value = value;
    return send_to(w, &m);
}

/* GUI_FRAME is a completion notification, not a best-effort input event.
 * Keep it pending until the client channel accepts it. A full channel must
 * never make the client wait forever for a frame that was already composed. */
static unsigned long frame_notify_retries;
static unsigned long frame_notify_sent;

static int frame_notifications_pending(void) {
    for(int i = 0; i < MAX_WINDOWS; i++)
        if(wins[i].used && wins[i].frame_wanted)
            return 1;
    return 0;
}

static void flush_frame_notifications(void) {
    for(int i = 0; i < MAX_WINDOWS; i++) {
        window_t *w = &wins[i];
        if(!w->used || !w->frame_wanted)
            continue;
        if(send_simple(w, GUI_FRAME, 0, 0, 0, 0) == 0) {
            w->frame_wanted = 0;
            frame_notify_sent++;
        } else {
            frame_notify_retries++;
        }
    }
}

static int find_window(int client, uint32_t id) {
    for(int i = 0; i < MAX_WINDOWS; i++)
        if(wins[i].used && wins[i].id == id && wins[i].client == client)
            return i;
    return -1;
}

static int find_id(uint32_t id) {
    for(int i = 0; i < MAX_WINDOWS; i++)
        if(id && wins[i].used && wins[i].id == id)
            return i;
    return -1;
}

// The surface a popup belongs to in the end (a window or a panel)
static int root_of(int i) {
    for(int n = 0; i >= 0 && wins[i].role == GUI_ROLE_POPUP && n < MAX_WINDOWS; n++)
        i = wins[i].parent;
    return i;
}

// t is popup p or one of the surfaces p belongs to
static int related(int t, int p) {
    for(int n = 0; p >= 0 && n <= MAX_WINDOWS; n++) {
        if(p == t)
            return 1;
        p = wins[p].role == GUI_ROLE_POPUP ? wins[p].parent : -1;
    }
    return 0;
}

static int state_of(window_t *w) {
    return (w->fullscreen ? GUI_STATE_FULLSCREEN : 0) | (w->maximized ? GUI_STATE_MAXIMIZED : 0) |
           (w->minimized ? GUI_STATE_MINIMIZED : 0);
}

/* The window list (GUI_WATCH): ordinary windows only */
static void announce_to(int c, int i) {
    window_t *w = &wins[i];
    if(w->role != GUI_ROLE_WINDOW || !clients[c].active || !clients[c].watch)
        return;
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_WINDOW;
    m.code = w->id;
    m.value = state_of(w) | (focus >= 0 && root_of(focus) == i ? GUI_WIN_FOCUSED : 0);
    m.x = w->x;
    m.y = w->y;
    m.w = w->w;
    m.h = w->h;
    memcpy(m.text, w->title, GUI_TITLE_LEN);
    h_channel_write(clients[c].h, &m, sizeof(m), 0, 0);
}

static void announce(int i) {
    for(int c = 0; c < MAX_CLIENTS; c++)
        announce_to(c, i);
}

static void announce_gone(uint32_t id) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_WINDOW_GONE;
    m.code = id;
    for(int c = 0; c < MAX_CLIENTS; c++)
        if(clients[c].active && clients[c].watch)
            h_channel_write(clients[c].h, &m, sizeof(m), 0, 0);
}

static void send_state(int i) {
    send_simple(&wins[i], GUI_STATE, 0, 0, 0, state_of(&wins[i]));
    announce(i);
}

static void set_focus(int i) {
    if(i == focus)
        return;
    int old = focus;
    if(old >= 0 && wins[old].used)
        send_simple(&wins[old], GUI_FOCUS, 0, 0, 0, 0);
    focus = i;
    if(i >= 0)
        send_simple(&wins[i], GUI_FOCUS, 0, 0, 0, 1);
    if(old >= 0 && wins[old].used)
        announce(root_of(old));
    if(i >= 0)
        announce(root_of(i));
    mark_full_dirty();
}

// The keyboard to the newest open popup, else to the top window
static void refocus() {
    for(int k = nwin - 1; k >= 0; k--) {
        if(wins[order[k]].role == GUI_ROLE_POPUP && shown(&wins[order[k]])) {
            set_focus(order[k]);
            return;
        }
    }
    set_focus(top_window());
}

// Back to the window that had the keyboard before a popup took it
static void return_focus(uint32_t id) {
    int r = find_id(id);
    if(r >= 0 && shown(&wins[r]) && wins[r].role != GUI_ROLE_PANEL)
        set_focus(r);
    else
        refocus();
}

static void raise_window(int i) {
    int k = 0;
    while(k < nwin && order[k] != i)
        k++;
    if(k == nwin)
        return;
    for(; k < nwin - 1; k++)
        order[k] = order[k + 1];
    order[nwin - 1] = i;
    mark_full_dirty();
}

// No more pointer state for window i (gone, hidden or moved by the compositor)
static void forget_pointer(int i) {
    if(drag == i) drag = -1;
    if(sizing == i) sizing = -1;
    if(grab == i) grab = -1;
    if(hover == i) hover = -1;
}

/**
 * Popup i is not shown any more (a press outside, its parent changed or went):
 * the client gets GUI_POPUP_DONE and destroys it. Its own popups go too
 */
static void dismiss(int i) {
    window_t *w = &wins[i];
    if(w->role != GUI_ROLE_POPUP || w->dismissed)
        return;
    w->dismissed = 1;
    send_simple(w, GUI_POPUP_DONE, 0, 0, 0, 0);
    for(int k = 0; k < MAX_WINDOWS; k++)
        if(wins[k].used && wins[k].role == GUI_ROLE_POPUP && wins[k].parent == i)
            dismiss(k);
    forget_pointer(i);
    if(focus == i)
        return_focus(w->ret_focus);
    mark_full_dirty();
}

static void dismiss_children(int i) {
    for(int k = 0; k < MAX_WINDOWS; k++)
        if(wins[k].used && wins[k].role == GUI_ROLE_POPUP && wins[k].parent == i)
            dismiss(k);
}

/* Panels: where they are and what they keep free */

// The edge whose zone a panel keeps free: anchored to it and not to the opposite one
static int panel_edge(int a) {
    if((a & GUI_EDGE_TOP) && !(a & GUI_EDGE_BOTTOM)) return GUI_EDGE_TOP;
    if((a & GUI_EDGE_BOTTOM) && !(a & GUI_EDGE_TOP)) return GUI_EDGE_BOTTOM;
    if((a & GUI_EDGE_LEFT) && !(a & GUI_EDGE_RIGHT)) return GUI_EDGE_LEFT;
    if((a & GUI_EDGE_RIGHT) && !(a & GUI_EDGE_LEFT)) return GUI_EDGE_RIGHT;
    return 0;
}

// Anchored to both opposite edges: as long as the screen
static void panel_size(int a, int *w, int *h) {
    if((a & GUI_EDGE_LEFT) && (a & GUI_EDGE_RIGHT))
        *w = fb.width;
    if((a & GUI_EDGE_TOP) && (a & GUI_EDGE_BOTTOM))
        *h = fb.height;
    if(*w > GUI_MAX_W) *w = GUI_MAX_W;
    if(*h > GUI_MAX_H) *h = GUI_MAX_H;
}

// Position of a panel of w x h: at its edges, centered along the free direction
static void panel_place(window_t *p, int w, int h) {
    int a = p->anchor;
    p->x = (a & GUI_EDGE_LEFT) ? 0 : (a & GUI_EDGE_RIGHT) ? (int) fb.width - w : ((int) fb.width - w) / 2;
    p->y = (a & GUI_EDGE_TOP) ? 0 : (a & GUI_EDGE_BOTTOM) ? (int) fb.height - h : ((int) fb.height - h) / 2;
}

// Where a maximized window goes: its contents inside the work area
static void max_box(window_t *w, int *x, int *y, int *mw, int *mh) {
    int d = !(w->flags & GUI_FLAG_NODECOR);
    *x = wa_x + (d ? BORDER : 0);
    *y = wa_y + (d ? TITLE_H + BORDER : 0);
    *mw = wa_w - (d ? 2 * BORDER : 0);
    *mh = wa_h - (d ? TITLE_H + 2 * BORDER : 0);
    if(*mw < 1) *mw = 1;
    if(*mh < 1) *mh = 1;
    if(*mw > GUI_MAX_W) *mw = GUI_MAX_W;
    if(*mh > GUI_MAX_H) *mh = GUI_MAX_H;
}

static void send_resize(window_t *w, int nw, int nh) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_RESIZE;
    m.w = nw;
    m.h = nh;
    send_to(w, &m);
}

/**
 * The work area after a panel came, went or changed: maximized windows follow it
 */
static void update_workarea() {
    int zone[16] = {0};
    for(int i = 0; i < MAX_WINDOWS; i++) {
        window_t *p = &wins[i];
        int e = p->used && p->role == GUI_ROLE_PANEL ? panel_edge(p->anchor) : 0;
        if(e && p->exclusive > zone[e])
            zone[e] = p->exclusive;
    }
    int x = zone[GUI_EDGE_LEFT], y = zone[GUI_EDGE_TOP];
    int w = (int) fb.width - x - zone[GUI_EDGE_RIGHT];
    int h = (int) fb.height - y - zone[GUI_EDGE_BOTTOM];
    if(w < 64 || h < 64) {      // panels that leave nothing: ignore their zones
        x = y = 0;
        w = fb.width;
        h = fb.height;
    }
    if(x == wa_x && y == wa_y && w == wa_w && h == wa_h)
        return;
    wa_x = x;
    wa_y = y;
    wa_w = w;
    wa_h = h;
    for(int i = 0; i < MAX_WINDOWS; i++) {
        window_t *m = &wins[i];
        if(!m->used || m->role != GUI_ROLE_WINDOW || !m->maximized)
            continue;
        int nx, ny, nw, nh;
        max_box(m, &nx, &ny, &nw, &nh);
        if(m->fullscreen) {         // back to this when it leaves the full screen
            m->saved_x = nx;
            m->saved_y = ny;
            m->saved_w = nw;
            m->saved_h = nh;
            continue;
        }
        m->x = nx;
        m->y = ny;
        if(nw != m->w || nh != m->h)
            send_resize(m, nw, nh);
        announce(i);
    }
    mark_full_dirty();
}

/**
 * The whole screen for window i (on), or its window back (off). The client
 * gets GUI_STATE, then GUI_RESIZE: it answers with a buffer of that size
 */
static void set_fullscreen(int i, int on) {
    window_t *w = &wins[i];
    if(on == w->fullscreen || w->role != GUI_ROLE_WINDOW)
        return;
    int nw, nh;
    dismiss_children(i);
    if(on) {
        w->saved_x = w->x;
        w->saved_y = w->y;
        w->saved_w = w->w;
        w->saved_h = w->h;
        w->x = w->y = 0;
        nw = fb.width;
        nh = fb.height;
        w->minimized = 0;
        raise_window(i);
        set_focus(i);
    } else {
        w->x = w->saved_x;
        w->y = w->saved_y;
        nw = w->saved_w;
        nh = w->saved_h;
    }
    w->fullscreen = on;
    forget_pointer(i);
    send_state(i);
    send_resize(w, nw, nh);
    mark_full_dirty();
}

/**
 * The work area for window i (on), or its size and place before (off):
 * GUI_STATE, then GUI_RESIZE like set_fullscreen
 */
static void set_maximized(int i, int on) {
    window_t *w = &wins[i];
    if(on == w->maximized || !resizable(w) || w->fullscreen)
        return;
    int nw, nh;
    dismiss_children(i);
    if(on) {
        w->max_x = w->x;
        w->max_y = w->y;
        w->max_w = w->w;
        w->max_h = w->h;
        max_box(w, &w->x, &w->y, &nw, &nh);
    } else {
        w->x = w->max_x;
        w->y = w->max_y;
        nw = w->max_w;
        nh = w->max_h;
    }
    w->maximized = on;
    forget_pointer(i);
    send_state(i);
    if(nw != w->w || nh != w->h)
        send_resize(w, nw, nh);
    mark_full_dirty();
}

static void set_minimized(int i, int on) {
    window_t *w = &wins[i];
    if(on == w->minimized || w->role != GUI_ROLE_WINDOW)
        return;
    w->minimized = on;
    if(on) {
        dismiss_children(i);
        forget_pointer(i);
        if(focus >= 0 && root_of(focus) == i)
            refocus();
    }
    send_state(i);
    mark_full_dirty();
}

// Shown, on top, with the keyboard (the taskbar, Alt+Tab)
static void activate(int i) {
    set_minimized(i, 0);
    raise_window(i);
    set_focus(i);
}

static void remove_window(int i) {
    window_t *w = &wins[i];
    int role = w->role;
    uint32_t id = w->id, ret = w->ret_focus;
    dismiss_children(i);
    for(int k = 0; k < MAX_WINDOWS; k++)
        if(wins[k].used && wins[k].role == GUI_ROLE_POPUP && wins[k].parent == i)
            wins[k].parent = -1;
    forget_pointer(i);
    if(w->buf)
        munmap(w->buf, (size_t) w->w * w->h * 4);
    if(w->kernel_window > 0)
        h_close(w->kernel_window);
    int k = 0;
    while(k < nwin && order[k] != i)
        k++;
    if(k < nwin) {
        for(; k < nwin - 1; k++)
            order[k] = order[k + 1];
        nwin--;
    }
    /* Preserve telemetry when a client destroys its surface before shutdown. */
    report_window_profile(w);
    memset(w, 0, sizeof(*w));
    if(focus == i) {
        focus = -1;
        if(role == GUI_ROLE_POPUP)
            return_focus(ret);
        else
            refocus();
    }
    if(role == GUI_ROLE_WINDOW)
        announce_gone(id);
    if(role == GUI_ROLE_PANEL)
        update_workarea();
    mark_full_dirty();
}

/**
 * Maps the VMO backing of a transferred Surface: NULL if its layout is invalid
 */
static uint32_t *map_buffer(int surface, int w, int h) {
    h_surface_info_t info;
    if(h_surface_info(surface, &info) < 0 || info.width != (uint32_t)w ||
       info.height != (uint32_t)h || info.format != H_SURFACE_FORMAT_XRGB8888 ||
       info.stride != (uint32_t)w * 4 || info.size != (uint64_t)w * h * 4)
        return NULL;
    int vmo = h_surface_get_vmo(surface, H_RIGHT_READ | H_RIGHT_MAP);
    if(vmo < 0) return NULL;
    uint32_t *p = h_vmo_map(vmo, NULL, info.size, PROT_READ, 0, 0);
    int saved = errno;
    h_close(vmo);
    errno = saved;
    return p == MAP_FAILED ? NULL : p;
}
static int create_kernel_window(int surface) { return h_window_create(surface); }
static int replace_kernel_surface(int window, int surface) { return h_window_set_surface(window, surface); }

// Keeps a popup on the screen
static void clamp_popup(window_t *w) {
    if(w->x + w->w > (int) fb.width) w->x = (int) fb.width - w->w;
    if(w->y + w->h > (int) fb.height) w->y = (int) fb.height - w->h;
    if(w->x < 0) w->x = 0;
    if(w->y < 0) w->y = 0;
}

enum { AT_NONE, AT_CONTENT, AT_TITLE, AT_CLOSE, AT_MAX, AT_MIN, AT_GRIP, AT_FRAME };

// The window under the point (popups, then panels, then windows, top first) and which part of it
static int window_at(int x, int y, int *part) {
    static const int layers[] = { GUI_ROLE_POPUP, GUI_ROLE_PANEL, GUI_ROLE_WINDOW };
    for(int l = 0; l < 3; l++) {
        for(int k = nwin - 1; k >= 0; k--) {
            window_t *w = &wins[order[k]];
            if(w->role != layers[l] || !shown(w))
                continue;
            int fx, fy, fw, fh;
            frame_box(w, &fx, &fy, &fw, &fh);
            if(x < fx || x >= fx + fw || y < fy || y >= fy + fh)
                continue;
            if(resizable(w) && decorated(w) && !w->maximized && x >= fx + fw - GRIP && y >= fy + fh - GRIP)
                *part = AT_GRIP;
            else if(x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h)
                *part = AT_CONTENT;
            else if(decorated(w) && y < w->y && y >= w->y - TITLE_H) {
                *part = AT_TITLE;
                for(int n = 0; n < boxes(w); n++)
                    if(x >= box_x(w, n) && x < box_x(w, n) + CLOSE_W)
                        *part = n == 0 ? AT_CLOSE : (n == 1 && resizable(w)) ? AT_MAX : AT_MIN;
            } else
                *part = AT_FRAME;
            return order[k];
        }
    }
    *part = AT_NONE;
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Clients                                                                   */
/* ------------------------------------------------------------------------- */

static void drop_client(int c) {
    clients[c].watch = 0;
    for(int i = 0; i < MAX_WINDOWS; i++)
        if(wins[i].used && wins[i].client == c)
            remove_window(i);
    clients[c].active = 0;
    clients[c].trusted = 0;
    mx_handle_close(clients[c].h);
    clients[c].h = MX_HANDLE_INVALID;
}

static void error_to(int c, uint32_t err, uint32_t request) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_ERROR;
    m.code = err;
    m.value = (int32_t) request;
    h_channel_write(clients[c].h, &m, sizeof(m), 0, 0);
}

/**
 * GUI_CREATE of client c with a transferred Surface: 0, or an errno for GUI_ERROR
 */
static int create_surface(int c, gui_msg_t *m, int surface) {
    int role = m->value, parent = -1;
    if(surface < 0 || m->w <= 0 || m->h <= 0 || m->w > GUI_MAX_W || m->h > GUI_MAX_H)
        return EINVAL;
    if(role == GUI_ROLE_PANEL) {
        if(!clients[c].trusted)
            return EPERM;           // only the shell the compositor started
        if((m->x & (GUI_EDGE_TOP | GUI_EDGE_BOTTOM | GUI_EDGE_LEFT | GUI_EDGE_RIGHT)) == 0)
            return EINVAL;
    } else if(role == GUI_ROLE_POPUP) {
        parent = find_window(c, m->ch);     // one of its own surfaces, shown
        if(parent < 0 || !shown(&wins[parent]))
            return EINVAL;
    } else if(role != GUI_ROLE_WINDOW) {
        return EINVAL;
    }
    int slot = -1;
    for(int k = 0; k < MAX_WINDOWS && slot < 0; k++)
        if(!wins[k].used)
            slot = k;
    if(slot < 0)
        return ENOMEM;
    uint32_t *buf = map_buffer(surface, m->w, m->h);
    if(buf == NULL)
        return EINVAL;
    int kernel_window = create_kernel_window(surface);
    if(kernel_window < 0) {
        int err = errno;
        munmap(buf, (size_t) m->w * m->h * 4);
        return err ? err : EINVAL;
    }
    window_t *w = &wins[slot];
    memset(w, 0, sizeof(*w));
    w->used = 1;
    w->id = next_id++;
    w->profile_render_min_ns = UINT64_MAX;
    w->profile_surface_min_ns = UINT64_MAX;
    w->client = c;
    w->role = role;
    w->w = m->w;
    w->h = m->h;
    w->buf = buf;
    w->kernel_window = kernel_window;
    w->flags = m->code;
    w->parent = parent;
    memcpy(w->title, m->text, GUI_TITLE_LEN);
    w->title[GUI_TITLE_LEN - 1] = 0;
    int want_w = w->w, want_h = w->h;
    if(role == GUI_ROLE_PANEL) {
        w->anchor = m->x & (GUI_EDGE_TOP | GUI_EDGE_BOTTOM | GUI_EDGE_LEFT | GUI_EDGE_RIGHT);
        int dim = (panel_edge(w->anchor) & (GUI_EDGE_TOP | GUI_EDGE_BOTTOM)) ? (int) fb.height : (int) fb.width;
        w->exclusive = m->y < 0 ? 0 : m->y > dim / 2 ? dim / 2 : m->y;
        panel_size(w->anchor, &want_w, &want_h);
        panel_place(w, want_w, want_h);
    } else if(role == GUI_ROLE_POPUP) {
        w->x = wins[parent].x + m->x;
        w->y = wins[parent].y + m->y;
        clamp_popup(w);
        w->ret_focus = focus >= 0 ? wins[focus].id : 0;
    } else {
        // Cascade from the top left of the work area, inside it
        int k = (w->id - 1) % 8;
        w->x = wa_x + 60 + k * 48;
        w->y = wa_y + 60 + TITLE_H + k * 40;
        if(w->x + w->w > wa_x + wa_w)
            w->x = wa_w > w->w ? wa_x + wa_w - w->w : wa_x;
        if(w->y + w->h > wa_y + wa_h)
            w->y = wa_h > w->h + TITLE_H ? wa_y + wa_h - w->h : wa_y + TITLE_H;
    }
    order[nwin++] = slot;
    gui_msg_t a;
    memset(&a, 0, sizeof(a));
    a.type = GUI_CREATED;
    a.x = w->x;
    a.y = w->y;
    a.w = want_w;
    a.h = want_h;
    a.code = fb.width;
    a.value = fb.height;
    send_to(w, &a);
    if(want_w != w->w || want_h != w->h)
        send_resize(w, want_w, want_h);
    if(role == GUI_ROLE_PANEL)
        update_workarea();
    else
        set_focus(slot);            // a popup takes the keyboard while it is open
    if(role == GUI_ROLE_WINDOW)
        announce(slot);
    mark_full_dirty();
    return 0;
}

/**
 * A request of client c: 0, or -1 if it is gone (or broke the protocol)
 */
static int client_request(int c) {
    gui_msg_t m;
    int32_t handles[H_CHANNEL_MAX_HANDLES];
    uint32_t bytes = 0, nhandles = 0;
    mx_status_t st = h_channel_read(clients[c].h, &m, sizeof(m), handles,
                                    H_CHANNEL_MAX_HANDLES, &bytes, &nhandles);
    if(st < 0) return errno == EAGAIN ? 0 : -1;
    if(bytes != sizeof(m)) {
        for(uint32_t k = 0; k < nhandles; k++) h_close(handles[k]);
        return -1;
    }
    int surface = nhandles == 1 ? handles[0] : -1;
    if((m.type == GUI_CREATE || m.type == GUI_BUFFER) ? nhandles != 1 : nhandles != 0) {
        for(uint32_t k = 0; k < nhandles; k++) h_close(handles[k]);
        return -1;
    }
    int i = (m.type == GUI_CREATE) ? -1 : find_window(c, m.win);
    int err = 0;
    switch(m.type) {
        case GUI_CREATE:
            err = create_surface(c, &m, surface);
            break;
        case GUI_BUFFER: {
            uint32_t *buf = NULL;
            if(i < 0 || surface < 0 || m.w <= 0 || m.h <= 0 || m.w > GUI_MAX_W || m.h > GUI_MAX_H ||
               (buf = map_buffer(surface, m.w, m.h)) == NULL) {
                err = EINVAL;
                break;
            }
            window_t *w = &wins[i];
            if(replace_kernel_surface(w->kernel_window, surface) < 0) {
                err = errno ? errno : EINVAL;
                munmap(buf, (size_t) m.w * m.h * 4);
                break;
            }
            munmap(w->buf, (size_t) w->w * w->h * 4);
            w->buf = buf;
            w->w = m.w;
            w->h = m.h;
            if(w->role == GUI_ROLE_PANEL)
                panel_place(w, w->w, w->h);
            else if(w->role == GUI_ROLE_POPUP)
                clamp_popup(w);
            w->frame_wanted = 1;
            mark_full_dirty();
            break;
        }
        case GUI_DAMAGE:
            if(i >= 0) {
                wins[i].frame_wanted = 1;
                if(!renderer_optimized || full_redraw_required) mark_full_dirty();
                else mark_damage_rect(&wins[i]);
            }
            break;
        case GUI_MOVE:
            if(i >= 0 && wins[i].role == GUI_ROLE_WINDOW) {
                /* Redraw both the old and new window bounds. Their union is
                 * the minimal safe damage region for a move; forcing a full
                 * screen redraw here defeats the optimized renderer. */
                mark_damage_rect(&wins[i]);
                wins[i].x = m.x;
                wins[i].y = m.y;
                mark_damage_rect(&wins[i]);
                wins[i].frame_wanted = 1;
            } else if(i >= 0) err = EPERM;
            break;
        case GUI_TITLE:
            if(i >= 0) {
                memcpy(wins[i].title, m.text, GUI_TITLE_LEN);
                wins[i].title[GUI_TITLE_LEN - 1] = 0;
                announce(i);
                mark_full_dirty();
            }
            break;
        case GUI_DESTROY:
            if(i >= 0)
                remove_window(i);
            break;
        case GUI_FULLSCREEN:
            if(i >= 0)
                set_fullscreen(i, m.value != 0);
            break;
        case GUI_MAXIMIZE:
            if(i >= 0)
                set_maximized(i, m.value != 0);
            break;
        case GUI_WATCH:
            if(!clients[c].trusted) {
                err = EPERM;
                break;
            }
            clients[c].watch = m.value != 0;
            for(int k = 0; k < nwin; k++)       // what there is now, bottom first
                announce_to(c, order[k]);
            break;
        case GUI_MANAGE: {
            int t = find_id(m.code);
            if(t < 0 || wins[t].role != GUI_ROLE_WINDOW) {
                err = ENOENT;
                break;
            }
            if(!clients[c].trusted && wins[t].client != c) {
                err = EPERM;
                break;
            }
            if(m.value == GUI_MANAGE_ACTIVATE)
                activate(t);
            else if(m.value == GUI_MANAGE_MINIMIZE)
                set_minimized(t, 1);
            else if(m.value == GUI_MANAGE_CLOSE)
                send_simple(&wins[t], GUI_CLOSE, 0, 0, 0, 0);
            else
                err = EINVAL;
            break;
        }
        default:
            err = EINVAL;
    }
    if(err)
        error_to(c, err, m.type);
    if(surface >= 0 && (m.type == GUI_CREATE || m.type == GUI_BUFFER))
        h_close(surface);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The screen                                                                */
/* ------------------------------------------------------------------------- */

static void draw_pointer() {
    // An arrow with an outline
    for(int r = 0; r < 16; r++) {
        int len = r < 11 ? r + 1 : 16 - r;
        rect(cx - 1, cy + r - 1, len + 2, 3, 0x000000);
    }
    for(int r = 0; r < 15; r++) {
        int len = r < 10 ? r : 15 - r - 1;
        if(len > 0)
            rect(cx, cy + r, len, 1, 0xFFFFFF);
    }
}

static void draw_frame(int i) {
    window_t *w = &wins[i];
    int fx, fy, fw, fh;
    frame_box(w, &fx, &fy, &fw, &fh);
    int active = focus >= 0 && root_of(focus) == i;
    rect(fx + 6, fy + 6, fw, fh, 0x101418);                         // shadow
    rect(fx, fy, fw, fh, active ? 0xE8E8E8 : 0x707070);             // frame
    rect(w->x, w->y - TITLE_H, w->w, TITLE_H, active ? 0x3060A0 : 0x484848);
    text(w->x + 6, w->y - TITLE_H + 4, w->title,
         active ? 0xFFFFFF : 0xB0B0B0,
         active ? 0x3060A0 : 0x484848,
         box_x(w, boxes(w) - 1) - 3);
    int by = w->y - TITLE_H + 3;
    for(int n = 0; n < boxes(w); n++) {
        int bx = box_x(w, n);
        if(bx < w->x)
            break;
        if(n == 0) {
            rect(bx, by, CLOSE_W, CLOSE_W, active ? 0xC04040 : 0x606060);
            for(int d = 4; d < CLOSE_W - 4; d++) {      // an X
                rect(bx + d, by + d, 2, 2, 0xFFFFFF);
                rect(bx + CLOSE_W - 2 - d, by + d, 2, 2, 0xFFFFFF);
            }
        } else if(n == 1 && resizable(w)) {
            rect(bx, by, CLOSE_W, CLOSE_W, active ? 0x4878B8 : 0x606060);
            outline(bx + 4, by + 4, CLOSE_W - 8, CLOSE_W - 8, 0xFFFFFF);    // a square
            if(w->maximized)
                outline(bx + 6, by + 2, CLOSE_W - 8, CLOSE_W - 8, 0xFFFFFF);
        } else {
            rect(bx, by, CLOSE_W, CLOSE_W, active ? 0x4878B8 : 0x606060);
            rect(bx + 4, by + CLOSE_W - 6, CLOSE_W - 8, 2, 0xFFFFFF);       // a line
        }
    }
}

/* Submitted surface area is counted per surface, so overlapping windows
 * contribute more than once. This is workload, not visible/occlusion area. */
static void stats_scene() {
    for(int k = 0; k < nwin; k++) {
        window_t *w = &wins[order[k]];
        if(!shown(w)) continue;
        if(w->role == GUI_ROLE_WINDOW) stats.shown_windows_total++;
        else if(w->role == GUI_ROLE_PANEL) stats.panels_total++;
        else if(w->role == GUI_ROLE_POPUP) stats.popups_total++;
        if(w->w <= 0 || w->h <= 0) continue;
        stats.surface_pixels_total += (uint64_t)w->w * (uint64_t)w->h;
        int64_t x0 = w->x < 0 ? 0 : w->x, y0 = w->y < 0 ? 0 : w->y;
        int64_t x1 = (int64_t)w->x + w->w, y1 = (int64_t)w->y + w->h;
        if(x1 > fb.width) x1 = fb.width;
        if(y1 > fb.height) y1 = fb.height;
        if(x1 > x0 && y1 > y0)
            stats.surface_pixels_clipped += (uint64_t)(x1-x0) * (uint64_t)(y1-y0);
    }
}

static void report_window_profile(window_t *w) {
    if(!w || !w->used || !w->profile_frames) return;
    printf("compositor: profile window id=%u role=%d title=%.24s frames=%llu "
           "render_ns_avg=%llu render_ns_min=%llu render_ns_max=%llu "
           "surface_ns_avg=%llu surface_ns_min=%llu surface_ns_max=%llu "
           "surface_pixels=%llu blits=%llu slow_frames_gt_16ms=%llu\n",
           w->id, w->role, w->title,
           (unsigned long long)w->profile_frames,
           (unsigned long long)(w->profile_render_ns / w->profile_frames),
           (unsigned long long)w->profile_render_min_ns,
           (unsigned long long)w->profile_render_max_ns,
           (unsigned long long)(w->profile_surface_ns / w->profile_frames),
           (unsigned long long)w->profile_surface_min_ns,
           (unsigned long long)w->profile_surface_max_ns,
           (unsigned long long)w->profile_surface_pixels,
           (unsigned long long)w->profile_blit_calls,
           (unsigned long long)w->profile_slow_frames);
}

static void report_window_profiles() {
    for(int i = 0; i < MAX_WINDOWS; i++)
        report_window_profile(&wins[i]);
}

/*
 * Optimized renderer only: subtract opaque surfaces drawn later in Z order
 * from the current surface, then blit only the remaining horizontal spans.
 * The baseline renderer deliberately keeps its original full-surface blit.
 */
static int compositor_layer(int role) {
    if(role == GUI_ROLE_WINDOW) return 0;
    if(role == GUI_ROLE_PANEL) return 1;
    if(role == GUI_ROLE_POPUP) return 2;
    return -1;
}

/*
 * Cached scene graph and composition plan. The graph is rebuilt only when
 * window state, stacking, geometry, focus, or decorations change. Each
 * surface's visible area is represented as non-overlapping rectangles.
 * Since rectangle occlusion changes only at window Y edges, the plan is
 * built by bands rather than scanning every pixel row.
 */
#define SCENE_MAX_SPANS (2 * MAX_WINDOWS + 2) * (MAX_WINDOWS + 1)
typedef struct {
    int x0, y0, x1, y1;
} composition_span_t;
typedef struct {
    int index, layer, order_pos;
    int decorated, resizable;
    int x0, y0, x1, y1;
    uint32_t span_count;
    composition_span_t spans[SCENE_MAX_SPANS];
} scene_node_t;
static scene_node_t scene_nodes[MAX_WINDOWS];
static int scene_node_count;
static uint64_t scene_signature_cached;
static int scene_cache_valid;
static uint64_t scene_cache_rebuilds, scene_cache_hits;
static uint64_t composition_cache_rebuilds, composition_cache_hits;

static uint64_t scene_hash_bytes(uint64_t h, const void *data, size_t size) {
    const uint8_t *p = (const uint8_t *)data;
    for(size_t i = 0; i < size; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}
#define SCENE_HASH_FIELD(h, v) do { __typeof__(v) scene_value = (v); \
    (h) = scene_hash_bytes((h), &scene_value, sizeof(scene_value)); } while(0)

static uint64_t scene_signature(void) {
    uint64_t h = 1469598103934665603ULL;
    SCENE_HASH_FIELD(h, nwin);
    SCENE_HASH_FIELD(h, focus);
    SCENE_HASH_FIELD(h, sizing);
    for(int k = 0; k < nwin; k++) {
        int index = order[k];
        SCENE_HASH_FIELD(h, index);
        if(index < 0 || index >= MAX_WINDOWS) continue;
        window_t *w = &wins[index];
        SCENE_HASH_FIELD(h, w->used);
        SCENE_HASH_FIELD(h, w->id);
        SCENE_HASH_FIELD(h, w->role);
        SCENE_HASH_FIELD(h, w->x); SCENE_HASH_FIELD(h, w->y);
        SCENE_HASH_FIELD(h, w->w); SCENE_HASH_FIELD(h, w->h);
        SCENE_HASH_FIELD(h, w->buf);
        SCENE_HASH_FIELD(h, w->flags);
        SCENE_HASH_FIELD(h, w->fullscreen);
        SCENE_HASH_FIELD(h, w->maximized);
        SCENE_HASH_FIELD(h, w->minimized);
        SCENE_HASH_FIELD(h, w->dismissed);
        h = scene_hash_bytes(h, w->title, sizeof(w->title));
    }
    return h;
}

static int scene_add_span(scene_node_t *node, int x0, int y0, int x1, int y1) {
    if(x0 >= x1 || y0 >= y1) return 1;
    if(node->span_count >= SCENE_MAX_SPANS) return 0;
    composition_span_t *span = &node->spans[node->span_count++];
    span->x0 = x0; span->y0 = y0; span->x1 = x1; span->y1 = y1;
    return 1;
}

static void scene_build_composition(scene_node_t *node) {
    window_t *w = &wins[node->index];
    int x0 = w->x, y0 = w->y, x1 = w->x + w->w, y1 = w->y + w->h;
    if(x0 < 0) x0 = 0;
    if(y0 < 0) y0 = 0;
    if(x1 > (int)fb.width) x1 = (int)fb.width;
    if(y1 > (int)fb.height) y1 = (int)fb.height;
    node->x0=x0; node->y0=y0; node->x1=x1; node->y1=y1;
    node->span_count = 0;
    if(x0 >= x1 || y0 >= y1) return;

    int edges[2 * MAX_WINDOWS + 2], edge_count = 0;
    edges[edge_count++] = y0; edges[edge_count++] = y1;
    for(int n = 0; n < scene_node_count; n++) {
        scene_node_t *other = &scene_nodes[n];
        if(other == node || other->layer < node->layer ||
           (other->layer == node->layer && other->order_pos <= node->order_pos))
            continue;
        window_t *o = &wins[other->index];
        if(o->x >= x1 || o->x + o->w <= x0 ||
           o->y >= y1 || o->y + o->h <= y0) continue;
        int a = o->y > y0 ? o->y : y0;
        int b = o->y + o->h < y1 ? o->y + o->h : y1;
        if(a > y0 && a < y1) edges[edge_count++] = a;
        if(b > y0 && b < y1) edges[edge_count++] = b;
    }
    for(int i = 1; i < edge_count; i++) {
        int v = edges[i], j = i;
        while(j && edges[j-1] > v) { edges[j] = edges[j-1]; j--; }
        edges[j] = v;
    }
    int unique = 0;
    for(int i = 0; i < edge_count; i++)
        if(!unique || edges[i] != edges[unique-1]) edges[unique++] = edges[i];

    for(int e = 0; e + 1 < unique; e++) {
        int band_y0 = edges[e], band_y1 = edges[e+1];
        if(band_y0 >= band_y1) continue;
        int starts[MAX_WINDOWS], ends[MAX_WINDOWS], count = 0;
        for(int n = 0; n < scene_node_count; n++) {
            scene_node_t *other = &scene_nodes[n];
            if(other == node || other->layer < node->layer ||
               (other->layer == node->layer && other->order_pos <= node->order_pos))
                continue;
            window_t *o = &wins[other->index];
            if(o->y > band_y0 || o->y + o->h < band_y1) continue;
            int a = o->x > x0 ? o->x : x0;
            int b = o->x + o->w < x1 ? o->x + o->w : x1;
            if(a >= b) continue;
            int pos = count;
            while(pos > 0 && starts[pos-1] > a) {
                starts[pos] = starts[pos-1]; ends[pos] = ends[pos-1]; pos--;
            }
            starts[pos] = a; ends[pos] = b; count++;
        }
        int cursor = x0;
        for(int n = 0; n < count; n++) {
            int a = starts[n], b = ends[n];
            if(a < cursor) a = cursor;
            if(b <= cursor) continue;
            if(a > cursor && !scene_add_span(node,cursor,band_y0,a,band_y1)) {
                node->span_count = 0; scene_add_span(node,x0,y0,x1,y1); return;
            }
            if(b > cursor) cursor = b;
            if(cursor >= x1) break;
        }
        if(cursor < x1 && !scene_add_span(node,cursor,band_y0,x1,band_y1)) {
            node->span_count = 0; scene_add_span(node,x0,y0,x1,y1); return;
        }
    }
}

static void scene_rebuild(void) {
    scene_node_count = 0;
    for(int layer = 0; layer < 3; layer++) {
        for(int k = 0; k < nwin; k++) {
            int index = order[k];
            if(index < 0 || index >= MAX_WINDOWS) continue;
            window_t *w = &wins[index];
            if(!shown(w) || compositor_layer(w->role) != layer) continue;
            scene_node_t *node = &scene_nodes[scene_node_count++];
            memset(node, 0, sizeof(*node));
            node->index = index; node->layer = layer; node->order_pos = k;
            node->decorated = decorated(w); node->resizable = resizable(w);
        }
    }
    for(int n = 0; n < scene_node_count; n++)
        scene_build_composition(&scene_nodes[n]);
    if(scene_node_count > scene_node_peak) scene_node_peak = scene_node_count;
    scene_signature_cached = scene_signature();
    scene_cache_valid = 1;
    scene_cache_rebuilds++;
    composition_cache_rebuilds++;
}

static void scene_update(void) {
    uint64_t signature = scene_signature();
    if(!scene_cache_valid || signature != scene_signature_cached)
        scene_rebuild();
    else {
        scene_cache_hits++;
        composition_cache_hits++;
    }
}

static uint64_t blit_cached_composition(scene_node_t *node) {
    window_t *w = &wins[node->index];
    uint64_t visible = 0, original = 0;
    int ox0=node->x0, oy0=node->y0, ox1=node->x1, oy1=node->y1;
    if(raster_clip_enabled) {
        if(ox0 < raster_clip_x0) ox0 = raster_clip_x0;
        if(oy0 < raster_clip_y0) oy0 = raster_clip_y0;
        if(ox1 > raster_clip_x1) ox1 = raster_clip_x1;
        if(oy1 > raster_clip_y1) oy1 = raster_clip_y1;
    }
    if(ox0 < ox1 && oy0 < oy1)
        original = (uint64_t)(ox1-ox0) * (uint64_t)(oy1-oy0);
    for(uint32_t i = 0; i < node->span_count; i++) {
        composition_span_t *span = &node->spans[i];
        int x0 = span->x0, y0 = span->y0, x1 = span->x1, y1 = span->y1;
        if(raster_clip_enabled) {
            if(x0 < raster_clip_x0) x0 = raster_clip_x0;
            if(y0 < raster_clip_y0) y0 = raster_clip_y0;
            if(x1 > raster_clip_x1) x1 = raster_clip_x1;
            if(y1 > raster_clip_y1) y1 = raster_clip_y1;
        }
        if(x0 >= x1 || y0 >= y1) continue;
        visible += (uint64_t)(x1-x0) * (uint64_t)(y1-y0);
        stats.occlusion_spans++;
        blit(w->buf + (size_t)(y0-w->y)*(size_t)w->w + (size_t)(x0-w->x),
             w->w, y1-y0, x0, y0);
    }
    if(visible < original) {
        stats.occlusion_pixels_saved += original-visible;
        stats.occlusion_surfaces++;
    }
    return visible;
}

/* One timing record per visible surface; includes its frame decorations. */
static void compose() {
    last_compose_background_ns = last_compose_surfaces_ns = 0;
    last_compose_overlays_ns = last_compose_present_ns = 0;
    last_compose_slowest_id = 0;
    last_compose_slowest_role = 0;
    last_compose_slowest_title[0] = 0;
    last_compose_slowest_ns = 0;
    last_compose_slowest_surface_ns = 0;
    stats_scene();
    if(renderer_optimized && scenegraph_enabled) scene_update();
    int top = top_window(), popups = 0;
    for(int k = 0; k < nwin; k++)
        if(wins[order[k]].role == GUI_ROLE_POPUP && shown(&wins[order[k]])) popups = 1;
    if(top >= 0 && sizing < 0 && !popups) {
        window_t *t = &wins[top];
        if(t->fullscreen && t->w == (int)fb.width && t->h == (int)fb.height) {
            raster_clip_enabled = 0;
            uint64_t window_start_ns = profile_now_ns();
            uint64_t stage_start_ns = window_start_ns;
            uint64_t surface_start_ns = profile_now_ns();
            uint8_t *save = back; back = screen;
            blit(t->buf, t->w, t->h, 0, 0); draw_pointer(); back = save;
            uint64_t surface_end_ns = profile_now_ns();
            if(surface_end_ns >= surface_start_ns) {
                uint64_t surface_elapsed = surface_end_ns - surface_start_ns;
                t->profile_surface_ns += surface_elapsed;
                if(surface_elapsed < t->profile_surface_min_ns) t->profile_surface_min_ns = surface_elapsed;
                if(surface_elapsed > t->profile_surface_max_ns) t->profile_surface_max_ns = surface_elapsed;
                t->profile_surface_pixels += (uint64_t)fb.width * fb.height;
                t->profile_blit_calls++;
            }
            uint64_t window_end_ns = profile_now_ns();
            if(window_end_ns >= window_start_ns) {
                uint64_t window_elapsed = window_end_ns - window_start_ns;
                t->profile_render_ns += window_elapsed;
                if(window_elapsed < t->profile_render_min_ns) t->profile_render_min_ns = window_elapsed;
                if(window_elapsed > t->profile_render_max_ns) t->profile_render_max_ns = window_elapsed;
                if(window_elapsed > 16000000ULL) t->profile_slow_frames++;
                if(window_elapsed > last_compose_slowest_ns) {
                    last_compose_slowest_ns = window_elapsed;
                    last_compose_slowest_surface_ns = surface_end_ns >= surface_start_ns ?
                        surface_end_ns - surface_start_ns : 0;
                    last_compose_slowest_id = t->id;
                    last_compose_slowest_role = t->role;
                    memcpy(last_compose_slowest_title, t->title, sizeof(last_compose_slowest_title));
                    last_compose_slowest_title[sizeof(last_compose_slowest_title)-1] = 0;
                }
                t->profile_frames++;
            }
            stats.fullscreen_frames++; stats.surface_blits++;
            uint64_t stage_end_ns = profile_now_ns();
            if(stage_end_ns >= stage_start_ns) {
                last_compose_surfaces_ns = stage_end_ns - stage_start_ns;
                stats.surfaces_ns += stage_end_ns - stage_start_ns;
                stats.surfaces_samples++;
                stats.surfaces_ms += (stage_end_ns - stage_start_ns) / 1000000ULL;
            }
            stats.full_redraw_frames++;
            last_compose_partial = 0;
            stats.full_redraw_pixels += (uint64_t)fb.width * fb.height;
            last_compose_pixels = (uint64_t)fb.width * fb.height;
            last_compose_bytes = (uint64_t)fb.pitch * fb.height;
            full_redraw_required = 0;
            partial_damage_valid = 0;
            return;
        }
    }

    int partial = renderer_optimized && !full_redraw_required && partial_damage_valid;
    int x0 = partial ? damage_x0 : 0;
    int y0 = partial ? damage_y0 : 0;
    int x1 = partial ? damage_x1 : (int)fb.width;
    int y1 = partial ? damage_y1 : (int)fb.height;
    uint64_t region_pixels = (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
    uint64_t full_pixels = (uint64_t)fb.width * fb.height;
    size_t row_bytes = partial ? (size_t)(x1 - x0) * fb.bytes_per_pixel : fb.pitch;
    raster_clip_enabled = partial;
    raster_clip_x0=x0; raster_clip_y0=y0; raster_clip_x1=x1; raster_clip_y1=y1;

    uint64_t stage_start_ns = profile_now_ns();
    for(int y=y0; y<y1; y++)
        memcpy(back + (uint64_t)y*fb.pitch + (uint64_t)x0*fb.bytes_per_pixel,
               wallpaper + (uint64_t)y*fb.pitch + (uint64_t)x0*fb.bytes_per_pixel,
               row_bytes);
    uint64_t stage_now_ns = profile_now_ns();
    if(stage_now_ns >= stage_start_ns) {
        last_compose_background_ns = stage_now_ns - stage_start_ns;
        stats.background_ns += stage_now_ns - stage_start_ns;
        stats.background_samples++;
        stats.background_ms += (stage_now_ns - stage_start_ns) / 1000000ULL;
    }
    stage_start_ns = stage_now_ns;
    if(renderer_optimized && scenegraph_enabled) {
        for(int n = 0; n < scene_node_count; n++) {
            scene_node_t *node = &scene_nodes[n];
            int i = node->index;
            window_t *w = &wins[i];
            uint64_t window_start_ns = profile_now_ns();
            if(node->decorated) { draw_frame(i); stats.decorated_windows++; }
            uint64_t surface_start_ns = profile_now_ns();
            uint64_t visible_surface_pixels = blit_cached_composition(node);
            uint64_t surface_end_ns = profile_now_ns();
            stats.surface_blits++;
            if(surface_end_ns >= surface_start_ns) {
                uint64_t surface_elapsed = surface_end_ns - surface_start_ns;
                w->profile_surface_ns += surface_elapsed;
                if(surface_elapsed < w->profile_surface_min_ns) w->profile_surface_min_ns = surface_elapsed;
                if(surface_elapsed > w->profile_surface_max_ns) w->profile_surface_max_ns = surface_elapsed;
                w->profile_surface_pixels += visible_surface_pixels;
                w->profile_blit_calls++;
            }
            if(node->resizable && node->decorated && !w->maximized) {
                int fx,fy,fw,fh; frame_box(w,&fx,&fy,&fw,&fh);
                for(int d=0; d<3; d++) {
                    rect(fx+fw-4-d*4,fy+fh-4,2,2,0x404040);
                    rect(fx+fw-4,fy+fh-4-d*4,2,2,0x404040);
                }
            }
            uint64_t window_end_ns = profile_now_ns();
            if(window_end_ns >= window_start_ns) {
                uint64_t window_elapsed = window_end_ns - window_start_ns;
                w->profile_render_ns += window_elapsed;
                if(window_elapsed < w->profile_render_min_ns) w->profile_render_min_ns = window_elapsed;
                if(window_elapsed > w->profile_render_max_ns) w->profile_render_max_ns = window_elapsed;
                if(window_elapsed > 16000000ULL) w->profile_slow_frames++;
                if(window_elapsed > last_compose_slowest_ns) {
                    last_compose_slowest_ns = window_elapsed;
                    last_compose_slowest_surface_ns = surface_end_ns >= surface_start_ns ?
                        surface_end_ns - surface_start_ns : 0;
                    last_compose_slowest_id = w->id;
                    last_compose_slowest_role = w->role;
                    memcpy(last_compose_slowest_title, w->title, sizeof(last_compose_slowest_title));
                    last_compose_slowest_title[sizeof(last_compose_slowest_title)-1] = 0;
                }
                w->profile_frames++;
            }
        }
    } else {
        static const int layers[] = { GUI_ROLE_WINDOW, GUI_ROLE_PANEL, GUI_ROLE_POPUP };
        for(int l=0; l<3; l++) for(int k=0; k<nwin; k++) {
            int i=order[k]; window_t *w=&wins[i];
            if(w->role != layers[l] || !shown(w)) continue;
            uint64_t window_start_ns = profile_now_ns();
            if(decorated(w)) { draw_frame(i); stats.decorated_windows++; }
            uint64_t surface_start_ns = profile_now_ns();
            blit(w->buf,w->w,w->h,w->x,w->y);
            int vx0 = w->x < x0 ? x0 : w->x, vy0 = w->y < y0 ? y0 : w->y;
            int vx1 = w->x + w->w, vy1 = w->y + w->h;
            if(vx1 > x1) vx1 = x1;
            if(vy1 > y1) vy1 = y1;
            uint64_t visible_surface_pixels = vx1 > vx0 && vy1 > vy0 ?
                (uint64_t)(vx1-vx0) * (uint64_t)(vy1-vy0) : 0;
            uint64_t surface_end_ns = profile_now_ns();
            stats.surface_blits++;
            if(surface_end_ns >= surface_start_ns) {
                uint64_t surface_elapsed = surface_end_ns - surface_start_ns;
                w->profile_surface_ns += surface_elapsed;
                if(surface_elapsed < w->profile_surface_min_ns) w->profile_surface_min_ns = surface_elapsed;
                if(surface_elapsed > w->profile_surface_max_ns) w->profile_surface_max_ns = surface_elapsed;
                w->profile_surface_pixels += visible_surface_pixels;
                w->profile_blit_calls++;
            }
            if(resizable(w) && decorated(w) && !w->maximized) {
                int fx,fy,fw,fh; frame_box(w,&fx,&fy,&fw,&fh);
                for(int d=0; d<3; d++) {
                    rect(fx+fw-4-d*4,fy+fh-4,2,2,0x404040);
                    rect(fx+fw-4,fy+fh-4-d*4,2,2,0x404040);
                }
            }
            uint64_t window_end_ns = profile_now_ns();
            if(window_end_ns >= window_start_ns) {
                uint64_t window_elapsed = window_end_ns - window_start_ns;
                w->profile_render_ns += window_elapsed;
                if(window_elapsed < w->profile_render_min_ns) w->profile_render_min_ns = window_elapsed;
                if(window_elapsed > w->profile_render_max_ns) w->profile_render_max_ns = window_elapsed;
                if(window_elapsed > 16000000ULL) w->profile_slow_frames++;
                if(window_elapsed > last_compose_slowest_ns) {
                    last_compose_slowest_ns = window_elapsed;
                    last_compose_slowest_surface_ns = surface_end_ns >= surface_start_ns ?
                        surface_end_ns - surface_start_ns : 0;
                    last_compose_slowest_id = w->id;
                    last_compose_slowest_role = w->role;
                    memcpy(last_compose_slowest_title, w->title, sizeof(last_compose_slowest_title));
                    last_compose_slowest_title[sizeof(last_compose_slowest_title)-1] = 0;
                }
                w->profile_frames++;
            }
        }
    }
    stage_now_ns = profile_now_ns();
    if(stage_now_ns >= stage_start_ns) {
        last_compose_surfaces_ns = stage_now_ns - stage_start_ns;
        stats.surfaces_ns += stage_now_ns - stage_start_ns;
        stats.surfaces_samples++;
        stats.surfaces_ms += (stage_now_ns - stage_start_ns) / 1000000ULL;
    }
    stage_start_ns = stage_now_ns;
    if(sizing>=0) {
        window_t *w=&wins[sizing];
        outline(w->x-BORDER,w->y-TITLE_H-BORDER,size_w+2*BORDER,size_h+TITLE_H+2*BORDER,0xFFD040);
    }
    draw_pointer();
    stage_now_ns = profile_now_ns();
    if(stage_now_ns >= stage_start_ns) {
        last_compose_overlays_ns = stage_now_ns - stage_start_ns;
        stats.overlays_ns += stage_now_ns - stage_start_ns;
        stats.overlays_samples++;
        stats.overlays_ms += (stage_now_ns - stage_start_ns) / 1000000ULL;
    }
    stage_start_ns = stage_now_ns;
    for(int y=y0; y<y1; y++)
        memcpy(screen + (uint64_t)y*fb.pitch + (uint64_t)x0*fb.bytes_per_pixel,
               back + (uint64_t)y*fb.pitch + (uint64_t)x0*fb.bytes_per_pixel,
               row_bytes);
    stage_now_ns = profile_now_ns();
    if(stage_now_ns >= stage_start_ns) {
        last_compose_present_ns = stage_now_ns - stage_start_ns;
        stats.present_ns += stage_now_ns - stage_start_ns;
        stats.present_samples++;
        stats.present_ms += (stage_now_ns - stage_start_ns) / 1000000ULL;
    }

    raster_clip_enabled = 0;
    last_compose_pixels = region_pixels;
    last_compose_bytes = partial ? row_bytes * (size_t)(y1-y0) : (uint64_t)fb.pitch * fb.height;
    last_compose_partial = partial;
    if(partial) {
        stats.partial_redraw_frames++;
        stats.partial_redraw_pixels += region_pixels;
        stats.partial_saved_pixels += full_pixels - region_pixels;
    } else {
        stats.full_redraw_frames++;
        stats.full_redraw_pixels += region_pixels;
    }
    full_redraw_required = 0;
    partial_damage_valid = 0;
}

/* Input                                                                     */
/* ------------------------------------------------------------------------- */

static keymap_t km;
static uint32_t mods = 0;
static int quit = 0;
static int buttons = 0;

static void key_event(input_event_t *e) {
    mods = keymap_update(&km, e->code, e->value);
    int ctrl_alt = (mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) == (INPUT_MOD_CTRL | INPUT_MOD_ALT);
    if(e->value == 1 && ctrl_alt && e->code == KC_P) {
        profile_sample_rate = profile_sample_rate == 64 ? 16 :
                              profile_sample_rate == 16 ? 1 :
                              profile_sample_rate == 1 ? 256 : 64;
        printf("compositor: profiler sample rate=%u (1=maximum detail)\n",
               profile_sample_rate);
        return;
    }
    if(e->value == 1 && ctrl_alt && e->code == KC_R) {
        renderer_optimized = !renderer_optimized;
        mark_full_dirty();
        printf("compositor: renderer switched to %s\n",
               renderer_optimized ? "optimized" : "baseline");
        return;
    }
    if(e->value == 1 && ctrl_alt && e->code == KC_G) {
        scenegraph_enabled = !scenegraph_enabled;
        scene_cache_valid = 0;
        if(!scenegraph_enabled) scene_node_count = 0;
        mark_full_dirty();
        printf("compositor: scenegraph/cache %s (Ctrl+Alt+G toggles; renderer remains %s)\n",
               scenegraph_enabled ? "enabled" : "disabled",
               renderer_optimized ? "optimized" : "baseline");
        return;
    }
    if(e->value == 1 && ctrl_alt && e->code == KC_BACKSPACE) {
        quit = 1;
        return;
    }
    // Ctrl+Alt+Fn: another VT (seatd sees it too: asking twice does no harm)
    int f = (e->code >= KC_F1 && e->code <= KC_F10) ? e->code - KC_F1 + 1 :
            e->code == KC_F11 ? 11 : e->code == KC_F12 ? 12 : 0;
    if(e->value == 1 && ctrl_alt && f) {
        seat_switch(&seat, f);
        return;
    }
    if(e->value == 1 && (mods & INPUT_MOD_ALT) && e->code == KC_TAB) {
        // The bottom window (minimized ones too) comes to the top: all in turn
        int t = top_window();
        for(int k = 0; k < nwin; k++) {
            int i = order[k];
            if(wins[i].role == GUI_ROLE_WINDOW && i != t) {
                activate(i);
                break;
            }
        }
        return;
    }
    if(e->value == 1 && (mods & INPUT_MOD_ALT) && e->code == KC_F4) {
        if(focus >= 0 && wins[focus].role == GUI_ROLE_POPUP)
            dismiss(focus);
        else if(focus >= 0)
            send_simple(&wins[focus], GUI_CLOSE, 0, 0, 0, 0);
        return;
    }
    if(focus >= 0) {
        gui_msg_t m;
        memset(&m, 0, sizeof(m));
        m.type = GUI_KEY;
        m.code = e->code;
        m.value = e->value;
        m.ch = e->value ? keymap_char(&km, e->code) : 0;
        m.mods = mods;
        send_to(&wins[focus], &m);
    }
}

static void motion() {
    if(drag >= 0) {
        wins[drag].x = cx - drag_dx;
        wins[drag].y = cy - drag_dy;
        return;
    }
    if(sizing >= 0) {
        window_t *w = &wins[sizing];
        size_w = cx - w->x;
        size_h = cy - w->y;
        if(size_w < 64) size_w = 64;
        if(size_h < 32) size_h = 32;
        if(size_w > GUI_MAX_W) size_w = GUI_MAX_W;
        if(size_h > GUI_MAX_H) size_h = GUI_MAX_H;
        return;
    }
    int part;
    int i = grab >= 0 ? grab : window_at(cx, cy, &part);
    if(grab < 0 && part != AT_CONTENT)
        i = -1;
    if(i != hover) {
        if(hover >= 0 && wins[hover].used)
            send_simple(&wins[hover], GUI_ENTER, 0, 0, 0, 0);
        if(i >= 0)
            send_simple(&wins[i], GUI_ENTER, cx - wins[i].x, cy - wins[i].y, 0, 1);
        hover = i;
    }
    if(i >= 0)
        send_simple(&wins[i], GUI_MOTION, cx - wins[i].x, cy - wins[i].y, buttons, 0);
}

static void button_event(input_event_t *e) {
    int bit = e->code == BTN_LEFT ? 1 : e->code == BTN_RIGHT ? 2 : e->code == BTN_MIDDLE ? 4 : 0;
    if(e->value)
        buttons |= bit;
    else
        buttons &= ~bit;
    if(e->value == 0) {
        if(e->code == BTN_LEFT && drag >= 0) {
            announce(drag);         // the window list has positions too
            drag = -1;
            return;
        }
        if(e->code == BTN_LEFT && sizing >= 0) {
            window_t *w = &wins[sizing];
            if(size_w != w->w || size_h != w->h) {
                gui_msg_t m;
                memset(&m, 0, sizeof(m));
                m.type = GUI_RESIZE;
                m.w = size_w;
                m.h = size_h;
                send_to(w, &m);
            }
            sizing = -1;
            mark_full_dirty();
            return;
        }
        if(grab >= 0) {
            send_simple(&wins[grab], GUI_BUTTON, cx - wins[grab].x, cy - wins[grab].y, e->code, 0);
            if(buttons == 0)
                grab = -1;
        }
        return;
    }
    int part;
    int i = grab >= 0 ? grab : window_at(cx, cy, &part);
    if(grab >= 0) {
        part = AT_CONTENT;
    } else {
        // A press outside the open popups closes them; on the contents of a
        // surface they belong to (the menu's button) they stay: its client decides
        for(int k = 0; k < MAX_WINDOWS; k++)
            if(wins[k].used && wins[k].role == GUI_ROLE_POPUP && !wins[k].dismissed &&
               !(i >= 0 && part == AT_CONTENT && related(i, k)))
                dismiss(k);
    }
    if(i < 0) {
        set_focus(-1);
        return;
    }
    window_t *w = &wins[i];
    if(w->role == GUI_ROLE_WINDOW) {
        raise_window(i);
        if(focus < 0 || wins[focus].role != GUI_ROLE_POPUP || root_of(focus) != i)
            set_focus(i);       // (its open menu keeps the keyboard)
    } else if(w->role == GUI_ROLE_POPUP) {
        raise_window(i);
    }   // a panel: no raise, the keyboard stays where it is
    if(e->code == BTN_LEFT && part == AT_TITLE) {
        static uint32_t last_id;
        static unsigned long last_ms;
        unsigned long now = ticks();
        if(last_id == w->id && now - last_ms < DOUBLE_MS && resizable(w)) {
            set_maximized(i, !w->maximized);
            last_id = 0;
        } else if(!w->maximized) {
            drag = i;
            drag_dx = cx - w->x;
            drag_dy = cy - w->y;
            last_id = w->id;
            last_ms = now;
        } else {
            last_id = w->id;
            last_ms = now;
        }
    } else if(e->code == BTN_LEFT && part == AT_GRIP) {
        sizing = i;
        size_w = w->w;
        size_h = w->h;
    } else if(e->code == BTN_LEFT && part == AT_CLOSE) {
        send_simple(w, GUI_CLOSE, 0, 0, 0, 0);
    } else if(e->code == BTN_LEFT && part == AT_MAX) {
        set_maximized(i, !w->maximized);
    } else if(e->code == BTN_LEFT && part == AT_MIN) {
        set_minimized(i, 1);
    } else if(part == AT_CONTENT) {
        grab = i;
        send_simple(w, GUI_BUTTON, cx - w->x, cy - w->y, e->code, 1);
    }
}

static void mouse_events(input_event_t *ev, int n);

// Everything an input channel has; closed once seatd closed its end
static void read_input(mx_handle_t *h, int keyboard) {
    static input_msg_t m;
    int r = 0;
    while(*h != MX_HANDLE_INVALID && (r = input_read(*h, &m)) == 1) {
        if(m.type == INPUT_MSG_INFO) {
            if(!keyboard && m.info.type == INPUT_TYPE_MOUSE) {
                cx = m.info.x < 0 ? 0 : m.info.x >= (int) fb.width ? (int) fb.width - 1 : m.info.x;
                cy = m.info.y < 0 ? 0 : m.info.y >= (int) fb.height ? (int) fb.height - 1 : m.info.y;
                mark_full_dirty();
            }
        } else if(keyboard) {
            for(uint32_t i = 0; i < m.count; i++)
                if(m.ev[i].type == EV_KEY)
                    key_event(&m.ev[i]);
        } else {
            mouse_events(m.ev, (int) m.count);
        }
    }
    if(r < 0)
        seat_input_gone(h);
}

static void mouse_events(input_event_t *ev, int n) {
    int moved = 0;
    for(int i = 0; i < n; i++) {
        input_event_t *e = &ev[i];
        if(e->type == EV_REL && (e->code == REL_X || e->code == REL_Y)) {
            if(e->code == REL_X)
                cx += e->value;
            else
                cy += e->value;
            if(cx < 0) cx = 0;
            if(cy < 0) cy = 0;
            if(cx >= (int) fb.width) cx = fb.width - 1;
            if(cy >= (int) fb.height) cy = fb.height - 1;
            moved = 1;
        } else if(e->type == EV_SYN && moved) {
            motion();
            moved = 0;
            mark_full_dirty();
        } else if(e->type == EV_KEY) {
            if(moved) {
                motion();
                moved = 0;
            }
            button_event(e);
            mark_full_dirty();
        } else if(e->type == EV_REL && e->code == REL_WHEEL) {
            int part;
            int w = window_at(cx, cy, &part);
            if(w >= 0 && part == AT_CONTENT)
                send_simple(&wins[w], GUI_WHEEL, cx - wins[w].x, cy - wins[w].y, 0, e->value);
        }
    }
    if(moved) {
        motion();
        mark_full_dirty();
    }
}

/* ------------------------------------------------------------------------- */
/* Start                                                                     */
/* ------------------------------------------------------------------------- */

/**
 * Starts cmd ("windemo 2"). shell: with a connection of its own, made here
 * (a kernel channel endpoint), which is privileged: panels,
 * the window list (include/lib/gui.h). Nobody else can get such a connection
 */
extern char **environ;

static const char *resolve_program(const char *name, char *out, size_t capacity) {
    if(strchr(name, '/')) return name;
    const char *path = getenv("PATH");
    while(path && *path) {
        const char *end = strchr(path, ':');
        size_t dirlen = end ? (size_t)(end - path) : strlen(path);
        int n = snprintf(out, capacity, "%.*s/%s", (int)dirlen, path, name);
        if(n > 0 && (size_t)n < capacity && access(out, 0) == 0)
            return out;
        if(!end) break;
        path = end + 1;
    }
    return name;
}

/* Spawn with startup handles [registry, GUI channel]. */
static int start_program(char *cmd, int shell) {
    static char copy[MAX_START + 1][128];
    static int used = 0;
    if(used > MAX_START) return -1;
    char *s = copy[used++];
    strncpy(s, cmd, 127);
    s[127] = 0;
    char *argv[16];
    int argc = 0;
    while(*s && argc < 15) {
        while(*s == ' ') *s++ = 0;
        if(!*s) break;
        argv[argc++] = s;
        while(*s && *s != ' ') s++;
    }
    argv[argc] = 0;
    if(argc == 0) return -1;

    int slot = -1;
    int pair[2] = { H_INVALID, H_INVALID };
    if(shell) {
        for(int i = 0; i < MAX_CLIENTS && slot < 0; i++)
            if(!clients[i].active) slot = i;
        if(slot < 0 || h_channel_create(0, pair) < 0)
            return -1;
    }

    mx_handle_t child_registry = MX_HANDLE_INVALID;
    mx_handle_t root = mx_startup_handle(0);
    if(root == MX_HANDLE_INVALID || mx_svc_clone(root, &child_registry) != MX_OK) {
        if(shell) { h_close(pair[0]); h_close(pair[1]); }
        return -1;
    }
    int32_t child_handles[2] = { child_registry, pair[1] };
    uint32_t nhandles = shell ? 2 : 1;
    char resolved[256];
    const char *exec_path = resolve_program(argv[0], resolved, sizeof(resolved));
    int process = h_process_spawn(exec_path, argv, environ, child_handles, nhandles, H_SPAWN_NEW_PGROUP);
    if(process < 0) {
        h_close(child_registry);
        if(shell) { h_close(pair[0]); h_close(pair[1]); }
        return -1;
    }
    h_close(process);
    if(shell) {
        clients[slot].active = 1;
        clients[slot].h = pair[0];
        clients[slot].trusted = 1;
        clients[slot].watch = 0;
    }
    return 0;
}

// Wait set cookies besides the client numbers
#define W_SERVICE   (-5)
#define W_KBD       (-2)
#define W_MOUSE     (-3)
#define W_SEAT      (-4)

int main(int argc, char **argv) {
    int seconds = 0;
    char *wallpaper_path = NULL;
    char *shell = "shell";
    char *programs[MAX_START];
    int nprog = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
            const char *mode = argv[++i];
            if(strcmp(mode, "baseline") == 0) renderer_optimized = 0;
            else if(strcmp(mode, "optimized") == 0) renderer_optimized = 1;
            else {
                printf("compositor: invalid renderer mode: %s\n", mode);
                return 2;
            }
        } else if(strcmp(argv[i], "-g") == 0 && i + 1 < argc) {
            const char *mode = argv[++i];
            if(strcmp(mode, "on") == 0) scenegraph_enabled = 1;
            else if(strcmp(mode, "off") == 0) scenegraph_enabled = 0;
            else { printf("compositor: invalid scenegraph mode: %s\n", mode); return 2; }
        } else if(strcmp(argv[i], "-t") == 0 && i + 1 < argc)
            seconds = atoi(argv[++i]);
        else if(strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            int rate = atoi(argv[++i]);
            if(rate < 1 || rate > 4096) {
                printf("compositor: profile sample rate must be 1..4096\n");
                return 2;
            }
            profile_sample_rate = (uint32_t)rate;
        }
        else if(strcmp(argv[i], "-w") == 0 && i + 1 < argc)
            wallpaper_path = argv[++i];
        else if(strcmp(argv[i], "-s") == 0 && i + 1 < argc)
            shell = argv[++i];
        else if(nprog < MAX_START)
            programs[nprog++] = argv[i];
    }
    // The screen and the input devices: from seatd, shown at once
    if(seat_open(&seat, 0, 1) < 0) {
        printf("compositor: no seat: %s\n", strerror(errno));
        return 1;
    }
    seat_event_t se;
    while(1) {
        int r = seat_dispatch(&seat, &se);
        if(r < 0) {
            printf("compositor: seatd went away\n");
            return 1;
        }
        if(r == 1 && se.type == SEAT_EV_ENABLE)
            break;
        if(r == 1 && se.type == SEAT_EV_DISABLE)
            seat_ack_disable(&seat);
        if(r == 0 && seat_poll(&seat, -1) < 0) {
            printf("compositor: seatd went away\n");
            return 1;
        }
    }
    enabled = 1;
    printf("compositor: renderer=%s (Ctrl+Alt+R toggles)\n",
           renderer_optimized ? "optimized" : "baseline");
    if(seat.fb < 0 || ioctl(seat.fb, FBIOGET_INFO, &fb) < 0) {
        printf("compositor: /dev/fb: %s\n", strerror(errno));
        return 1;
    }
    wa_w = fb.width;
    wa_h = fb.height;
    fast32 = fb.bytes_per_pixel == 4 && fb.red_pos == 16 && fb.green_pos == 8 && fb.blue_pos == 0 &&
             fb.red_size == 8 && fb.green_size == 8 && fb.blue_size == 8;
    screen = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_SHARED, seat.fb, 0);
    back = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    wallpaper = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if(screen == MAP_FAILED || back == MAP_FAILED || wallpaper == MAP_FAILED) {
        printf("compositor: mmap: %s\n", strerror(errno));
        return 1;
    }
    title_pixels = malloc((size_t)fb.width * TITLE_H * sizeof(uint32_t));
    if(title_pixels)
        gui_canvas_init(&title_canvas, title_pixels, (int)fb.width, TITLE_H,
                        (int)fb.width);
    if(seat.kbd == MX_HANDLE_INVALID && seat.mouse == MX_HANDLE_INVALID) {
        printf("compositor: no input devices\n");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    // The mouse's INFO (it comes with the first events) moves it to the kernel's pointer
    cx = fb.width / 2;
    cy = fb.height / 2;
    for(int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].active = 0;
        clients[i].h = MX_HANDLE_INVALID;
        clients[i].trusted = clients[i].watch = 0;
    }
    mx_handle_t root = mx_startup_handle(0);
    if(root == MX_HANDLE_INVALID || mx_svc_register(root, GUI_SERVICE_NAME, &gui_service) != MX_OK) {
        printf("compositor: cannot register GUI service\n");
        return 1;
    }
    load_wallpaper(wallpaper_path, argv[0]);
    if(renderer_optimized)
        warm_framebuffers();
    else
        printf("compositor: framebuffer warmup skipped renderer=baseline\n");
    if(strcmp(shell, "none") != 0)
        start_program(shell, 1);
    for(int i = 0; i < nprog; i++)
        start_program(programs[i], 0);

    unsigned long start = ticks();
    unsigned long end = seconds > 0 ? start + seconds * 1000UL : 0, last = 0;
    stats.started_ms = stats.last_report_ms = start;
    int frames = 0;
    while(!quit && (end == 0 || ticks() < end)) {
        // seatd: shown again (new input descriptors) or left (stop drawing)
        int sr;
        while((sr = seat_dispatch(&seat, &se)) == 1) {
            if(se.type == SEAT_EV_ENABLE) {
                memset(&km, 0, sizeof(km));
                mods = 0;
                enabled = 1;
                mark_full_dirty();
            } else {
                enabled = 0;
                seat_ack_disable(&seat);
            }
        }
        if(sr < 0)
            break;
        // Level-triggered: what is ready now (an input channel seatd took away
        // is PEER_CLOSED: closed, the next ENABLE brings new ones)
        mx_waitset_t ws;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, gui_service, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_SERVICE);
        if(enabled && seat.kbd != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat.kbd, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_KBD);
        if(enabled && seat.mouse != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat.mouse, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_MOUSE);
        if(seat_handle(&seat) != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat_handle(&seat), MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_SEAT);
        for(int i = 0; i < MAX_CLIENTS; i++)
            if(clients[i].active)
                mx_waitset_add(&ws, clients[i].h, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) i);
        // At most a frame every 16 ms
        unsigned long now = ticks();
        int frame_wait = dirty && enabled;
        int timeout = frame_wait ? (now - last >= 16 ? 0 : (int) (16 - (now - last))) : 500;
        /* Retry back-pressured frame notifications promptly even without
         * another damage event; the client may have drained its channel. */
        if(frame_notifications_pending() && timeout > 4)
            timeout = 4;
        if(seat.pending)
            timeout = 0;
        mx_wait_result_t res[4 + MAX_CLIENTS];
        uint32_t nres = 0;
        uint64_t wait_start_ns = profile_now_ns();
        mx_status_t ws_st = mx_waitset_wait(&ws, MX_MSEC(timeout), res, 4 + MAX_CLIENTS, &nres);
        uint64_t wait_end_ns = profile_now_ns();
        last_wait_ns = wait_end_ns >= wait_start_ns ? wait_end_ns - wait_start_ns : 0;
        stats.wait_ns_total += last_wait_ns;
        if(last_wait_ns > stats.wait_ns_max) stats.wait_ns_max = last_wait_ns;
        stats.wait_samples++;
        if(ws_st == MX_OK) stats.wait_ready_wakes++;
        else if(ws_st == MX_ERR_TIMED_OUT) stats.wait_timeout_wakes++;
        if(frame_wait) {
            uint64_t requested_ns = (uint64_t)timeout * 1000000ULL;
            uint64_t overshoot_ns = last_wait_ns > requested_ns ? last_wait_ns - requested_ns : 0;
            stats.wait_frame_ns_total += last_wait_ns;
            stats.wait_frame_timeout_ns_total += requested_ns;
            stats.wait_frame_overshoot_ns_total += overshoot_ns;
            if(last_wait_ns > stats.wait_frame_ns_max) stats.wait_frame_ns_max = last_wait_ns;
            if(overshoot_ns > stats.wait_frame_overshoot_max) stats.wait_frame_overshoot_max = overshoot_ns;
            stats.wait_frame_samples++;
        } else {
            stats.wait_idle_ns_total += last_wait_ns;
            if(last_wait_ns > stats.wait_idle_ns_max) stats.wait_idle_ns_max = last_wait_ns;
            stats.wait_idle_samples++;
        }
        if(ws_st != MX_OK && ws_st != MX_ERR_TIMED_OUT && ws_st != MX_ERR_INTERRUPTED &&
           ws_st != MX_ERR_CANCELED)
            break;
        for(uint32_t k = 0; k < nres; k++) {
            int who = (int) (int64_t) res[k].cookie;
            if(who == W_SERVICE) {
                for(;;) {
                    mx_handle_t channel = MX_HANDLE_INVALID;
                    mx_status_t st = mx_svc_accept(gui_service, MX_MSEC(0), &channel);
                    if(st == MX_ERR_TIMED_OUT)
                        break;
                    if(st != MX_OK) {
                        quit = 1;
                        break;
                    }
                    int slot = -1;
                    for(int i = 0; i < MAX_CLIENTS && slot < 0; i++)
                        if(!clients[i].active) slot = i;
                    if(slot < 0) {
                        mx_handle_close(channel);
                        continue;
                    }
                    clients[slot].active = 1;
                    clients[slot].h = channel;
                    clients[slot].trusted = 0;
                    clients[slot].watch = 0;
                }
                continue;
            } else if(who == W_SEAT) {
                continue;       // read at the top of the loop
            } else if(who == W_KBD) {
                read_input(&seat.kbd, 1);
            } else if(who == W_MOUSE) {
                read_input(&seat.mouse, 0);
            } else if(clients[who].active && client_request(who) < 0) {
                int c = who;
                if(drag >= 0 && wins[drag].client == c) drag = -1;
                if(sizing >= 0 && wins[sizing].client == c) sizing = -1;
                if(grab >= 0 && wins[grab].client == c) grab = -1;
                if(hover >= 0 && wins[hover].client == c) hover = -1;
                drop_client(c);
            }
        }
        // Programs we started that ended
        int status;
        while(waitpid(-1, &status, WNOHANG) > 0)
            ;
        now = ticks();
        if(dirty && enabled && now - last >= 16) {
            uint64_t render_start_ns = profile_now_ns();
            uint64_t precompose_ns = render_start_ns >= wait_end_ns ? render_start_ns - wait_end_ns : 0;
            stats.precompose_ns_total += precompose_ns;
            if(precompose_ns > stats.precompose_ns_max) stats.precompose_ns_max = precompose_ns;
            stats.precompose_samples++;
            uint64_t render_start = ticks();
            compose();
            uint64_t render_end_ns = profile_now_ns();
            uint64_t render_elapsed_ns = render_end_ns >= render_start_ns ?
                                         render_end_ns - render_start_ns : 0;
            if(render_end_ns >= render_start_ns) {
                if(last_compose_partial) stats.partial_redraw_ns += render_elapsed_ns;
                else stats.full_redraw_ns += render_elapsed_ns;
            }
            uint64_t rendered_ns = profile_now_ns();
            uint64_t rendered = ticks();
            uint64_t render_time = rendered >= render_start ? rendered - render_start : 0;
            uint64_t interval = stats.last_frame_ms && rendered >= stats.last_frame_ms ?
                                rendered - stats.last_frame_ms : 0;
            /* A slow compose (>33 ms) or a stalled frame interval (>50 ms). */
            if(render_elapsed_ns > 33000000ULL || (interval && interval > 50000000ULL)) {
                const char *cause = render_elapsed_ns > 33000000ULL ? "compose" : "frame_gap";
                printf("compositor: frame outlier cause=%s render_ns=%llu interval_ms=%llu "
                       "slowest_window_id=%u role=%d title=%.24s window_ns=%llu surface_ns=%llu "
                       "wait_ns=%llu bg_ns=%llu surfaces_ns=%llu overlays_ns=%llu present_ns=%llu\n",
                       cause, (unsigned long long)render_elapsed_ns,
                       (unsigned long long)interval,
                       last_compose_slowest_id, last_compose_slowest_role,
                       last_compose_slowest_title,
                       (unsigned long long)last_compose_slowest_ns,
                       (unsigned long long)last_compose_slowest_surface_ns,
                       (unsigned long long)last_wait_ns,
                       (unsigned long long)last_compose_background_ns,
                       (unsigned long long)last_compose_surfaces_ns,
                       (unsigned long long)last_compose_overlays_ns,
                       (unsigned long long)last_compose_present_ns);
            }
            stats.render_ns_total += render_elapsed_ns;
            if(stats.frames == 0 || render_elapsed_ns < stats.render_ns_min)
                stats.render_ns_min = render_elapsed_ns;
            if(render_elapsed_ns > stats.render_ns_max)
                stats.render_ns_max = render_elapsed_ns;
            if(stats.frames && last_frame_ns && rendered_ns >= last_frame_ns) {
                uint64_t interval_ns = rendered_ns - last_frame_ns;
                stats.interval_ns_total += interval_ns;
                if(stats.frames == 1 || interval_ns < stats.interval_ns_min)
                    stats.interval_ns_min = interval_ns;
                if(interval_ns > stats.interval_ns_max)
                    stats.interval_ns_max = interval_ns;
                interval_ns_samples[interval_sample_next] = interval_ns;
                interval_sample_next = (interval_sample_next + 1) % PROFILE_WINDOW;
                if(interval_sample_count < PROFILE_WINDOW) interval_sample_count++;
            }
            render_ns_samples[timing_sample_next] = render_elapsed_ns;
            timing_sample_next = (timing_sample_next + 1) % PROFILE_WINDOW;
            if(timing_sample_count < PROFILE_WINDOW) timing_sample_count++;
            stats.frames++;
            stats.render_ms += render_time;
            if(render_time <= 1) stats.frame_le_1ms++;
            else if(render_time <= 4) stats.frame_le_4ms++;
            else if(render_time <= 8) stats.frame_le_8ms++;
            else if(render_time <= 16) stats.frame_le_16ms++;
            else if(render_time <= 33) stats.frame_le_33ms++;
            else stats.frame_gt_33ms++;
            if(stats.frames == 1 || render_time < stats.render_min_ms) stats.render_min_ms = render_time;
            if(render_time > stats.render_max_ms) stats.render_max_ms = render_time;
            if(stats.last_frame_ms) {
                stats.frame_interval_ms += interval;
                if(stats.frames == 2 || interval < stats.frame_min_ms) stats.frame_min_ms = interval;
                if(interval > stats.frame_max_ms) stats.frame_max_ms = interval;
            }
            stats.last_frame_ms = rendered;
            last_frame_ns = rendered_ns;
            if(last_compose_pixels > stats.max_compose_pixels)
                stats.max_compose_pixels = last_compose_pixels;
            stats.pixels_composed += last_compose_pixels;
            stats.bytes_written += last_compose_bytes;
            frames++;
            last = rendered;
            dirty = 0;
        }
        /* Also runs on idle iterations to retry any notification that could
         * not be queued immediately after the previous composition. */
        flush_frame_notifications();
        now = ticks();
        if(now - stats.last_report_ms >= 5000 && stats.frames) {
            stats_report("periodic", now);
            report_window_profiles();
            stats.last_report_ms = now;
        }
    }

    stats_report("final", ticks());
    report_window_profiles();
    for(int i = 0; i < MAX_CLIENTS; i++)
        if(clients[i].active)
            drop_client(i);
    // Give the started programs a moment to see the end
    for(int i = 0; i < 50; i++) {
        int status;
        if(waitpid(-1, &status, WNOHANG) < 0)
            break;
        msleep(10);
    }
    munmap(back, fb.size);
    munmap(wallpaper, fb.size);
    munmap(screen, fb.size);
    seat_close(&seat);      // seatd shows the consoles again
    printf("compositor: %d frames\n", frames);
    return 0;
}
