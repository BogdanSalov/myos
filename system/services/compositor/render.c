/* Drawing: the windows, their frames and the pointer into the framebuffer */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <gui_pixels.h>
#include "compositor.h"
#include "render_graph.h"
#include "render_resource.h"

#define RESIZE_MARK 0x404040

// The part of the screen being drawn (on: not all of it)
static struct {
    int on, x0, y0, x1, y1;
} clip;

static gui_canvas_t title_canvas;       // one title bar, to blend the text in

#define RENDER_BUDGET ((size_t)192*1024*1024)
static rr_manager_t resources;
static int resources_ready;
static rr_id back_resource;

/* Native-format target view in screen coordinates. Offscreen targets may
 * start at a nonzero screen coordinate and have a different row pitch. */
static struct {
    uint8_t *data;
    int x,y;
    uint32_t pitch;
} target;

static void resources_init(void) {
    if(!resources_ready) { rr_init(&resources,RENDER_BUDGET); resources_ready=1; }
}
static void target_output(uint8_t *data) {
    target.data=data; target.x=target.y=0; target.pitch=screen.fb.pitch;
}
static uint8_t *target_at(int x,int y) {
    return target.data+(size_t)(y-target.y)*target.pitch+
           (size_t)(x-target.x)*screen.fb.bytes_per_pixel;
}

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
        uint8_t *line = target_at(x,y+j);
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
                    target_at(x0,y),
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
        uint8_t *dst = target_at(x+x0,y+j);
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
static void draw_surface(const scene_node_t *n,const uint32_t *src,span_t area) {
    int x0 = area.x0, y0 = area.y0, x1 = area.x1, y1 = area.y1;
    if(!n->affine_set && n->opaque && !n->transform && n->dst_w == n->source.w && n->dst_h == n->source.h) {
        blit(src + (size_t)(y0-n->origin_y+n->source.y)*n->stride + (x0-n->origin_x+n->source.x),
             x1-x0, y1-y0, n->stride, x0, y0, 0);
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
    unsigned opacity = (unsigned)n->opacity;
    for(int y = y0; y < y1; y++) {
        uint8_t *dst = target_at(x0,y);
        for(int x = x0; x < x1; x++, dst += screen.fb.bytes_per_pixel) {
            uint32_t a;
            if(n->affine_set) {
                int64_t u,v;
                if(!affine_inverse(n,x,y,&u,&v)) continue;
                a=scene_sample_affine(n,src,u,v);
            } else if(n->filter == GUI_FILTER_LINEAR)
                a = scene_sample_linear(n,src,x,y);
            else {
                int sx, sy;
                scene_sample_nearest(n, x, y, &sx, &sy);
                a = src[(size_t)sy*n->stride+sx];
            }
            unsigned alpha = n->argb ? ((a>>24)*opacity+127)/255 : opacity;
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

static void draw_frame(const scene_node_t *node) {
    gui_rect_t f=node->decoration.frame;
    int active=node->decoration.active;
    int x=node->origin_x,y=node->origin_y,w=node->dst_w,h=node->dst_h;
    uint32_t bar = active ? 0x3060A0 : 0x484848;
    if(node->opaque) {
        rect(f.x + SHADOW_OFFSET, f.y + SHADOW_OFFSET, f.w, f.h, 0x101418);
        rect(f.x, f.y, f.w, f.h, active ? 0xE8E8E8 : 0x707070);
    } else {
        // Do not paint an opaque backing behind translucent client contents.
        uint32_t border = active ? 0xE8E8E8 : 0x707070;
        rect(f.x+SHADOW_OFFSET, f.y+f.h, f.w, SHADOW_OFFSET, 0x101418);
        rect(f.x+f.w, f.y+SHADOW_OFFSET, SHADOW_OFFSET, f.h, 0x101418);
        rect(f.x, f.y, f.w, TITLE_H+BORDER, border);
        rect(f.x, y, BORDER, h, border);
        rect(x+w, y, BORDER, h, border);
        rect(f.x, y+h, f.w, BORDER, border);
    }
    rect(x, y - TITLE_H, w, TITLE_H, bar);
    int boxes = node->decoration.boxes;
    title(x + 6, y - TITLE_H, node->decoration.title, active ? 0xFFFFFF : 0xB0B0B0, bar,
          node->decoration.title_right);
    int by = y - TITLE_H + 3;
    for(int n = 0; n < boxes; n++) {
        int bx = node->decoration.box_x[n];
        rect(bx, by, CLOSE_W, CLOSE_W, !active ? 0x606060 : n == 0 ? 0xC04040 : 0x4878B8);
        if(n == 0) {
            for(int d = 4; d < CLOSE_W - 4; d++) {      // an X
                rect(bx + d, by + d, 2, 2, 0xFFFFFF);
                rect(bx + CLOSE_W - 2 - d, by + d, 2, 2, 0xFFFFFF);
            }
        } else if(n == 1 && node->decoration.resizable) {      // a square, two when maximized
            outline(bx + 4, by + 4, CLOSE_W - 8, CLOSE_W - 8, 0xFFFFFF);
            if(node->decoration.maximized)
                outline(bx + 6, by + 2, CLOSE_W - 8, CLOSE_W - 8, 0xFFFFFF);
        } else
            rect(bx + 4, by + CLOSE_W - 6, CLOSE_W - 8, 2, 0xFFFFFF);       // a line
    }
    if(node->decoration.resizable && !node->decoration.maximized && !node->decoration.tiled)            // marks of the resize corner
        for(int d = 0; d < 3; d++) {
            rect(f.x + f.w - BORDER - d * 4, f.y + f.h - BORDER, BORDER, BORDER, RESIZE_MARK);
            rect(f.x + f.w - BORDER, f.y + f.h - BORDER - d * 4, BORDER, BORDER, RESIZE_MARK);
        }
}

static const uint32_t *pixel_at(const window_t *w, int x, int y) {
    return w->buf[w->front].pixels + (size_t) y * w->w + x;
}

static void draw_node(const scene_node_t *node, int culled) {
    if(node->kind==SG_RECT) {
        if(!culled) rect(node->x,node->y,node->w,node->h,node->rgb);
        else {
            const span_t *s=scene_spans(node);
            for(uint32_t i=0;i<node->count;i++)
                rect(s[i].x0,s[i].y0,s[i].x1-s[i].x0,s[i].y1-s[i].y0,node->rgb);
        }
        return;
    }
    render_image_t image;
    if(scene_image(node,&image)) return;
    const uint32_t *pixels=image.host_data;
    if(node->decoration.enabled) {
        gui_rect_t f = node->decoration.frame;
        if(!clip.on || (f.x < clip.x1 && f.y < clip.y1 &&
           f.x+f.w+SHADOW_OFFSET > clip.x0 && f.y+f.h+SHADOW_OFFSET > clip.y0))
            draw_frame(node);
    }
    if(!culled) {
        draw_surface(node,pixels,(span_t){node->x,node->y,node->x+node->w,node->y+node->h});
        return;
    }
    if(!node->count) return;
    const span_t *s = scene_spans(node);
    for(uint32_t k = 0; k < node->count; k++)
        draw_surface(node,pixels,s[k]);
}

/* Logical resources of the initial software pipeline. The DAG is compiled
 * once per variant and reused across damage regions, with per-run context. */
enum { RES_SCENE=1u, RES_BACK=2u, RES_OUTPUT=4u, RES_CAPTURE=8u };
typedef struct {
    gui_rect_t r;
    size_t row;
    int partial,culled,count,capture;
    rr_id scratch,readback;
    const scene_node_t *nodes;
    uint32_t *pixels;
} software_frame_t;
static scene_node_t fallback_nodes[MAX_SCENE_NODES];
static render_graph_t compose_graph,capture_graph;
static int graphs_ready;

static int pass_project(void *context) {
    software_frame_t *f=context;
    f->count=options.optimized && options.scene ? scene_update(&f->nodes) : -1;
    f->culled=f->count>=0;
    if(!f->culled) {
        f->count=scene_collect(fallback_nodes);
        f->nodes=fallback_nodes;
    }
    return 0;
}
static int pass_clear(void *context) {
    software_frame_t *f=context;
    gui_rect_t r=f->r;
    clip.on=f->partial;
    clip.x0=r.x; clip.y0=r.y; clip.x1=r.x+r.w; clip.y1=r.y+r.h;
    for(int y=0;y<r.h;y++)
        memset(target_at(r.x,r.y+y),0,f->row);
    return 0;
}
static int pass_scene(void *context) {
    software_frame_t *f=context;
    for(int n=0;n<f->count;n++) draw_node(&f->nodes[n],f->culled);
    return 0;
}
static int pass_overlay(void *context) {
    (void)context;
    if(input.sizing>=0) {
        const window_t *w=&desk.win[input.sizing];
        outline(w->x-BORDER,w->y-TITLE_H-BORDER,input.size_w+2*BORDER,
                input.size_h+TITLE_H+2*BORDER,0xFFD040);
    }
    if(input.snap) {
        gui_rect_t b=input.snap_preview;
        outline(b.x,b.y,b.w,b.h,0x4D8DFF);
    }
    return 0;
}
static int pass_pointer(void *context) {
    (void)context;
    draw_pointer();
    return 0;
}
static int pass_present(void *context) {
    software_frame_t *f=context;
    output_present(screen.back,f->r,!f->partial);
    return 0;
}
static int pass_readback(void *context) {
    software_frame_t *f=context;
    gui_rect_t r=f->r;
    const rr_image_t *out=rr_get(&resources,f->readback);
    if(!out) return -EINVAL;
    uint32_t *pixels=(uint32_t *)out->data;
    const uint8_t *line=target_at(r.x,r.y);
    for(int y=0;y<r.h;y++,line+=target.pitch,pixels+=r.w) {
        if(screen.fast32)
            memcpy(pixels,line,f->row);
        else
            for(int x=0;x<r.w;x++)
                pixels[x]=gui_fb_read(&screen.fb,line+(size_t)x*screen.fb.bytes_per_pixel);
    }
    return 0;
}
static int build_graph(render_graph_t *g,int capture) {
    rg_init(g,0);
    if(rg_add(g,"scene projection",0,RES_SCENE,pass_project)<0 ||
       rg_add(g,"clear target",0,RES_BACK,pass_clear)<0 ||
       rg_add(g,"surface composition",RES_SCENE|RES_BACK,RES_BACK,pass_scene)<0)
        return -1;
    if(capture) {
        if(rg_add(g,"capture readback",RES_BACK,RES_CAPTURE,pass_readback)<0) return -1;
    } else {
        if(rg_add(g,"window overlays",RES_BACK,RES_BACK,pass_overlay)<0 ||
           rg_add(g,"cursor and drag image",RES_BACK,RES_BACK,pass_pointer)<0 ||
           rg_add(g,"output present",RES_BACK,RES_OUTPUT,pass_present)<0) return -1;
    }
    return rg_compile(g);
}
static int prepare_graphs(void) {
    if(!graphs_ready)
        graphs_ready=!build_graph(&compose_graph,0) && !build_graph(&capture_graph,1);
    return graphs_ready;
}
static int acquire_resource(void *context,unsigned resource) {
    software_frame_t *f=context;
    if(!f->capture) return 0;
    uint32_t bit=UINT32_C(1)<<resource;
    if(bit==RES_BACK) {
        rr_desc_t d={(uint32_t)f->r.w,(uint32_t)f->r.h,
                     (uint32_t)f->row,screen.fb.bytes_per_pixel};
        f->scratch=rr_acquire(&resources,d,1);
        const rr_image_t *image=rr_get(&resources,f->scratch);
        if(!image) return -ENOMEM;
        target.data=image->data; target.x=f->r.x; target.y=f->r.y;
        target.pitch=image->desc.pitch;
    } else if(bit==RES_CAPTURE) {
        rr_desc_t d={(uint32_t)f->r.w,(uint32_t)f->r.h,(uint32_t)f->r.w*4,4};
        f->readback=rr_import(&resources,d,f->pixels,(size_t)d.pitch*d.height);
        if(!f->readback) return -ENOMEM;
    }
    return 0;
}
static void release_resource(void *context,unsigned resource) {
    software_frame_t *f=context;
    if(!f->capture) return;
    uint32_t bit=UINT32_C(1)<<resource;
    if(bit==RES_BACK) {
        rr_release(&resources,f->scratch);
        f->scratch=0;
        target_output(screen.back);
    } else if(bit==RES_CAPTURE) {
        rr_release(&resources,f->readback); f->readback=0;
    }
}
static int execute_frame(software_frame_t *f,int capture) {
    f->capture=capture;
    resources_init();
    target_output(screen.back);
    int result;
    if(prepare_graphs())
        result=rg_execute_resources(capture ? &capture_graph : &compose_graph,
                                    f,acquire_resource,release_resource);
    else if(capture) result=-EINVAL;
    else {
        /* The built-in display graph is fixed; keep the legacy fail-safe. */
        pass_project(f); pass_clear(f); pass_scene(f);
        pass_overlay(f); pass_pointer(f); pass_present(f); result=0;
    }
    clip.on=0;
    target_output(screen.back);
    return result;
}
static void compose_region(gui_rect_t r,int partial) {
    software_frame_t f={.r=r,.partial=partial,
        .row=partial?(size_t)r.w*screen.fb.bytes_per_pixel:screen.fb.pitch};
    execute_frame(&f,0);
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
    uint8_t *target = output_direct_target();
    if(!target) return 0;
    target_output(target);
    blit(pixel_at(w, 0, 0), w->w, w->h, w->w, 0, 0, 0);
    draw_pointer();
    target_output(screen.back);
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
static int software_capture(gui_rect_t r,uint32_t *pixels) {
    if(!pixels || r.x<0 || r.y<0 || r.w<=0 || r.h<=0 ||
       r.w>SCREEN_W || r.h>SCREEN_H || r.x>SCREEN_W-r.w || r.y>SCREEN_H-r.h)
        return -EINVAL;
    software_frame_t f={.r=r,.partial=1,.row=(size_t)r.w*screen.fb.bytes_per_pixel,
                        .pixels=pixels};
    return execute_frame(&f,1);
}

// pixels: SCREEN_W x TITLE_H, to draw a title bar in; NULL: titles have no text
void render_title_canvas(uint32_t *pixels) {
    if(pixels)
        gui_canvas_init(&title_canvas, pixels, SCREEN_W, TITLE_H, SCREEN_W);
}

static int software_init(void) {
    if(!prepare_graphs()) { errno=EINVAL; return -1; }
    resources_init();
    rr_desc_t d={screen.fb.width,screen.fb.height,screen.fb.pitch,screen.fb.bytes_per_pixel};
    back_resource=rr_acquire(&resources,d,0);
    const rr_image_t *back=rr_get(&resources,back_resource);
    if(!back) {
        rr_trim(&resources);
        errno=ENOMEM;
        return -1;
    }
    screen.back=back->data;
    render_title_canvas(malloc((size_t)SCREEN_W * TITLE_H * 4));
    if(options.optimized) {
        memset(screen.back, 0, back->bytes);
        uint8_t *target = output_direct_target();
        if(target) memset(target, 0, screen.fb.size);
        else output_present(screen.back, (gui_rect_t){0, 0, SCREEN_W, SCREEN_H}, 1);
        printf("compositor: framebuffer warmup renderer=optimized\n");
    } else {
        printf("compositor: framebuffer warmup skipped renderer=baseline\n");
    }
    return 0;
}

static void software_close(void) {
    free(title_canvas.pixels);
    title_canvas = (gui_canvas_t){0};
    rr_release(&resources,back_resource);
    back_resource=0;
    rr_close(&resources);
    screen.back=NULL;
    target_output(NULL);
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
    if(output_open(fd) < 0) {
        printf("compositor: display backend: %s\n", strerror(errno));
        return -1;
    }
    if(renderer->init() < 0) {
        int saved = errno;
        output_close();
        errno = saved;
        return -1;
    }
    renderer_open = 1;
    return 0;
}
void render_close(void) {
    if(renderer_open) {
        renderer->close();
        output_close();
        renderer_open = 0;
    }
}
void render_compose(void) { renderer->compose(); }
int render_capture(gui_rect_t r, uint32_t *pixels) { return renderer->capture(r, pixels); }
