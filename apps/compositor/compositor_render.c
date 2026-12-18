/* Compositor framebuffer renderer and drawing primitives. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fb.h>
#include <font8x8.h>
#include <gui_draw.h>
#include <gui_pixels.h>
#include <gui_text.h>
#include "compositor_internal.h"

void rect(int x, int y, int w, int h, uint32_t rgb) {
    int sample = ((stats.rect_attempts++ % compositor_profile_sample_rate_value) == 0);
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
    uint32_t v = gui_fb_pack(&fb, rgb);
    for(int j = 0; j < h; j++) {
        uint8_t *line = back + (uint64_t) (y + j) * fb.pitch + (uint64_t) x * fb.bytes_per_pixel;
        gui_fb_fill(&fb, line, w, v);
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

static void text(int x, int y, const char *s, uint32_t rgb,
                 uint32_t background, int max_x) {
    if(max_x <= x || (raster_clip_enabled &&
       (max_x <= raster_clip_x0 || x >= raster_clip_x1 ||
        y - 4 >= raster_clip_y1 || y - 4 + TITLE_H <= raster_clip_y0)))
        return;
    int sample = ((stats.text_attempts++ % compositor_profile_sample_rate_value) == 0);
    uint64_t text_start_ns = sample ? profile_now_ns() : 0;
    uint64_t system_start_ns = 0, system_end_ns = 0;
    if(sample) for(const char *p = s; *p; p++) stats.text_chars++;
    if(title_pixels && max_x > x && gui_system_font_available()) {
        int title_y = y - 4;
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
        if(x1 <= x0 || row1 <= row0) return;
        gui_canvas_fill(&title_canvas, x0, row0, x1 - x0, row1 - row0, background);
        if(gui_canvas_clip_push(&title_canvas, x0, row0, x1 - x0, row1 - row0) < 0)
            goto bitmap_fallback;
        system_start_ns = sample ? profile_now_ns() : 0;
        int pen = gui_system_font_draw(&title_canvas, x, TITLE_H - 6,
                                       s, rgb, 16);
        system_end_ns = sample ? profile_now_ns() : 0;
        gui_canvas_clip_pop(&title_canvas);
        if(pen < 0)
            goto bitmap_fallback;
        for(int row = row0; row < row1; row++) {
            uint8_t *dst = back + (uint64_t)(title_y + row) * fb.pitch;
            gui_fb_copy(&fb, fast32, dst + (size_t)x0 * fb.bytes_per_pixel,
                        title_pixels + (size_t)row * fb.width + x0, x1 - x0);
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

static void blit(uint32_t *src, int sw, int sh, int stride, int x, int y) {
    int sample = ((stats.blit_attempts++ % compositor_profile_sample_rate_value) == 0);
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
        uint32_t *s = src + (size_t)j * stride + x0;
        if(!fast32) stats.color_pack_calls += x1 - x0;
        gui_fb_copy(&fb, fast32, dst, s, x1 - x0);
    }
    if(sample) {
        uint64_t sample_end = profile_now_ns();
        stats.blit_draw_samples++;
        if(sample_end >= sample_clip_end)
            stats.blit_draw_ns += sample_end - sample_clip_end;
    }
}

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
    compositor_window_frame_box(w, &fx, &fy, &fw, &fh);
    int active = focus >= 0 && root_of(focus) == i;
    rect(fx + SHADOW_OFFSET, fy + SHADOW_OFFSET, fw, fh, 0x101418);                         // shadow
    rect(fx, fy, fw, fh, active ? 0xE8E8E8 : 0x707070);             // frame
    rect(w->x, w->y - TITLE_H, w->w, TITLE_H, active ? 0x3060A0 : 0x484848);
    text(w->x + 6, w->y - TITLE_H + 4, w->title,
         active ? 0xFFFFFF : 0xB0B0B0,
         active ? 0x3060A0 : 0x484848,
         compositor_window_box_x(w, compositor_window_boxes(w) - 1) - 3);
    int by = w->y - TITLE_H + 3;
    for(int n = 0; n < compositor_window_boxes(w); n++) {
        int bx = compositor_window_box_x(w, n);
        if(bx < w->x)
            break;
        if(n == 0) {
            rect(bx, by, CLOSE_W, CLOSE_W, active ? 0xC04040 : 0x606060);
            for(int d = 4; d < CLOSE_W - 4; d++) {      // an X
                rect(bx + d, by + d, 2, 2, 0xFFFFFF);
                rect(bx + CLOSE_W - 2 - d, by + d, 2, 2, 0xFFFFFF);
            }
        } else if(n == 1 && compositor_window_resizable(w)) {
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

static uint64_t blit_cached_composition(const compositor_scene_node_t *node) {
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
        const compositor_composition_span_t *span = &node->spans[i];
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
             x1-x0, y1-y0, w->w, x0, y0);
    }
    if(visible < original) {
        stats.occlusion_pixels_saved += original-visible;
        stats.occlusion_surfaces++;
    }
    return visible;
}

static int window_intersects(const window_t *w, gui_rect_t r) {
    int x, y, width, height;
    compositor_window_frame_box(w, &x, &y, &width, &height);
    if(compositor_window_decorated(w)) {
        width += SHADOW_OFFSET;
        height += SHADOW_OFFSET;
    }
    return x < r.x + r.w && y < r.y + r.h &&
           (int64_t)x + width > r.x && (int64_t)y + height > r.y;
}

static void compose_region(gui_rect_t r, int partial) {
    int x0 = r.x, y0 = r.y, x1 = x0 + r.w, y1 = y0 + r.h;
    size_t row_bytes = partial ? (size_t)(x1 - x0) * fb.bytes_per_pixel : fb.pitch;
    raster_clip_enabled = partial;
    raster_clip_x0=x0; raster_clip_y0=y0; raster_clip_x1=x1; raster_clip_y1=y1;

    uint64_t stage_start_ns = profile_now_ns();
    for(int y=y0; y<y1; y++)
        memset(back + (uint64_t)y*fb.pitch + (uint64_t)x0*fb.bytes_per_pixel, 0,
               row_bytes);
    uint64_t stage_now_ns = profile_now_ns();
    if(stage_now_ns >= stage_start_ns) {
        last_compose_background_ns += stage_now_ns - stage_start_ns;
        stats.background_ns += stage_now_ns - stage_start_ns;
        stats.background_samples++;
        stats.background_ms += (stage_now_ns - stage_start_ns) / 1000000ULL;
    }
    stage_start_ns = stage_now_ns;
    if(renderer_optimized && scenegraph_enabled) {
        int scene_node_count = 0;
        const compositor_scene_node_t *scene_nodes = compositor_scene_cache_nodes(&scene_node_count);
        for(int n = 0; n < scene_node_count; n++) {
            const compositor_scene_node_t *node = &scene_nodes[n];
            int i = node->index;
            window_t *w = &wins[i];
            if(partial && !window_intersects(w, r)) continue;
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
                int fx,fy,fw,fh; compositor_window_frame_box(w,&fx,&fy,&fw,&fh);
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
        for(int layer = 0; layer < LAYER_COUNT; layer++) for(int k=0; k<nwin; k++) {
            int i=order[k]; window_t *w=&wins[i];
            if(compositor_layer(w->role) != layer || !shown(w)) continue;
            if(partial && !window_intersects(w, r)) continue;
            uint64_t window_start_ns = profile_now_ns();
            if(compositor_window_decorated(w)) { draw_frame(i); stats.decorated_windows++; }
            uint64_t surface_start_ns = profile_now_ns();
            blit(w->buf,w->w,w->h,w->w,w->x,w->y);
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
            if(compositor_window_resizable(w) && compositor_window_decorated(w) && !w->maximized) {
                int fx,fy,fw,fh; compositor_window_frame_box(w,&fx,&fy,&fw,&fh);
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
        last_compose_surfaces_ns += stage_now_ns - stage_start_ns;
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
        last_compose_overlays_ns += stage_now_ns - stage_start_ns;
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
        last_compose_present_ns += stage_now_ns - stage_start_ns;
        stats.present_ns += stage_now_ns - stage_start_ns;
        stats.present_samples++;
        stats.present_ms += (stage_now_ns - stage_start_ns) / 1000000ULL;
    }

    raster_clip_enabled = 0;
}

void compositor_render_compose() {
    last_compose_background_ns = last_compose_surfaces_ns = 0;
    last_compose_overlays_ns = last_compose_present_ns = 0;
    last_compose_slowest_id = 0;
    last_compose_slowest_role = 0;
    last_compose_slowest_title[0] = 0;
    last_compose_slowest_ns = 0;
    last_compose_slowest_surface_ns = 0;
    compositor_profile_scene(wins, order, nwin, (int)fb.width, (int)fb.height, fullscreen_on_top());
    if(renderer_optimized && scenegraph_enabled) scene_update();
    int top = top_window(), popups = 0;
    for(int k = 0; k < nwin; k++)
        if(wins[order[k]].role == GUI_ROLE_POPUP && shown(&wins[order[k]])) popups = 1;
    if(top >= 0 && sizing < 0 && !popups &&
       (!renderer_optimized || compositor_damage_requires_full())) {
        window_t *t = &wins[top];
        if(t->fullscreen && t->w == (int)fb.width && t->h == (int)fb.height) {
            raster_clip_enabled = 0;
            uint64_t window_start_ns = profile_now_ns();
            uint64_t stage_start_ns = window_start_ns;
            uint64_t surface_start_ns = profile_now_ns();
            uint8_t *save = back; back = screen;
            blit(t->buf, t->w, t->h, t->w, 0, 0); draw_pointer(); back = save;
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
            compositor_damage_complete();
            return;
        }
    }

    const gui_rect_t *regions;
    int count = compositor_damage_regions(&regions);
    int partial = renderer_optimized && count > 0;
    uint64_t full_pixels = (uint64_t)fb.width * fb.height;
    uint64_t region_pixels = 0;
    if(partial) {
        for(int n = 0; n < count; n++) {
            compose_region(regions[n], 1);
            region_pixels += (uint64_t)regions[n].w * regions[n].h;
        }
    } else {
        compose_region((gui_rect_t){0, 0, fb.width, fb.height}, 0);
        region_pixels = full_pixels;
    }
    last_compose_pixels = region_pixels;
    last_compose_bytes = partial ? region_pixels * fb.bytes_per_pixel : (uint64_t)fb.pitch * fb.height;
    last_compose_partial = partial;
    if(partial) {
        stats.partial_redraw_frames++;
        stats.partial_redraw_pixels += region_pixels;
        stats.partial_saved_pixels += full_pixels - region_pixels;
    } else {
        stats.full_redraw_frames++;
        stats.full_redraw_pixels += region_pixels;
    }
    compositor_damage_complete();
}
