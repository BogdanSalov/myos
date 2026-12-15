/*
 * compositor_profile.c: shared high-resolution profiling clock.
 */

#include <stdint.h>
#include <stdio.h>
#include <lib/time.h>

#include "compositor_internal.h"

uint64_t profile_now_ns(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC_RAW, &ts) < 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Percentile over the bounded compositor profiling sample window. */
uint64_t timing_percentile(const uint64_t *samples, uint32_t count, uint32_t percentile) {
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


/* All compositor telemetry state is owned by this module. */
compositor_stats_t stats;
static uint64_t render_ns_samples[PROFILE_WINDOW], interval_ns_samples[PROFILE_WINDOW];
static uint32_t timing_sample_count, timing_sample_next;
static uint32_t interval_sample_count, interval_sample_next;
static uint32_t profile_sample_rate = 64;
static uint64_t last_frame_ns;

uint32_t compositor_profile_sample_rate(void) {
    return profile_sample_rate;
}

void compositor_profile_set_sample_rate(uint32_t rate) {
    if(rate >= 1 && rate <= 4096)
        profile_sample_rate = rate;
}

void compositor_profile_record_frame(uint64_t rendered_ns, uint64_t render_elapsed_ns) {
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
    last_frame_ns = rendered_ns;
}

void compositor_profile_scene(const window_t *windows, const int *order, int nwin,
                              int screen_width, int screen_height, int fullscreen_on_top) {
    for(int k = 0; k < nwin; k++) {
        const window_t *w = &windows[order[k]];
        if(!w->used || w->minimized || w->dismissed ||
           (w->role == GUI_ROLE_PANEL && fullscreen_on_top)) continue;
        if(w->role == GUI_ROLE_WINDOW) stats.shown_windows_total++;
        else if(w->role == GUI_ROLE_PANEL) stats.panels_total++;
        else if(w->role == GUI_ROLE_POPUP) stats.popups_total++;
        if(w->w <= 0 || w->h <= 0) continue;
        stats.surface_pixels_total += (uint64_t)w->w * (uint64_t)w->h;
        int64_t x0 = w->x < 0 ? 0 : w->x, y0 = w->y < 0 ? 0 : w->y;
        int64_t x1 = (int64_t)w->x + w->w, y1 = (int64_t)w->y + w->h;
        if(x1 > screen_width) x1 = screen_width;
        if(y1 > screen_height) y1 = screen_height;
        if(x1 > x0 && y1 > y0)
            stats.surface_pixels_clipped += (uint64_t)(x1-x0) * (uint64_t)(y1-y0);
    }
}

void compositor_profile_report_window(const window_t *w) {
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

void compositor_profile_report_windows(const window_t *windows, int count) {
    for(int i = 0; i < count; i++)
        compositor_profile_report_window(&windows[i]);
}

void compositor_profile_report(const char *tag, uint64_t now, int screen_width, int screen_height,
                               int renderer_optimized, int scenegraph_enabled) {
    uint64_t elapsed = stats.started_ms && now >= stats.started_ms ? now - stats.started_ms : 0;
    uint64_t fps_x100 = elapsed ? stats.frames * 100000ULL / elapsed : 0;
    uint64_t full_frame_pixels = (uint64_t)screen_width * screen_height;
    uint64_t coverage_x100 = stats.frames && full_frame_pixels ?
        stats.pixels_composed * 10000ULL / (stats.frames * full_frame_pixels) : 0;
    uint64_t render_p50 = timing_percentile(render_ns_samples, timing_sample_count, 50);
    uint64_t render_p95 = timing_percentile(render_ns_samples, timing_sample_count, 95);
    uint64_t render_p99 = timing_percentile(render_ns_samples, timing_sample_count, 99);
    uint64_t interval_p50 = timing_percentile(interval_ns_samples, interval_sample_count, 50);
    uint64_t interval_p95 = timing_percentile(interval_ns_samples, interval_sample_count, 95);
    uint64_t interval_p99 = timing_percentile(interval_ns_samples, interval_sample_count, 99);

    uint64_t elapsed = stats.started_ms && now >= stats.started_ms ? now - stats.started_ms : 0;
    uint64_t fps_x100 = elapsed ? stats.frames * 100000ULL / elapsed : 0;
    uint64_t full_frame_pixels = (uint64_t)screen_width * screen_height;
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
           (unsigned long long)compositor_profile_sample_rate(), (unsigned long long)coverage_x100,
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
    compositor_scene_cache_stats_t scene_stats;
    compositor_scene_cache_get_stats(&scene_stats);
    printf("compositor: profile scenegraph nodes=%d rebuilds=%llu cache_hits=%llu composition_rebuilds=%llu composition_cache_hits=%llu enabled=%d\n",
           scene_stats.node_count, (unsigned long long)scene_stats.scene_rebuilds,
           (unsigned long long)scene_stats.scene_hits, (unsigned long long)scene_stats.composition_rebuilds,
           (unsigned long long)scene_stats.composition_hits, renderer_optimized && scenegraph_enabled);
    printf("compositor: profile scenegraph_state enabled=%d current_nodes=%d peak_nodes=%d\n",
           renderer_optimized && scenegraph_enabled, scene_stats.node_count, scene_stats.node_peak);
    printf("compositor: renderer_features partial=%d occlusion=%d scenegraph=%d composition_cache=%d framebuffer_warmup=%d\n",
           renderer_optimized, renderer_optimized && scenegraph_enabled,
           renderer_optimized && scenegraph_enabled, renderer_optimized && scenegraph_enabled,
           renderer_optimized);
}
