/* Common graph construction and submission. No CPU pixel or window access. */
#include <errno.h>
#include "render_device.h"
#include "render_graph.h"

typedef struct { const render_device_t *device; } execution_t;
#define PASS_FN(name,op) static int name(void *c) { return ((execution_t *)c)->device->record(op); }
PASS_FN(clear,RENDER_PASS_CLEAR)
PASS_FN(scene,RENDER_PASS_SCENE)
PASS_FN(overlay,RENDER_PASS_OVERLAY)
PASS_FN(pointer,RENDER_PASS_POINTER)
PASS_FN(present,RENDER_PASS_PRESENT)
PASS_FN(readback,RENDER_PASS_READBACK)
static int acquire(void *c,unsigned r) { return ((execution_t *)c)->device->acquire(r); }
static void release(void *c,unsigned r) { ((execution_t *)c)->device->release(r); }

static render_graph_t display_graph,capture_graph;
static int ready;
static int build(render_graph_t *g,int capture) {
    rg_init(g,RENDER_RES_SCENE);
    if(rg_add(g,"clear",0,RENDER_RES_TARGET,clear)<0 ||
       rg_add(g,"scene",RENDER_RES_SCENE|RENDER_RES_TARGET,RENDER_RES_TARGET,scene)<0)
        return -EINVAL;
    if(capture) {
        if(rg_add(g,"readback",RENDER_RES_TARGET,RENDER_RES_READBACK,readback)<0) return -EINVAL;
    } else {
        if(rg_add(g,"overlay",RENDER_RES_TARGET,RENDER_RES_TARGET,overlay)<0 ||
           rg_add(g,"pointer",RENDER_RES_TARGET,RENDER_RES_TARGET,pointer)<0 ||
           rg_add(g,"present",RENDER_RES_TARGET,RENDER_RES_OUTPUT,present)<0) return -EINVAL;
    }
    return rg_compile(g) ? -EINVAL : 0;
}
int render_device_validate(const render_device_t *d) {
    return d && d->name && d->init && d->close && d->begin &&
           d->begin_region && d->acquire && d->release && d->record &&
           d->end_region && d->submit && d->wait && d->abort;
}
const render_image_t *render_frame_image(const render_frame_t *f,render_image_id id) {
    return id && id<RENDER_MAX_IMAGES && f->images[id].id==id ? &f->images[id] : 0;
}
int render_pipeline_execute(const render_device_t *d,const render_frame_t *f) {
    if(!render_device_validate(d) || !f || !f->region_count ||
       f->region_count>RENDER_MAX_REGIONS) return -EINVAL;
    if(!ready) {
        if(build(&display_graph,0) || build(&capture_graph,1)) return -EINVAL;
        ready=1;
    }
    int r=d->begin(f);
    if(r) goto failed;
    if(!f->capture && f->full && f->direct_image && d->try_direct) {
        r=d->try_direct(f);
        if(r<0) goto failed;
        if(r>0) goto submit;
    }
    execution_t e={d};
    for(unsigned n=0;n<f->region_count;n++) {
        r=d->begin_region(f,f->regions[n]);
        if(r) goto failed;
        r=rg_execute_resources(f->capture?&capture_graph:&display_graph,&e,acquire,release);
        d->end_region();
        if(r) goto failed;
    }
submit:;
    render_ticket_t ticket=0;
    r=d->submit(&ticket);
    if(r) goto failed;
    return d->wait(ticket);
failed:
    d->abort();
    return r;
}
