/* Drawing: the windows, their frames and the pointer into the framebuffer */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <gui_pixels.h>
#include "compositor.h"
#include "render_device.h"
#include "render_resource.h"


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
    if(!title_draw(&title_canvas, x, TITLE_H - 10, s, rgb))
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

static void draw_pointer(const render_frame_t *f) {
    const render_pointer_t *p=&f->pointer;
    if(!p->visible) return;
    const render_image_t *image=render_frame_image(f,p->drag_image);
    if(image) blit(image->host_data,image->width,image->height,image->pitch/4,
                   p->drag_x,p->drag_y,1);
    gui_rect_t b=p->badge;
    if(b.w && b.h) {
        rect(b.x,b.y,b.w,b.h,p->badge_color);
        for(int y=0;y<b.h;y++) for(int x=0;x<b.w;x++)
            if(p->badge_rows[y]>>(b.w-1-x)&1)
                rect(b.x+x,b.y+y,1,1,0xffffff);
    }
    if(p->resize_edges) {
        int horizontal=p->resize_edges&(RESIZE_LEFT|RESIZE_RIGHT);
        int vertical=p->resize_edges&(RESIZE_TOP|RESIZE_BOTTOM);
        int dx=horizontal?1:0,dy=vertical?1:0;
        if(horizontal && vertical && !!(p->resize_edges&RESIZE_LEFT)!=!!(p->resize_edges&RESIZE_TOP)) dy=-1;
        /* Two-headed cursor: black outline then white stroke. */
        for(int pass=0;pass<2;pass++) {
            int size=pass?1:3,offset=pass?0:1;
            uint32_t rgb=pass?0xffffff:0x101820;
            for(int k=-7;k<=7;k++)
                rect(p->x+k*dx-offset,p->y+k*dy-offset,size,size,rgb);
            for(int sign=-1;sign<=1;sign+=2)
                for(int k=0;k<=4;k++) for(int wing=-1;wing<=1;wing+=2)
                    rect(p->x+sign*(7-k)*dx+wing*k*(-dy)-offset,
                         p->y+sign*(7-k)*dy+wing*k*dx-offset,size,size,rgb);
        }
        return;
    }
    for(int r=0;r<16;r++) {
        int len=r<11?r+1:16-r;
        rect(p->x-1,p->y+r-1,len+2,3,0);
    }
    for(int r=0;r<15;r++) {
        int len=r<10?r:15-r-1;
        if(len>0) rect(p->x,p->y+r,len,1,0xffffff);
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

/* Shadow pixels are outside the frame, including for translucent windows.
 * A bounded quadratic falloff avoids temporary full-screen blur buffers. */
static void shadow(gui_rect_t f,int strength) {
    if(!strength) return;
    int x0=clamp_int((int64_t)f.x-SHADOW_RADIUS,0,SCREEN_W);
    int x1=clamp_int((int64_t)f.x+f.w+SHADOW_RADIUS,0,SCREEN_W);
    int y0=clamp_int((int64_t)f.y+SHADOW_Y-SHADOW_RADIUS,0,SCREEN_H);
    int y1=clamp_int((int64_t)f.y+f.h+SHADOW_Y+SHADOW_RADIUS,0,SCREEN_H);
    if(clip.on) {
        if(x0<clip.x0)x0=clip.x0;
        if(x1>clip.x1)x1=clip.x1;
        if(y0<clip.y0)y0=clip.y0;
        if(y1>clip.y1)y1=clip.y1;
    }
    if(x0>=x1 || y0>=y1) return;
    for(int y=y0;y<y1;y++) {
        int dy=y<f.y+SHADOW_Y?f.y+SHADOW_Y-y:
            y>=f.y+f.h+SHADOW_Y?y-(f.y+f.h+SHADOW_Y-1):0;
        for(int x=x0;x<x1;x++) {
            if(y>=f.y && y<f.y+f.h && x>=f.x && x<f.x+f.w) {
                x=f.x+f.w-1;
                continue;
            }
            int dx=x<f.x?f.x-x:x>=f.x+f.w?x-(f.x+f.w-1):0;
            unsigned alpha=decoration_shadow_alpha(dx,dy,strength);
            if(!alpha) continue;
            uint8_t *dst=target_at(x,y);
            uint32_t old=gui_fb_read(&screen.fb,dst),rgb=0;
            for(unsigned shift=0;shift<=16;shift+=8)
                rgb|=((((old>>shift)&255)*(255-alpha)+127)/255)<<shift;
            gui_fb_fill(&screen.fb,dst,1,gui_fb_pack(&screen.fb,rgb));
        }
    }
}
static void rounded_button(int x,int y,int w,int h,uint32_t rgb) {
    int radius=5;
    for(int row=0;row<h;row++) {
        int edge=row<h/2?row:h-1-row;
        int inset=decoration_inset(radius,edge);
        rect(x+inset,y+row,w-2*inset,1,rgb);
    }
}
static void draw_frame(const scene_node_t *node) {
    gui_rect_t f=node->decoration.frame;
    const decoration_style_t *s=&node->decoration.style;
    int x=node->origin_x,y=node->origin_y,w=node->dst_w,h=node->dst_h;
    int radius=clamp_int(s->radius,0,f.w/2);
    shadow(f,s->shadow_alpha);
    /* Rounded top corners are entirely within server decorations. Do not
     * round or fill client content: opaque culling and ARGB remain valid. */
    for(int row=0;row<TITLE_H+BORDER;row++) {
        int inset=decoration_inset(radius,row);
        rect(f.x+inset,f.y+row,f.w-2*inset,1,s->border);
        if(row>=BORDER) {
            int inner=decoration_inset(radius>BORDER?radius-BORDER:0,row-BORDER);
            rect(x+inner,f.y+row,w-2*inner,1,s->bar);
        }
    }
    rect(f.x,y,BORDER,h,s->border);
    rect(x+w,y,BORDER,h,s->border);
    rect(f.x,y+h,f.w,BORDER,s->border);
    title(x+10,y-TITLE_H,node->decoration.title,s->text,s->bar,node->decoration.title_right);
    if(w>20) rect(x+10,y-1,w-20,1,s->accent);
    int by=y-TITLE_H+BUTTON_Y;
    for(int n=0;n<node->decoration.boxes;n++) {
        int bx=node->decoration.box_x[n];
        uint32_t color=n==node->decoration.hover_button?(n==0?s->close_hover:s->button_hover):s->button;
        rounded_button(bx,by,CLOSE_W,CLOSE_W,color);
        uint32_t fg=n==0 && n==node->decoration.hover_button?0xffffff:s->text;
        int cx=bx+CLOSE_W/2,cy=by+CLOSE_W/2;
        if(n==0) {
            for(int k=-4;k<=4;k++) {
                rect(cx+k,cy+k,2,2,fg);
                rect(cx-k,cy+k,2,2,fg);
            }
        } else if(n==1 && node->decoration.resizable) {
            if(node->decoration.maximized || node->decoration.tiled) {
                rect(cx-2,cy-6,9,1,fg); rect(cx+6,cy-6,1,9,fg);
                rect(cx-6,cy-2,10,1,fg); rect(cx-6,cy+7,10,1,fg);
                rect(cx-6,cy-2,1,10,fg); rect(cx+3,cy-2,1,10,fg);
            } else {
                rect(cx-5,cy-5,11,1,fg); rect(cx-5,cy+5,11,1,fg);
                rect(cx-5,cy-5,1,11,fg); rect(cx+5,cy-5,1,11,fg);
            }
        } else rect(cx-5,cy+4,11,2,fg);
    }
}

static void draw_node(const render_frame_t *f,const scene_node_t *node) {
    int culled=f->culled;
    if(node->kind==SG_RECT) {
        if(!culled) rect(node->x,node->y,node->w,node->h,node->rgb);
        else {
            const span_t *s=node->count?f->spans+node->first:NULL;
            for(uint32_t i=0;i<node->count;i++)
                rect(s[i].x0,s[i].y0,s[i].x1-s[i].x0,s[i].y1-s[i].y0,node->rgb);
        }
        return;
    }
    const render_image_t *image=render_frame_image(f,node->image);
    if(!image || !image->host_data) return;
    const uint32_t *pixels=image->host_data;
    if(node->decoration.enabled) {
        gui_rect_t f = node->decoration.frame;
        if(!clip.on || (f.x-SHADOW_OFFSET < clip.x1 && f.y-SHADOW_OFFSET < clip.y1 &&
           f.x+f.w+SHADOW_OFFSET > clip.x0 && f.y+f.h+SHADOW_OFFSET > clip.y0))
            draw_frame(node);
    }
    if(!culled) {
        draw_surface(node,pixels,(span_t){node->x,node->y,node->x+node->w,node->y+node->h});
        return;
    }
    if(!node->count) return;
    const span_t *s = node->count?f->spans+node->first:NULL;
    for(uint32_t k = 0; k < node->count; k++)
        draw_surface(node,pixels,s[k]);
}

/* Reference CPU device. All policy and graph construction live elsewhere. */
static struct {
    const render_frame_t *frame;
    gui_rect_t r;
    size_t row;
    int partial;
    rr_id scratch,readback;
} job;
static int software_begin(const render_frame_t *f) {
    resources_init();
    job.frame=f;
    output_begin();
    target_output(screen.back);
    return 0;
}
static int software_region(const render_frame_t *f,gui_rect_t r) {
    job.r=r; job.partial=f->capture || !f->full;
    job.row=job.partial?(size_t)r.w*screen.fb.bytes_per_pixel:screen.fb.pitch;
    return 0;
}
static int software_acquire(unsigned resource) {
    if(!job.frame->capture) return 0;
    uint32_t bit=UINT32_C(1)<<resource;
    if(bit==RENDER_RES_TARGET) {
        rr_desc_t d={(uint32_t)job.r.w,(uint32_t)job.r.h,
                     (uint32_t)job.row,screen.fb.bytes_per_pixel};
        job.scratch=rr_acquire(&resources,d,1);
        const rr_image_t *image=rr_get(&resources,job.scratch);
        if(!image) return -ENOMEM;
        target.data=image->data; target.x=job.r.x; target.y=job.r.y;
        target.pitch=image->desc.pitch;
    } else if(bit==RENDER_RES_READBACK) {
        rr_desc_t d={(uint32_t)job.r.w,(uint32_t)job.r.h,(uint32_t)job.r.w*4,4};
        job.readback=rr_import(&resources,d,job.frame->readback,(size_t)d.pitch*d.height);
        if(!job.readback) return -ENOMEM;
    }
    return 0;
}
static void software_release(unsigned resource) {
    if(!job.frame->capture) return;
    uint32_t bit=UINT32_C(1)<<resource;
    if(bit==RENDER_RES_TARGET) {
        rr_release(&resources,job.scratch); job.scratch=0;
        target_output(screen.back);
    } else if(bit==RENDER_RES_READBACK) {
        rr_release(&resources,job.readback); job.readback=0;
    }
}
static int software_record(render_pass_t pass) {
    const render_frame_t *f=job.frame;
    gui_rect_t r=job.r;
    switch(pass) {
        case RENDER_PASS_CLEAR:
            clip.on=job.partial;
            clip.x0=r.x; clip.y0=r.y; clip.x1=r.x+r.w; clip.y1=r.y+r.h;
            for(int y=0;y<r.h;y++) memset(target_at(r.x,r.y+y),0,job.row);
            break;
        case RENDER_PASS_SCENE:
            for(unsigned n=0;n<f->count;n++) draw_node(f,&f->nodes[n]);
            break;
        case RENDER_PASS_OVERLAY: {
            gui_rect_t b=f->resize_outline;
            if(b.w && b.h) outline(b.x,b.y,b.w,b.h,0xffd040);
            b=f->snap_outline;
            if(b.w && b.h) outline(b.x,b.y,b.w,b.h,0x4d8dff);
            break;
        }
        case RENDER_PASS_POINTER: draw_pointer(f); break;
        case RENDER_PASS_PRESENT:
            return output_present(screen.back,r,!job.partial);
        case RENDER_PASS_READBACK: {
            const rr_image_t *out=rr_get(&resources,job.readback);
            if(!out) return -EINVAL;
            uint32_t *pixels=(uint32_t *)out->data;
            const uint8_t *line=target_at(r.x,r.y);
            for(int y=0;y<r.h;y++,line+=target.pitch,pixels+=r.w) {
                if(screen.fast32) memcpy(pixels,line,job.row);
                else for(int x=0;x<r.w;x++)
                    pixels[x]=gui_fb_read(&screen.fb,line+(size_t)x*screen.fb.bytes_per_pixel);
            }
            break;
        }
        default: return -EINVAL;
    }
    return 0;
}
static void software_end_region(void) { clip.on=0; target_output(screen.back); }
static int software_direct(const render_frame_t *f) {
    uint8_t *out=output_direct_target();
    const render_image_t *image=render_frame_image(f,f->direct_image);
    if(!out || !image || !image->host_data) return 0;
    target_output(out);
    blit(image->host_data,image->width,image->height,image->pitch/4,0,0,0);
    draw_pointer(f);
    target_output(screen.back);
    return 1;
}
static int software_submit(render_ticket_t *ticket) { output_end(); *ticket=0; return 0; }
static int software_wait(render_ticket_t ticket) {
    (void)ticket; job.frame=NULL; return 0;
}
static void software_abort(void) {
    if(job.scratch) rr_release(&resources,job.scratch);
    if(job.readback) rr_release(&resources,job.readback);
    job.scratch=job.readback=0; job.frame=NULL;
    output_end();
    software_end_region();
}

// pixels: SCREEN_W x TITLE_H, to draw a title bar in; NULL: titles have no text
void render_title_canvas(uint32_t *pixels) {
    if(pixels)
        gui_canvas_init(&title_canvas, pixels, SCREEN_W, TITLE_H, SCREEN_W);
}

static int software_init(const render_output_info_t *mode) {
    if(!(mode->capabilities & OUTPUT_CPU_COPY)) { errno=ENOTSUP; return -1; }
    resources_init();
    rr_desc_t d={screen.fb.width,screen.fb.height,screen.fb.pitch,screen.fb.bytes_per_pixel};
    back_resource=screen.shared ?
        rr_import(&resources,d,screen.shared,(size_t)d.pitch*d.height) : rr_acquire(&resources,d,0);
    const rr_image_t *back=rr_get(&resources,back_resource);
    if(!back) {
        rr_trim(&resources);
        errno=ENOMEM;
        return -1;
    }
    screen.back=back->data;
    render_title_canvas(malloc((size_t)SCREEN_W * TITLE_H * 4));
    if(mode->optimized) {
        output_begin();
        memset(screen.back, 0, back->bytes);
        uint8_t *target = output_direct_target();
        if(target) memset(target, 0, screen.fb.size);
        else output_present(screen.back, (gui_rect_t){0, 0, SCREEN_W, SCREEN_H}, 1);
        output_end();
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

const render_device_t render_software_device={
    .name="software",.init=software_init,.close=software_close,
    .begin=software_begin,.begin_region=software_region,.acquire=software_acquire,
    .release=software_release,.record=software_record,.end_region=software_end_region,
    .try_direct=software_direct,.submit=software_submit,.wait=software_wait,
    .abort=software_abort
};
