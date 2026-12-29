#ifndef COMPOSITOR_SCENE_SNAPSHOT_H
#define COMPOSITOR_SCENE_SNAPSHOT_H
#include <stdint.h>
#include <gui.h>
#include "scene_graph.h"

/* Renderer-facing frame data, no window_t or desktop policy dependency.
 * Pixel storage and title strings are borrowed under the synchronous
 * compositor dispatch contract. GPU backends will need retained resources. */
typedef struct {
    int x0, y0, x1, y1;
} span_t;
#define MAX_SCENE_NODES SG_CAPACITY
typedef struct {
    int kind;                  // SG_SURFACE or SG_RECT
    uint32_t rgb;              // graph-owned solid primitive
    sg_id node_id;              // retained graph identity
    int index, layer, order_pos; // adapter token, not a graph handle
    int x, y, w, h;             // clipped destination bounds
    int origin_x, origin_y, dst_w, dst_h, opaque;
    gui_rect_t source;         // crop in buffer coordinates
    const uint32_t *pixels;    // borrowed until the synchronous frame ends
    int stride, argb, opacity, transform, filter, affine_set;
    gui_affine_t affine;
    struct {
        int enabled, active, resizable, maximized, tiled, boxes;
        gui_rect_t frame;
        const char *title;      // borrowed for this frame
        int title_right, box_x[3];
    } decoration;
    int cover_count;
    span_t cover[GUI_SURFACE_REGIONS_MAX]; // extra opaque coverage, not a blit flag
    uint32_t first, count;      // its visible rectangles
} scene_node_t;

#endif
