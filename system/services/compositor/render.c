/* Drawing: the windows, their frames and the pointer into the framebuffer */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <gui_pixels.h>
#include "compositor.h"

#define RESIZE_MARK 0x404040

screen_t screen;

// The part of the screen being drawn (on: not all of it)
static struct {
    int on, x0, y0, x1, y1;
} clip;

static gui_canvas_t title_canvas;       // one title bar, to blend the text in

static void rect(int x, int y, int w, int h, uint32_t rgb) {
    if(x < 0) { w += x; x = 0; }
    if(y < 0) { h += y; y = 0; }
    if(x + w > (int) screen.fb.width) w = screen.fb.width - x;
    if(y + h > (int) screen.fb.height) h = screen.fb.height - y;
    if(clip.on) {
        if(x<clip.x0){w-=clip.x0-x;x=clip.x0;}
        if(y<clip.y0){h-=clip.y0-y;y=clip.y0;}
        if(x+w>clip.x1)w=clip.x1-x;
        if(y+h>clip.y1)h=clip.y1-y;
    }
    if(w <= 0 || h <= 0)
        return;
    uint32_t v = gui_fb_pack(&screen.fb, rgb);
    for(int j = 0; j < h; j++) {
        uint8_t *line = screen.back + (uint64_t) (y + j) * screen.fb.pitch + (uint64_t) x * screen.fb.bytes_per_pixel;
        gui_fb_fill(&screen.fb, line, w, v);
    }
}

static void outline(int x, int y, int w, int h, uint32_t rgb) {
    rect(x, y, w, 2, rgb);
    rect(x, y + h - 2, w, 2, rgb);
    rect(x, y, 2, h, rgb);
    rect(x + w - 2, y, 2, h, rgb);
}

// Title text between x and max_x in a bar whose top is at bar_y
static void title(int x, int bar_y, const char *s, uint32_t rgb, uint32_t background, int max_x) {
    int x0 = x < 0 ? 0 : x, x1 = max_x > SCREEN_W ? SCREEN_W : max_x;
    int y0 = bar_y < 0 ? 0 : bar_y, y1 = bar_y + TITLE_H > SCREEN_H ? SCREEN_H : bar_y + TITLE_H;
    if(clip.on) {
        if(x0 < clip.x0) x0 = clip.x0;
        if(y0 < clip.y0) y0 = clip.y0;
        if(x1 > clip.x1) x1 = clip.x1;
        if(y1 > clip.y1) y1 = clip.y1;
    }
    if(x0 >= x1 || y0 >= y1 || !title_canvas.pixels)
        return;
    gui_canvas_clip_reset(&title_canvas);
    gui_canvas_clip_push(&title_canvas, x0, y0 - bar_y, x1 - x0, y1 - y0);
    gui_canvas_fill(&title_canvas, x0, y0 - bar_y, x1 - x0, y1 - y0, background);
    if(!title_draw(&title_canvas, x, TITLE_H - 6, s, rgb))
        return;
    for(int y = y0; y < y1; y++)
        gui_fb_copy(&screen.fb, screen.fast32,
                    screen.back + (uint64_t) y * screen.fb.pitch + (uint64_t) x0 * screen.fb.bytes_per_pixel,
                    title_canvas.pixels + (size_t) (y - bar_y) * title_canvas.stride + x0, x1 - x0);
}

// faint: what is below shows through (only where pixels are 0xRRGGBB)
static void blit(const uint32_t *src, int sw, int sh, int stride, int x, int y, int faint) {
    int x0 = x < 0 ? -x : 0, y0 = y < 0 ? -y : 0;
    int x1 = sw, y1 = sh;
    if(x + x1 > (int) screen.fb.width) x1 = screen.fb.width - x;
    if(y + y1 > (int) screen.fb.height) y1 = screen.fb.height - y;
    if(clip.on) {
        int cx0=clip.x0-x, cy0=clip.y0-y;
        int cx1=clip.x1-x, cy1=clip.y1-y;
        if(x0 < cx0) x0 = cx0;
        if(y0 < cy0) y0 = cy0;
        if(x1 > cx1) x1 = cx1;
        if(y1 > cy1) y1 = cy1;
    }
    if(x0 >= x1 || y0 >= y1)
        return;
    for(int j = y0; j < y1; j++) {
        uint8_t *dst = screen.back + (uint64_t) (y + j) * screen.fb.pitch + (uint64_t) (x + x0) * screen.fb.bytes_per_pixel;
        const uint32_t *s = src + (size_t)j * stride + x0;
        if(faint && screen.fast32) {
            uint32_t *d = (uint32_t *) dst;
            for(int i = 0; i < x1 - x0; i++)
                d[i] = (s[i] & 0xFFFFFF) - (s[i] >> 2 & 0x3F3F3F) + (d[i] >> 2 & 0x3F3F3F);
        } else {
            gui_fb_copy(&screen.fb, screen.fast32, dst, s, x1 - x0);
        }
    }
}

// What a drop here would do
static void draw_badge(void) {
    gui_rect_t r;
    uint32_t color;
    const uint16_t *rows;
    if(!drag_badge(&r, &color, &rows))
        return;
    rect(r.x, r.y, r.w, r.h, color);
    for(int y = 0; y < r.h; y++)
        for(int x = 0; x < r.w; x++)
            if(rows[y] >> (r.w - 1 - x) & 1)
                rect(r.x + x, r.y + y, 1, 1, 0xFFFFFF);
}

static void draw_pointer(void) {
    int part, under = window_at(input.x, input.y, &part);
    if(under >= 0 && part == AT_CONTENT && desk.win[under].no_pointer && !drag_active())
        return;
    int x, y;
    const buffer_t *picture = drag_picture(&x, &y);
    if(picture)
        blit(picture->pixels, picture->w, picture->h, picture->w, x, y, 1);
    draw_badge();
    // An arrow with an outline
    for(int r = 0; r < 16; r++) {
        int len = r < 11 ? r + 1 : 16 - r;
        rect(input.x - 1, input.y + r - 1, len + 2, 3, 0x000000);
    }
    for(int r = 0; r < 15; r++) {
        int len = r < 10 ? r : 15 - r - 1;
        if(len > 0)
            rect(input.x, input.y + r, len, 1, 0xFFFFFF);
    }
}

/* Blend straight alpha into the native framebuffer. XRGB ignores the high byte. */
static void draw_surface(const window_t *w, const scene_node_t *n, span_t area) {
    int x0 = area.x0, y0 = area.y0, x1 = area.x1, y1 = area.y1;
    const uint32_t *src = w->buf[w->front].pixels;
    if(n->opaque && !w->transform && n->dst_w == w->w && n->dst_h == w->h) {
        blit(src + (size_t)(y0-n->origin_y)*w->w + (x0-n->origin_x),
             x1-x0, y1-y0, w->w, x0, y0, 0);
        return;
    }
    if(x0 < 0) x0 = 0;
    if(y0 < 0) y0 = 0;
    if(x1 > SCREEN_W) x1 = SCREEN_W;
    if(y1 > SCREEN_H) y1 = SCREEN_H;
    if(clip.on) {
        if(x0 < clip.x0) x0 = clip.x0;
        if(y0 < clip.y0) y0 = clip.y0;
        if(x1 > clip.x1) x1 = clip.x1;
        if(y1 > clip.y1) y1 = clip.y1;
    }
    if(x0 >= x1 || y0 >= y1) return;
    unsigned opacity = w->opacity_set ? (unsigned)w->opacity : 255;
    for(int y = y0; y < y1; y++) {
        uint8_t *dst = screen.back + (size_t)y*screen.fb.pitch + (size_t)x0*screen.fb.bytes_per_pixel;
        for(int x = x0; x < x1; x++, dst += screen.fb.bytes_per_pixel) {
            int u = x-n->origin_x, v = y-n->origin_y, sx, sy;
            switch(w->transform) {
                case GUI_TRANSFORM_90:
                    sx = v*w->w/n->dst_h; sy = w->h-1-u*w->h/n->dst_w; break;
                case GUI_TRANSFORM_180:
                    sx = w->w-1-u*w->w/n->dst_w; sy = w->h-1-v*w->h/n->dst_h; break;
                case GUI_TRANSFORM_270:
                    sx = w->w-1-v*w->w/n->dst_h; sy = u*w->h/n->dst_w; break;
                default:
                    sx = u*w->w/n->dst_w; sy = v*w->h/n->dst_h; break;
            }
            uint32_t a = src[(size_t)sy*w->w+sx];
            unsigned alpha = (w->flags & GUI_FLAG_ARGB) ? ((a>>24)*opacity+127)/255 : opacity;
            if(!alpha) continue;
            uint32_t rgb = a & 0xffffff;
            if(alpha != 255) {
                uint32_t b = gui_fb_read(&screen.fb, dst);
                unsigned inv = 255-alpha;
                rgb = 0;
                for(unsigned shift = 0; shift <= 16; shift += 8)
                    rgb |= ((((a>>shift)&255)*alpha+((b>>shift)&255)*inv+127)/255)<<shift;
            }
            gui_fb_fill(&screen.fb, dst, 1, gui_fb_pack(&screen.fb, rgb));
        }
    }
}

static void draw_frame(int i) {
    const window_t *w = &desk.win[i];
    gui_rect_t f = window_frame(w);
    int active = window_popup_root(desk.focus) == i;
    uint32_t bar = active ? 0x3060A0 : 0x484848;
    if(window_opaque(w)) {
        rect(f.x + SHADOW_OFFSET, f.y + SHADOW_OFFSET, f.w, f.h, 0x101418);
        rect(f.x, f.y, f.w, f.h, active ? 0xE8E8E8 : 0x707070);
    } else {
        // Do not paint an opaque backing behind translucent client contents.
        uint32_t border = active ? 0xE8E8E8 : 0x707070;
        rect(f.x+SHADOW_OFFSET, f.y+f.h, f.w, SHADOW_OFFSET, 0x101418);
        rect(f.x+f.w, f.y+SHADOW_OFFSET, SHADOW_OFFSET, f.h, 0x101418);
        rect(f.x, f.y, f.w, TITLE_H+BORDER, border);
        rect(f.x, w->y, BORDER, w->h, border);
        rect(w->x+w->w, w->y, BORDER, w->h, border);
        rect(f.x, w->y+w->h, f.w, BORDER, border);
    }
    rect(w->x, w->y - TITLE_H, w->w, TITLE_H, bar);
    int boxes = window_boxes(w);
    title(w->x + 6, w->y - TITLE_H, w->title, active ? 0xFFFFFF : 0xB0B0B0, bar,
          window_box_x(w, boxes - 1) - 3);
    int by = w->y - TITLE_H + 3;
    for(int n = 0; n < boxes; n++) {
        int bx = window_box_x(w, n);
        rect(bx, by, CLOSE_W, CLOSE_W, !active ? 0x606060 : n == 0 ? 0xC04040 : 0x4878B8);
        if(n == 0) {
            for(int d = 4; d < CLOSE_W - 4; d++) {      // an X
                rect(bx + d, by + d, 2, 2, 0xFFFFFF);
                rect(bx + CLOSE_W - 2 - d, by + d, 2, 2, 0xFFFFFF);
            }
        } else if(n == 1 && window_resizable(w)) {      // a square, two when maximized
            outline(bx + 4, by + 4, CLOSE_W - 8, CLOSE_W - 8, 0xFFFFFF);
            if(w->maximized)
                outline(bx + 6, by + 2, CLOSE_W - 8, CLOSE_W - 8, 0xFFFFFF);
        } else
            rect(bx + 4, by + CLOSE_W - 6, CLOSE_W - 8, 2, 0xFFFFFF);       // a line
    }
    if(window_resizable(w) && !w->maximized && !w->tiled)            // marks of the resize corner
        for(int d = 0; d < 3; d++) {
            rect(f.x + f.w - BORDER - d * 4, f.y + f.h - BORDER, BORDER, BORDER, RESIZE_MARK);
            rect(f.x + f.w - BORDER, f.y + f.h - BORDER - d * 4, BORDER, BORDER, RESIZE_MARK);
        }
}

static const uint32_t *pixel_at(const window_t *w, int x, int y) {
    return w->buf[w->front].pixels + (size_t) y * w->w + x;
}

static void draw_window(const scene_node_t *node, int culled) {
    int i = node->index;
    const window_t *w = &desk.win[i];
    if(window_decorated(w)) {
        gui_rect_t f = window_frame(w);
        if(!clip.on || (f.x < clip.x1 && f.y < clip.y1 &&
           f.x+f.w+SHADOW_OFFSET > clip.x0 && f.y+f.h+SHADOW_OFFSET > clip.y0))
            draw_frame(i);
    }
    if(!culled) {
        draw_surface(w, node, (span_t){node->x,node->y,node->x+node->w,node->y+node->h});
        return;
    }
    if(!node->count) return;
    const span_t *s = scene_spans(node);
    for(uint32_t k = 0; k < node->count; k++)
        draw_surface(w, node, s[k]);
}

static size_t back_offset(gui_rect_t r) {
    return (size_t) r.y * screen.fb.pitch + (size_t) r.x * screen.fb.bytes_per_pixel;
}

// The windows in that part of the back picture. The clip stays for what comes on top
static void draw_windows(gui_rect_t r, size_t row, int partial) {
    size_t start = back_offset(r);
    clip.on = partial;
    clip.x0 = r.x;
    clip.y0 = r.y;
    clip.x1 = r.x + r.w;
    clip.y1 = r.y + r.h;

    for(int y = 0; y < r.h; y++)
        memset(screen.back + start + (size_t) y * screen.fb.pitch, 0, row);
    const scene_node_t *nodes;
    int count = options.optimized && options.scene ? scene_update(&nodes) : -1;
    if(count >= 0) {
        for(int n = 0; n < count; n++) draw_window(&nodes[n], 1);
    } else {
        scene_node_t fallback[MAX_WINDOWS];
        count = scene_collect(fallback);
        for(int n = 0; n < count; n++) draw_window(&fallback[n], 0);
    }
}

static void compose_region(gui_rect_t r, int partial) {
    size_t row = partial ? (size_t) r.w * screen.fb.bytes_per_pixel : screen.fb.pitch;
    size_t start = back_offset(r);
    draw_windows(r, row, partial);
    if(input.sizing >= 0) {
        const window_t *w = &desk.win[input.sizing];
        outline(w->x - BORDER, w->y - TITLE_H - BORDER, input.size_w + 2 * BORDER,
                input.size_h + TITLE_H + 2 * BORDER, 0xFFD040);
    }
    if(input.snap) {
        gui_rect_t b = input.snap_preview;
        outline(b.x, b.y, b.w, b.h, 0x4D8DFF);
    }
    draw_pointer();
    for(int y = 0; y < r.h; y++)
        memcpy(screen.front + start + (size_t) y * screen.fb.pitch,
               screen.back + start + (size_t) y * screen.fb.pitch, row);
    clip.on = 0;
}

// A full screen window with nothing above it goes straight to the screen
static int compose_fullscreen(void) {
    int top = window_top();
    if(top < 0 || input.sizing >= 0 || input.snap || scene_has_children())
        return 0;
    const window_t *w = &desk.win[top];
    if(!w->fullscreen || !window_opaque(w) || w->front < 0 || w->w != SCREEN_W || w->h != SCREEN_H)
        return 0;
    for(int k = 0; k < desk.count; k++) {
        const window_t *over = &desk.win[desk.order[k]];
        if((over->role == GUI_ROLE_POPUP || over->role == GUI_ROLE_DIALOG) && window_drawn(over))
            return 0;
    }
    uint8_t *back = screen.back;
    screen.back = screen.front;
    blit(pixel_at(w, 0, 0), w->w, w->h, w->w, 0, 0, 0);
    draw_pointer();
    screen.back = back;
    return 1;
}

static void software_compose(void) {
    if(damage_is_full()) {
        if(!compose_fullscreen())
            compose_region((gui_rect_t){0, 0, SCREEN_W, SCREEN_H}, 0);
    } else {
        const gui_rect_t *regions;
        int count = damage_regions(&regions);
        for(int n = 0; n < count; n++)
            compose_region(regions[n], 1);
    }
    damage_done();
}

// Every composition draws its part of the back picture anew, so it is free in between
static void software_capture(gui_rect_t r, uint32_t *pixels) {
    size_t row = (size_t) r.w * screen.fb.bytes_per_pixel;
    draw_windows(r, row, 1);
    clip.on = 0;
    const uint8_t *line = screen.back + back_offset(r);
    for(int y = 0; y < r.h; y++, line += screen.fb.pitch, pixels += r.w) {
        if(screen.fast32)
            memcpy(pixels, line, row);
        else
            for(int x = 0; x < r.w; x++)
                pixels[x] = gui_fb_read(&screen.fb, line + (size_t) x * screen.fb.bytes_per_pixel);
    }
}

static int supported(const fb_info_t *fb) {
    unsigned bits = 8 * fb->bytes_per_pixel;
    return fb->width && fb->height && fb->width <= GUI_MAX_W && fb->height <= GUI_MAX_H &&
           fb->bytes_per_pixel >= 2 && fb->bytes_per_pixel <= 4 &&
           (uint64_t) fb->width * fb->bytes_per_pixel <= fb->pitch &&
           (uint64_t) fb->pitch * fb->height <= fb->size && fb->size <= SIZE_MAX &&
           fb->red_size && fb->red_size <= 8 && fb->green_size && fb->green_size <= 8 &&
           fb->blue_size && fb->blue_size <= 8 && fb->red_pos + fb->red_size <= bits &&
           fb->green_pos + fb->green_size <= bits && fb->blue_pos + fb->blue_size <= bits;
}

// pixels: SCREEN_W x TITLE_H, to draw a title bar in; NULL: titles have no text
void render_title_canvas(uint32_t *pixels) {
    if(pixels)
        gui_canvas_init(&title_canvas, pixels, SCREEN_W, TITLE_H, SCREEN_W);
}

static int software_init(int fd) {
    if(fd < 0 || ioctl(fd, FBIOGET_INFO, &screen.fb) < 0) {
        printf("compositor: /dev/fb: %s\n", strerror(errno));
        return -1;
    }
    if(!supported(&screen.fb)) {
        printf("compositor: unsupported framebuffer layout\n");
        return -1;
    }
    screen.fast32 = gui_fb_is_xrgb(&screen.fb);
    void *front = mmap(NULL, screen.fb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    void *back = mmap(NULL, screen.fb.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if(front == MAP_FAILED || back == MAP_FAILED) {
        int e = errno;
        if(front != MAP_FAILED) munmap(front, screen.fb.size);
        if(back != MAP_FAILED) munmap(back, screen.fb.size);
        errno = e;
        printf("compositor: mmap: %s\n", strerror(errno));
        return -1;
    }
    screen.front = front;
    screen.back = back;
    render_title_canvas(malloc((size_t) SCREEN_W * TITLE_H * 4));
    if(options.optimized) {     // the first frame finds the pages there
        memset(screen.back, 0, screen.fb.size);
        memset(screen.front, 0, screen.fb.size);
        printf("compositor: framebuffer warmup renderer=optimized\n");
    } else {
        printf("compositor: framebuffer warmup skipped renderer=baseline\n");
    }
    return 0;
}

static void software_close(void) {
    free(title_canvas.pixels);
    munmap(screen.back, screen.fb.size);
    munmap(screen.front, screen.fb.size);
}

/* Backend dispatch boundary. Existing software renderer remains the default. */
const compositor_renderer_t compositor_software_renderer = {
    .init=software_init, .close=software_close,
    .compose=software_compose, .capture=software_capture
};
static const compositor_renderer_t *renderer = &compositor_software_renderer;
static int renderer_open;
int render_select(const compositor_renderer_t *backend) {
    if(renderer_open || !backend || !backend->init || !backend->close ||
       !backend->compose || !backend->capture) { errno = EINVAL; return -1; }
    renderer = backend;
    return 0;
}
int render_init(int fd) {
    if(renderer_open) { errno = EBUSY; return -1; }
    int result = renderer->init(fd);
    renderer_open = result == 0;
    return result;
}
void render_close(void) {
    if(renderer_open) { renderer->close(); renderer_open = 0; }
}
void render_compose(void) { renderer->compose(); }
void render_capture(gui_rect_t r, uint32_t *pixels) { renderer->capture(r, pixels); }
