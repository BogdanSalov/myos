/*
 * Which part of each window can be seen: the contents of the windows above it
 * are taken away, the rest becomes non-overlapping rectangles (spans). Kept
 * until a window moves, appears or goes
 */

#include <stdlib.h>
#include <string.h>
#include "compositor.h"

static scene_node_t nodes[MAX_SCENE_NODES], now[MAX_SCENE_NODES];
static int node_count = -1;             // -1: nothing kept
static span_t *spans;                   // of all nodes
static uint32_t span_count, span_size;
static int out_of_memory;
#define MAX_SCENE_SPANS 65536u

static void add_span(scene_node_t *node, int x0, int y0, int x1, int y1) {
    if(out_of_memory) return;
    if(span_count >= MAX_SCENE_SPANS) { out_of_memory = 1; return; }
    if(span_count == span_size) {
        uint32_t size = span_size ? span_size * 2 : 256;
        span_t *p = realloc(spans, size * sizeof(*p));
        if(!p) {
            out_of_memory = 1;
            return;
        }
        spans = p;
        span_size = size;
    }
    spans[span_count++] = (span_t){x0, y0, x1, y1};
    node->count++;
}

/* Bound additional coverage work. Skipping excess hints is conservative;
 * retain whole opaque surfaces first. */
#define MAX_OCCLUDERS (2 * MAX_SCENE_NODES)
typedef struct { span_t rect; int order; } occluder_t;
static occluder_t occluders[MAX_OCCLUDERS];
static int occluder_count;

static void collect_occluders(void) {
    occluder_count = 0;
    for(int i=0; i<node_count; i++) {
        const scene_node_t *n = &nodes[i];
        if(n->opaque)
            occluders[occluder_count++] = (occluder_t){
                {n->x,n->y,n->x+n->w,n->y+n->h}, n->order_pos};
    }
    for(int i=node_count-1; i>=0 && occluder_count<MAX_OCCLUDERS; i--)
        for(int j=0; j<nodes[i].cover_count && occluder_count<MAX_OCCLUDERS; j++)
            occluders[occluder_count++] = (occluder_t){nodes[i].cover[j],nodes[i].order_pos};
}

static void build_node(scene_node_t *node) {
    int x0 = node->x, y0 = node->y, x1 = node->x + node->w, y1 = node->y + node->h;
    if(x0 < 0) x0 = 0;
    if(y0 < 0) y0 = 0;
    if(x1 > SCREEN_W) x1 = SCREEN_W;
    if(y1 > SCREEN_H) y1 = SCREEN_H;
    node->first = span_count;
    node->count = 0;
    if(x0 >= x1 || y0 >= y1) return;

    int edges[2 * MAX_OCCLUDERS + 2], edge_count = 0;
    edges[edge_count++] = y0; edges[edge_count++] = y1;
    for(int n = 0; n < occluder_count; n++) {
        const span_t *other = &occluders[n].rect;
        if(occluders[n].order <= node->order_pos) continue;
        if(other->x0 >= x1 || other->x1 <= x0 ||
           other->y0 >= y1 || other->y1 <= y0) continue;
        int a = other->y0 > y0 ? other->y0 : y0;
        int b = other->y1 < y1 ? other->y1 : y1;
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
        int starts[MAX_OCCLUDERS], ends[MAX_OCCLUDERS], count = 0;
        for(int n = 0; n < occluder_count; n++) {
            const span_t *other = &occluders[n].rect;
            if(occluders[n].order <= node->order_pos) continue;
            if(other->y0 > band_y0 || other->y1 < band_y1) continue;
            int a = other->x0 > x0 ? other->x0 : x0;
            int b = other->x1 < x1 ? other->x1 : x1;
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
            if(a > cursor)
                add_span(node, cursor, band_y0, a, band_y1);
            if(b > cursor) cursor = b;
            if(cursor >= x1) break;
        }
        if(cursor < x1)
            add_span(node, cursor, band_y0, x1, band_y1);
    }
}

static int same_place(const scene_node_t *a, const scene_node_t *b) {
    return a->kind==b->kind && a->node_id == b->node_id && a->index == b->index && a->layer == b->layer && a->order_pos == b->order_pos &&
           a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h &&
           a->origin_x == b->origin_x && a->origin_y == b->origin_y &&
           a->dst_w == b->dst_w && a->dst_h == b->dst_h && a->opaque == b->opaque &&
           a->source.x == b->source.x && a->source.y == b->source.y &&
           a->source.w == b->source.w && a->source.h == b->source.h &&
           a->cover_count == b->cover_count &&
           !memcmp(a->cover,b->cover,(size_t)a->cover_count*sizeof(a->cover[0]));
}

int scene_update(const scene_node_t **out) {
    int count = scene_collect(now);
    int same = count == node_count;
    for(int n = 0; same && n < count; n++)
        same = same_place(&now[n], &nodes[n]);
    *out = nodes;
    if(same) {
        /* Coverage can stay cached across a new front buffer, color/filter
         * state or title change, but frame payload must never stay stale. */
        for(int n=0;n<count;n++) {
            now[n].first=nodes[n].first;
            now[n].count=nodes[n].count;
            nodes[n]=now[n];
        }
        return count;
    }
    memcpy(nodes, now, count * sizeof(now[0]));
    node_count = count;
    span_count = 0;
    out_of_memory = 0;
    collect_occluders();
    for(int n = 0; n < count && !out_of_memory; n++)
        build_node(&nodes[n]);
    if(out_of_memory)
        node_count = -1;    // the caller draws the windows whole
    return node_count;
}

const span_t *scene_spans(const scene_node_t *node) {
    return node->count ? spans + node->first : NULL;
}

const span_t *scene_span_storage(void) { return spans; }
