/* The only renderer frontend that reads desktop/input policy. Build one
 * immutable frame, execute the common graph, wait for completion, then let
 * the event loop dispatch client requests again. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "compositor.h"
#include "render_device.h"

static const render_device_t *device=&render_software_device;
static int opened;
static render_frame_t frame;
static scene_node_t fallback[MAX_SCENE_NODES];

static int project(render_frame_t *f) {
    int count=options.optimized && options.scene ? scene_update(&f->nodes) : -1;
    f->culled=count>=0;
    if(!f->culled) {
        count=scene_collect(fallback);
        f->nodes=fallback;
    }
    f->count=(unsigned)count;
    f->spans=f->culled?scene_span_storage():NULL;
    for(unsigned n=0;n<f->count;n++) {
        const scene_node_t *node=&f->nodes[n];
        if(node->kind!=SG_SURFACE) continue;
        if(!node->image || node->image>=RENDER_MAX_IMAGES ||
           scene_image(node,&f->images[node->image])) return -EINVAL;
    }
    return 0;
}
static void overlays(render_frame_t *f) {
    if(input.sizing>=0) {
        gui_rect_t r=input.size_preview;
        f->resize_outline=(gui_rect_t){r.x-BORDER,r.y-TITLE_H-BORDER,
            r.w+2*BORDER,r.h+TITLE_H+2*BORDER};
    }
    if(input.snap) f->snap_outline=input.snap_preview;
    render_pointer_t *p=&f->pointer;
    p->x=input.x; p->y=input.y;
    int part,under=window_at(input.x,input.y,&part);
    p->resize_edges=input.sizing>=0?input.size_edges:
        (under>=0 && part==AT_GRIP && input.grab<0 && input.drag<0 && !drag_active() ?
         window_resize_edges(&desk.win[under],input.x,input.y):0);
    p->visible=p->resize_edges || !(under>=0 && part==AT_CONTENT && desk.win[under].no_pointer && !drag_active());
    if(!p->visible) return;
    const buffer_t *b=drag_picture(&p->drag_x,&p->drag_y);
    if(b) {
        p->drag_image=RENDER_MAX_IMAGES-1;
        f->images[p->drag_image]=(render_image_t){.id=p->drag_image,
            .width=(uint32_t)b->w,.height=(uint32_t)b->h,.pitch=(uint32_t)b->w*4,
            .format=RENDER_XRGB8888,.host_data=b->pixels,.storage_id=b->storage_id,
            .vmo=b->has_vmo?b->vmo:MX_HANDLE_INVALID};
    }
    const uint16_t *rows;
    if(drag_badge(&p->badge,&p->badge_color,&rows) &&
       p->badge.h>0 && p->badge.h<=16 && p->badge.w>0 && p->badge.w<=16)
        memcpy(p->badge_rows,rows,(size_t)p->badge.h*sizeof(*rows));
    else p->badge=(gui_rect_t){0};
}
static render_image_id direct_candidate(const render_frame_t *f) {
    if(!f->full || f->resize_outline.w || f->snap_outline.w || scene_has_children()) return 0;
    int top=window_top();
    if(top<0) return 0;
    const window_t *w=&desk.win[top];
    if(!w->fullscreen || !window_opaque(w) || w->front<0 ||
       w->w!=SCREEN_W || w->h!=SCREEN_H || w->x || w->y) return 0;
    /* The top fullscreen surface covers everything below it. Only nodes
     * painted after it can invalidate the direct-copy/scanout candidate. */
    if(!f->count || f->nodes[f->count-1].index!=top) return 0;
    return render_frame_image(f,(render_image_id)top+1) ? (render_image_id)top+1 : 0;
}
int render_select(const render_device_t *candidate) {
    if(opened || !render_device_validate(candidate)) { errno=EINVAL; return -1; }
    device=candidate; return 0;
}
int render_init(int fd) {
    if(opened) { errno=EBUSY; return -1; }
    if(output_open(fd)<0) {
        printf("compositor: display backend: %s\n",strerror(errno)); return -1;
    }
    render_output_info_t mode={.width=screen.fb.width,.height=screen.fb.height,
        .capabilities=output_capabilities(),.optimized=options.optimized};
    if(mode.capabilities & OUTPUT_CPU_COPY) mode.cpu_layout=screen.fb;
    if(device->init(&mode)<0) {
        int saved=errno; output_close(); errno=saved; return -1;
    }
    opened=1; return 0;
}
void render_close(void) {
    if(opened) {
        output_drain_native(); // device must still exist while scanout retires
        device->close(); output_close(); opened=0;
    }
}
int render_compose(void) {
    if(!damage_pending()) return 0;
    /* Restacking or moving a window can change the cursor shape while the
     * pointer stands still. Include its entire old/new footprint. */
    damage_pointer(input.x,input.y);
    memset(&frame,0,sizeof(frame));
    frame.full=damage_is_full();
    if(frame.full) {
        frame.regions[0]=(gui_rect_t){0,0,SCREEN_W,SCREEN_H};
        frame.region_count=1;
    } else {
        const gui_rect_t *regions;
        int count=damage_regions(&regions);
        if(!count) return 0;
        if(count<0 || count>RENDER_MAX_REGIONS) return -EINVAL;
        frame.region_count=(unsigned)count;
        memcpy(frame.regions,regions,(size_t)count*sizeof(*regions));
    }
    int r=project(&frame);
    if(r) return r;
    overlays(&frame);
    frame.direct_image=direct_candidate(&frame);
    r=render_pipeline_execute(device,&frame);
    if(!r) damage_done();
    else damage_all(); // a partially executed frame must be fully repaired
    return r;
}
int render_capture(gui_rect_t r,uint32_t *pixels) {
    if(!pixels || r.x<0 || r.y<0 || r.w<=0 || r.h<=0 ||
       r.w>SCREEN_W || r.h>SCREEN_H || r.x>SCREEN_W-r.w || r.y>SCREEN_H-r.h)
        return -EINVAL;
    memset(&frame,0,sizeof(frame));
    frame.capture=1; frame.region_count=1; frame.regions[0]=r; frame.readback=pixels;
    int result=project(&frame);
    return result?result:render_pipeline_execute(device,&frame);
}
