/* Scene topology and geometry, independent of occlusion and rendering.
 * A snapshot is built in stacking order: each parent owns an ordered child
 * list, while roots belong to the existing compositor layers. */
#include "compositor.h"

typedef struct {
    int first[MAX_WINDOWS], last[MAX_WINDOWS], next[MAX_WINDOWS];
    int root_first[LAYER_COUNT], root_last[LAYER_COUNT];
} scene_tree_t;

static void append(int *first, int *last, int *next, int i) {
    if(*last >= 0) next[*last] = i;
    else *first = i;
    *last = i;
}

static void build_tree(scene_tree_t *tree) {
    for(int i = 0; i < desk.capacity; i++)
        tree->first[i] = tree->last[i] = tree->next[i] = -1;
    for(int i = 0; i < LAYER_COUNT; i++)
        tree->root_first[i] = tree->root_last[i] = -1;
    for(int k = 0; k < desk.count; k++) {
        int i = desk.order[k];
        const window_t *w = &desk.win[i];
        if(!w->used) continue;
        if(w->role == GUI_ROLE_SUBSURFACE) {
            int p = w->parent;
            if(p >= 0 && p < desk.capacity && desk.win[p].used)
                append(&tree->first[p], &tree->last[p], tree->next, i);
        } else {
            int layer = window_layer(w->role);
            if(layer >= 0)
                append(&tree->root_first[layer], &tree->root_last[layer], tree->next, i);
        }
    }
}

int scene_has_children(void) {
    for(int k = 0; k < desk.count; k++)
        if(desk.win[desk.order[k]].role == GUI_ROLE_SUBSURFACE)
            return 1;
    return 0;
}

/* Children use destination-space offsets and clip to all ancestors.
 * Only roots need the full policy visibility test: a child of a collected
 * parent is shown unless it is itself hidden or lacks a committed buffer. */
static void collect_node(const scene_tree_t *tree, scene_node_t *out, int *count,
                         int i, int layer, const scene_node_t *parent) {
    const window_t *w = &desk.win[i];
    if(*count >= MAX_WINDOWS ||
       (parent ? (!w->used || w->minimized || w->dismissed || w->front < 0)
               : !window_drawn(w))) return;
    gui_rect_t source = scene_source(w);
    int ox = w->x, oy = w->y, dw = source.w, dh = source.h;
    if(parent) {
        ox += parent->origin_x; oy += parent->origin_y;
        if(w->dst_w) { dw = w->dst_w; dh = w->dst_h; }
    }
    int x0 = ox, y0 = oy, x1 = ox + dw, y1 = oy + dh;
    if(w->affine_set) {
        span_t b;
        if(!affine_bounds(w,dw,dh,&b)) return;
        x0=ox+b.x0; y0=oy+b.y0; x1=ox+b.x1; y1=oy+b.y1;
    }
    if(parent) {
        if(x0 < parent->x) x0 = parent->x;
        if(y0 < parent->y) y0 = parent->y;
        if(x1 > parent->x + parent->w) x1 = parent->x + parent->w;
        if(y1 > parent->y + parent->h) y1 = parent->y + parent->h;
        if(x0 >= x1 || y0 >= y1) return;
    }
    int pos = (*count)++;
    scene_node_t *n = &out[pos];
    *n = (scene_node_t){.index=i, .layer=layer, .order_pos=pos,
        .x=x0, .y=y0, .w=x1-x0, .h=y1-y0, .origin_x=ox, .origin_y=oy,
        .dst_w=dw, .dst_h=dh, .opaque=!w->affine_set && window_opaque(w), .source=source};
    if(!w->affine_set && !n->opaque && w->filter != GUI_FILTER_LINEAR && (!w->opacity_set || w->opacity == 255))
        for(int k=0; k<w->opaque_region_count; k++) {
            span_t rect;
            if(scene_map_rect(w, n, w->opaque_regions[k], &rect))
                n->cover[n->cover_count++] = rect;
        }
    for(int child = tree->first[i]; child >= 0; child = tree->next[child])
        collect_node(tree, out, count, child, layer, n);
}

int scene_collect(scene_node_t out[MAX_WINDOWS]) {
    scene_tree_t tree;
    build_tree(&tree);
    int count = 0;
    for(int layer = 0; layer < LAYER_COUNT; layer++)
        for(int i = tree.root_first[layer]; i >= 0; i = tree.next[i])
            collect_node(&tree, out, &count, i, layer, NULL);
    return count;
}
