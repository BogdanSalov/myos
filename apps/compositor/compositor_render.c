/* Compositor framebuffer renderer and drawing primitives. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fb.h>
#include <gui_draw.h>
#include <gui_pixels.h>
#include <gui_text.h>
#include "compositor_internal.h"

void rect(int x, int y, int w, int h, uint32_t rgb) {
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
    if(w <= 0 || h <= 0)
        return;
    uint32_t v = gui_fb_pack(&fb, rgb);
    for(int j = 0; j < h; j++) {
        uint8_t *line = back + (uint64_t) (y + j) * fb.pitch + (uint64_t) x * fb.bytes_per_pixel;
        gui_fb_fill(&fb, line, w, v);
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
            return;
        int pen = gui_system_font_draw(&title_canvas, x, TITLE_H - 6,
                                       s, rgb, 16);
        gui_canvas_clip_pop(&title_canvas);
        if(pen < 0)
            return;
        for(int row = row0; row < row1; row++) {
            uint8_t *dst = back + (uint64_t)(title_y + row) * fb.pitch;
            gui_fb_copy(&fb, fast32, dst + (size_t)x0 * fb.bytes_per_pixel,
                        title_pixels + (size_t)row * fb.width + x0, x1 - x0);
        }
        return;
    }
}

static void blit(uint32_t *src, int sw, int sh, int stride, int x, int y) {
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
    if(x0 >= x1 || y0 >= y1)
        return;
    for(int j = y0; j < y1; j++) {
        uint8_t *dst = back + (uint64_t) (y + j) * fb.pitch + (uint64_t) (x + x0) * fb.bytes_per_pixel;
        uint32_t *s = src + (size_t)j * stride + x0;
        gui_fb_copy(&fb, fast32, dst, s, x1 - x0);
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

static void blit_cached_composition(const compositor_scene_node_t *node) {
    window_t *w = &wins[node->index];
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
        blit(w->buf + (size_t)(y0-w->y)*(size_t)w->w + (size_t)(x0-w->x),
             x1-x0, y1-y0, w->w, x0, y0);
    }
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

    for(int y=y0; y<y1; y++)
        memset(back + (uint64_t)y*fb.pitch + (uint64_t)x0*fb.bytes_per_pixel, 0,
               row_bytes);
    if(renderer_optimized && scenegraph_enabled) {
        int scene_node_count = 0;
        const compositor_scene_node_t *scene_nodes = compositor_scene_cache_nodes(&scene_node_count);
        for(int n = 0; n < scene_node_count; n++) {
            const compositor_scene_node_t *node = &scene_nodes[n];
            int i = node->index;
            window_t *w = &wins[i];
            if(partial && !window_intersects(w, r)) continue;
            if(node->decorated) { draw_frame(i); }
            blit_cached_composition(node);
            if(node->resizable && node->decorated && !w->maximized) {
                int fx,fy,fw,fh; compositor_window_frame_box(w,&fx,&fy,&fw,&fh);
                for(int d=0; d<3; d++) {
                    rect(fx+fw-4-d*4,fy+fh-4,2,2,0x404040);
                    rect(fx+fw-4,fy+fh-4-d*4,2,2,0x404040);
                }
            }
        }
    } else {
        for(int layer = 0; layer < LAYER_COUNT; layer++) for(int k=0; k<nwin; k++) {
            int i=order[k]; window_t *w=&wins[i];
            if(compositor_layer(w->role) != layer || !shown(w)) continue;
            if(partial && !window_intersects(w, r)) continue;
            if(compositor_window_decorated(w)) { draw_frame(i); }
            blit(w->buf,w->w,w->h,w->w,w->x,w->y);
            if(compositor_window_resizable(w) && compositor_window_decorated(w) && !w->maximized) {
                int fx,fy,fw,fh; compositor_window_frame_box(w,&fx,&fy,&fw,&fh);
                for(int d=0; d<3; d++) {
                    rect(fx+fw-4-d*4,fy+fh-4,2,2,0x404040);
                    rect(fx+fw-4,fy+fh-4-d*4,2,2,0x404040);
                }
            }
        }
    }
    if(sizing>=0) {
        window_t *w=&wins[sizing];
        outline(w->x-BORDER,w->y-TITLE_H-BORDER,size_w+2*BORDER,size_h+TITLE_H+2*BORDER,0xFFD040);
    }
    draw_pointer();
    for(int y=y0; y<y1; y++)
        memcpy(screen + (uint64_t)y*fb.pitch + (uint64_t)x0*fb.bytes_per_pixel,
               back + (uint64_t)y*fb.pitch + (uint64_t)x0*fb.bytes_per_pixel,
               row_bytes);

    raster_clip_enabled = 0;
}

void compositor_render_compose() {
    if(renderer_optimized && scenegraph_enabled) scene_update();
    int top = top_window(), popups = 0;
    for(int k = 0; k < nwin; k++)
        if((wins[order[k]].role == GUI_ROLE_POPUP || wins[order[k]].role == GUI_ROLE_DIALOG) &&
           shown(&wins[order[k]])) popups = 1;   // (a dialog may sit on a full screen window)
    if(top >= 0 && sizing < 0 && !popups &&
       (!renderer_optimized || compositor_damage_requires_full())) {
        window_t *t = &wins[top];
        if(t->fullscreen && t->w == (int)fb.width && t->h == (int)fb.height) {
            raster_clip_enabled = 0;
            uint8_t *save = back; back = screen;
            blit(t->buf, t->w, t->h, t->w, 0, 0); draw_pointer(); back = save;
            compositor_damage_complete();
            return;
        }
    }

    const gui_rect_t *regions;
    int count = compositor_damage_regions(&regions);
    int partial = renderer_optimized && count > 0;
    if(partial) {
        for(int n = 0; n < count; n++) {
            compose_region(regions[n], 1);
        }
    } else {
        compose_region((gui_rect_t){0, 0, fb.width, fb.height}, 0);
    }
    compositor_damage_complete();
}
