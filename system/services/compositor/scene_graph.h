#ifndef COMPOSITOR_SCENE_GRAPH_H
#define COMPOSITOR_SCENE_GRAPH_H

#include <stdint.h>

/* Retained topology, independent of the desktop, IPC, window storage and
 * renderer. Handles are generation tagged; zero is invalid. A surface's
 * payload is an opaque adapter token, never a pointer into window storage. */
#define SG_CAPACITY 256
typedef uint32_t sg_id;
enum { SG_GROUP=1, SG_SURFACE=2 };
typedef struct {
    sg_id id,parent,first,last,prev,next;
    uint32_t payload;
    int kind,enabled;
} sg_node_t;
typedef struct {
    sg_node_t nodes[SG_CAPACITY];
    uint32_t generation[SG_CAPACITY];
    unsigned count;
} scene_graph_t;

void sg_init(scene_graph_t *g);
sg_id sg_create(scene_graph_t *g,int kind,uint32_t payload);
const sg_node_t *sg_get(const scene_graph_t *g,sg_id id);
int sg_link(scene_graph_t *g,sg_id id,sg_id parent,sg_id before);
int sg_unlink(scene_graph_t *g,sg_id id);
int sg_destroy(scene_graph_t *g,sg_id id); /* leaf only; explicit lifetime */
int sg_enable(scene_graph_t *g,sg_id id,int enabled);
#endif
