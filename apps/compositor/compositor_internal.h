#ifndef COMPOSITOR_INTERNAL_H
#define COMPOSITOR_INTERNAL_H

#include <stdint.h>
#include <stddef.h>

#define PROFILE_WINDOW 256

/* Shared internal helpers between compositor translation units. */
const char *compositor_resolve_program(const char *name, char *out, size_t capacity);
uint64_t profile_now_ns(void);
uint64_t timing_percentile(const uint64_t *samples, uint32_t count, uint32_t percentile);

#define COMPOSITOR_SCENE_MAX_NODES 32
#define COMPOSITOR_SCENE_MAX_SPANS (2 * COMPOSITOR_SCENE_MAX_NODES + 2) * (COMPOSITOR_SCENE_MAX_NODES + 1)
typedef struct {
    int x0, y0, x1, y1;
} compositor_composition_span_t;
typedef struct {
    int index, layer, order_pos;
    int decorated, resizable;
    int x, y, w, h;
    int x0, y0, x1, y1;
    uint32_t span_count;
    compositor_composition_span_t spans[COMPOSITOR_SCENE_MAX_SPANS];
} compositor_scene_node_t;

void compositor_scene_build_node(compositor_scene_node_t *node,
                                  const compositor_scene_node_t *nodes,
                                  int node_count, int screen_width, int screen_height);


typedef struct {
    int node_count;
    int node_peak;
    uint64_t scene_rebuilds;
    uint64_t scene_hits;
    uint64_t composition_rebuilds;
    uint64_t composition_hits;
} compositor_scene_cache_stats_t;

int compositor_scene_cache_begin(uint64_t signature);
void compositor_scene_cache_add_node(const compositor_scene_node_t *node);
void compositor_scene_cache_finish(int screen_width, int screen_height);
void compositor_scene_cache_invalidate(int clear_nodes);
const compositor_scene_node_t *compositor_scene_cache_nodes(int *node_count);
void compositor_scene_cache_get_stats(compositor_scene_cache_stats_t *stats);

void compositor_damage_mark_full(void);
int compositor_damage_requires_full(void);
void compositor_damage_add_window(int x, int y, int width, int height,
                                   int decorated, int screen_width, int screen_height,
                                   int border, int title_height);
int compositor_damage_get_region(int screen_width, int screen_height,
                                 int *x0, int *y0, int *x1, int *y1);
void compositor_damage_complete(void);

#endif
