/*
 * compositor_scene.c: geometry-only scene visibility planner.
 * The compositor supplies ordered window geometry; this module computes
 * non-overlapping visible spans without depending on renderer state.
 */
#include <stdint.h>
#include "compositor_internal.h"

static int scene_add_span_internal(compositor_scene_node_t *node, int x0, int y0, int x1, int y1) {
    if(x0 >= x1 || y0 >= y1) return 1;
    if(node->span_count >= COMPOSITOR_SCENE_MAX_SPANS) return 0;
    compositor_composition_span_t *span = &node->spans[node->span_count++];
    span->x0 = x0; span->y0 = y0; span->x1 = x1; span->y1 = y1;
    return 1;
}

void compositor_scene_build_node(compositor_scene_node_t *node,
                                 const compositor_scene_node_t *nodes,
                                 int node_count, int screen_width, int screen_height) {
    int x0 = node->x, y0 = node->y, x1 = node->x + node->w, y1 = node->y + node->h;
    if(x0 < 0) x0 = 0;
    if(y0 < 0) y0 = 0;
    if(x1 > screen_width) x1 = screen_width;
    if(y1 > screen_height) y1 = screen_height;
    node->x0=x0; node->y0=y0; node->x1=x1; node->y1=y1;
    node->span_count = 0;
    if(x0 >= x1 || y0 >= y1) return;

    int edges[2 * COMPOSITOR_SCENE_MAX_NODES + 2], edge_count = 0;
    edges[edge_count++] = y0; edges[edge_count++] = y1;
    for(int n = 0; n < node_count; n++) {
        const compositor_scene_node_t *other = &nodes[n];
        if(other == node || other->layer < node->layer ||
           (other->layer == node->layer && other->order_pos <= node->order_pos))
            continue;
        if(other->x >= x1 || other->x + other->w <= x0 ||
           other->y >= y1 || other->y + other->h <= y0) continue;
        int a = other->y > y0 ? other->y : y0;
        int b = other->y + other->h < y1 ? other->y + other->h : y1;
        if(a > y0 && a < y1) edges[edge_count++] = a;
        if(b > y0 && b < y1) edges[edge_count++] = b;
    }
    for(int i = 1; i < edge_count; i++) {
        int v = edges[i], j = i;
        while(j && edges[j-1] > v) { edges[j] = edges[j-1]; j--; }
        edges[j] = v;
    }
    int unique = 0;
    for(int i = 0; i < edge_count; i++)
        if(!unique || edges[i] != edges[unique-1]) edges[unique++] = edges[i];

    for(int e = 0; e + 1 < unique; e++) {
        int band_y0 = edges[e], band_y1 = edges[e+1];
        if(band_y0 >= band_y1) continue;
        int starts[COMPOSITOR_SCENE_MAX_NODES], ends[COMPOSITOR_SCENE_MAX_NODES], count = 0;
        for(int n = 0; n < node_count; n++) {
            const compositor_scene_node_t *other = &nodes[n];
            if(other == node || other->layer < node->layer ||
               (other->layer == node->layer && other->order_pos <= node->order_pos))
                continue;
            if(other->y > band_y0 || other->y + other->h < band_y1) continue;
            int a = other->x > x0 ? other->x : x0;
            int b = other->x + other->w < x1 ? other->x + other->w : x1;
            if(a >= b) continue;
            int pos = count;
            while(pos > 0 && starts[pos-1] > a) {
                starts[pos] = starts[pos-1]; ends[pos] = ends[pos-1]; pos--;
            }
            starts[pos] = a; ends[pos] = b; count++;
        }
        int cursor = x0;
        for(int n = 0; n < count; n++) {
            int a = starts[n], b = ends[n];
            if(a < cursor) a = cursor;
            if(b <= cursor) continue;
            if(a > cursor && !scene_add_span_internal(node,cursor,band_y0,a,band_y1)) {
                node->span_count = 0; scene_add_span_internal(node,x0,y0,x1,y1); return;
            }
            if(b > cursor) cursor = b;
            if(cursor >= x1) break;
        }
        if(cursor < x1 && !scene_add_span_internal(node,cursor,band_y0,x1,band_y1)) {
            node->span_count = 0; scene_add_span_internal(node,x0,y0,x1,y1); return;
        }
    }
}


/* SceneGraph cache ownership and lifecycle. Window enumeration and signature
 * generation remain in compositor.c; this module owns cached geometry/spans. */
static compositor_scene_node_t scene_cache_nodes[COMPOSITOR_SCENE_MAX_NODES];
static int scene_cache_node_count;
static int scene_cache_node_peak;
static uint64_t scene_cache_signature;
static uint64_t scene_cache_rebuild_count, scene_cache_hit_count;
static uint64_t composition_cache_rebuild_count, composition_cache_hit_count;
static int scene_cache_is_valid;

int compositor_scene_cache_begin(uint64_t signature) {
    if(scene_cache_is_valid && scene_cache_signature == signature) {
        scene_cache_hit_count++;
        composition_cache_hit_count++;
        return 0;
    }
    scene_cache_node_count = 0;
    scene_cache_signature = signature;
    return 1;
}

void compositor_scene_cache_add_node(const compositor_scene_node_t *node) {
    if(!node || scene_cache_node_count >= COMPOSITOR_SCENE_MAX_NODES) return;
    compositor_scene_node_t *dst = &scene_cache_nodes[scene_cache_node_count++];
    *dst = *node;
    dst->span_count = 0;
}

void compositor_scene_cache_finish(int screen_width, int screen_height) {
    for(int n = 0; n < scene_cache_node_count; n++)
        compositor_scene_build_node(&scene_cache_nodes[n], scene_cache_nodes,
                                    scene_cache_node_count, screen_width, screen_height);
    if(scene_cache_node_count > scene_cache_node_peak)
        scene_cache_node_peak = scene_cache_node_count;
    scene_cache_is_valid = 1;
    scene_cache_rebuild_count++;
    composition_cache_rebuild_count++;
}

void compositor_scene_cache_invalidate(int clear_nodes) {
    scene_cache_is_valid = 0;
    if(clear_nodes) scene_cache_node_count = 0;
}

const compositor_scene_node_t *compositor_scene_cache_nodes(int *node_count) {
    if(node_count) *node_count = scene_cache_node_count;
    return scene_cache_nodes;
}

void compositor_scene_cache_get_stats(compositor_scene_cache_stats_t *stats) {
    if(!stats) return;
    stats->node_count = scene_cache_node_count;
    stats->node_peak = scene_cache_node_peak;
    stats->scene_rebuilds = scene_cache_rebuild_count;
    stats->scene_hits = scene_cache_hit_count;
    stats->composition_rebuilds = composition_cache_rebuild_count;
    stats->composition_hits = composition_cache_hit_count;
}
