/*
 * Which part of each window can be seen: the contents of the windows above it
 * are taken away, the rest becomes non-overlapping rectangles (spans). Kept
 * until a window moves, appears or goes
 */

#include <stdlib.h>
#include <string.h>
#include "compositor.h"

static scene_node_t nodes[MAX_WINDOWS];
static int node_count = -1;             // -1: nothing kept
static span_t *spans;                   // of all nodes
static uint32_t span_count, span_size;
static int out_of_memory;

static void add_span(scene_node_t *node, int x0, int y0, int x1, int y1) {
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

static void build_node(scene_node_t *node) {
    int x0 = node->x, y0 = node->y, x1 = node->x + node->w, y1 = node->y + node->h;
    if(x0 < 0) x0 = 0;
    if(y0 < 0) y0 = 0;
    if(x1 > SCREEN_W) x1 = SCREEN_W;
    if(y1 > SCREEN_H) y1 = SCREEN_H;
    node->first = span_count;
    node->count = 0;
    if(x0 >= x1 || y0 >= y1) return;

    int edges[2 * MAX_WINDOWS + 2], edge_count = 0;
    edges[edge_count++] = y0; edges[edge_count++] = y1;
    for(int n = 0; n < node_count; n++) {
        const scene_node_t *other = &nodes[n];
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
        int starts[MAX_WINDOWS], ends[MAX_WINDOWS], count = 0;
        for(int n = 0; n < node_count; n++) {
            const scene_node_t *other = &nodes[n];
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
    return a->index == b->index && a->layer == b->layer && a->order_pos == b->order_pos &&
           a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h;
}

int scene_update(const scene_node_t **out) {
    scene_node_t now[MAX_WINDOWS];
    int count = 0;
    for(int layer = 0; layer < LAYER_COUNT; layer++) {
        for(int k = 0; k < desk.count; k++) {
            const window_t *w = &desk.win[desk.order[k]];
            if(window_layer(w->role) == layer && window_drawn(w))
                now[count++] = (scene_node_t){ .index = desk.order[k], .layer = layer, .order_pos = k,
                                               .x = w->x, .y = w->y, .w = w->w, .h = w->h };
        }
    }
    int same = count == node_count;
    for(int n = 0; same && n < count; n++)
        same = same_place(&now[n], &nodes[n]);
    *out = nodes;
    if(same)
        return count;
    memcpy(nodes, now, count * sizeof(now[0]));
    node_count = count;
    span_count = 0;
    out_of_memory = 0;
    for(int n = 0; n < count; n++)
        build_node(&nodes[n]);
    if(out_of_memory)
        node_count = -1;    // the caller draws the windows whole
    return node_count;
}

const span_t *scene_spans(const scene_node_t *node) {
    return spans + node->first;
}
