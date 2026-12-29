#ifndef COMPOSITOR_RENDER_DEVICE_H
#define COMPOSITOR_RENDER_DEVICE_H
#include "scene_snapshot.h"
#include "output.h"

#define RENDER_MAX_IMAGES (MAX_SCENE_NODES+2)
#define RENDER_MAX_REGIONS 32
enum { RENDER_RES_SCENE=1u, RENDER_RES_TARGET=2u,
       RENDER_RES_OUTPUT=4u, RENDER_RES_READBACK=8u };
typedef enum {
    RENDER_PASS_CLEAR,RENDER_PASS_SCENE,RENDER_PASS_OVERLAY,
    RENDER_PASS_POINTER,RENDER_PASS_PRESENT,RENDER_PASS_READBACK
} render_pass_t;
typedef struct {
    int visible,x,y;
    int resize_edges; // directional cursor, RESIZE_* bits
    render_image_id drag_image;
    int drag_x,drag_y;
    gui_rect_t badge;
    uint32_t badge_color;
    uint16_t badge_rows[16];
} render_pointer_t;
typedef struct {
    const scene_node_t *nodes;
    const span_t *spans;
    unsigned count;
    int culled,capture,full;
    unsigned region_count;
    gui_rect_t regions[RENDER_MAX_REGIONS];
    render_image_t images[RENDER_MAX_IMAGES];
    render_image_id direct_image;
    gui_rect_t resize_outline,snap_outline;
    render_pointer_t pointer;
    uint32_t *readback; // synchronous capture destination, XRGB8888
} render_frame_t;
typedef uint64_t render_ticket_t;

/* A backend receives immutable frame data. It can record CPU work or GPU
 * commands. All borrowed data stays valid until wait() or abort() returns.
 * begin/record/submit may fail; abort must drain or cancel outstanding work.
 * wait MUST retire all references even on error (including device loss).
 * Positive values are reserved for try_direct(): 1 handled, 0 fallback.
 * Resource release ends logical use only; GPU implementations defer physical
 * destruction until completion. One frame in flight in the current core. */
typedef struct {
    const char *name;
    int (*init)(const render_output_info_t *mode);
    void (*close)(void);
    int (*begin)(const render_frame_t *frame);
    int (*begin_region)(const render_frame_t *frame,gui_rect_t region);
    int (*acquire)(unsigned resource);
    void (*release)(unsigned resource);
    int (*record)(render_pass_t pass);
    void (*end_region)(void);
    int (*try_direct)(const render_frame_t *frame); // optional
    int (*submit)(render_ticket_t *ticket);
    int (*wait)(render_ticket_t ticket);
    void (*abort)(void);
} render_device_t;

int render_device_validate(const render_device_t *d);
int render_pipeline_execute(const render_device_t *d,const render_frame_t *f);
const render_image_t *render_frame_image(const render_frame_t *f,render_image_id id);
extern const render_device_t render_software_device;
#endif
