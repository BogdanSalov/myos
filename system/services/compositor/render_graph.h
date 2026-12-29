#ifndef COMPOSITOR_RENDER_GRAPH_H
#define COMPOSITOR_RENDER_GRAPH_H
#include <stdint.h>

/* Backend-neutral bounded pass DAG. Resource bits identify logical images,
 * buffers or other frame data, not physical allocations. Insertion order
 * declares resource versions; explicit edges may add ordering constraints.
 * Imported resources have valid initial contents. */
#define RG_MAX_PASSES 32
typedef int (*rg_run_fn)(void *context);
typedef struct {
    const char *name;
    uint32_t reads,writes,after;
    rg_run_fn run;
} rg_pass_t;
typedef struct {
    rg_pass_t passes[RG_MAX_PASSES];
    uint32_t imported,dependencies[RG_MAX_PASSES];
    unsigned count,order[RG_MAX_PASSES];
    uint32_t begin[RG_MAX_PASSES],end[RG_MAX_PASSES]; // first/last scheduled resource use
    int compiled;
} render_graph_t;
enum { RG_OK=0,RG_INVALID=-1,RG_UNINITIALIZED=-2,RG_CYCLE=-3 };
void rg_init(render_graph_t *g,uint32_t imported);
int rg_add(render_graph_t *g,const char *name,uint32_t reads,uint32_t writes,rg_run_fn run);
int rg_depend(render_graph_t *g,unsigned pass,unsigned prerequisite);
int rg_compile(render_graph_t *g);
int rg_execute(const render_graph_t *g,void *context);
/* Hooks run once per used resource, identified by bit index. If acquisition
 * fails it must leave that resource unacquired. All successful acquisitions
 * are released even when a later acquisition or pass fails. */
typedef int (*rg_acquire_fn)(void *context,unsigned resource);
typedef void (*rg_release_fn)(void *context,unsigned resource);
int rg_execute_resources(const render_graph_t *g,void *context,
                         rg_acquire_fn acquire,rg_release_fn release);
#endif
