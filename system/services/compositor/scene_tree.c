/* Window-policy adapter and geometry projection of the retained Scene Graph.
 * The graph is mutated at lifecycle/stacking changes, never rebuilt during
 * rendering. Layer groups are real graph nodes, not window objects. */
#include <string.h>
#include "compositor.h"

static scene_graph_t graph;
static sg_id layers[LAYER_COUNT+1], bindings[MAX_WINDOWS];
static int initialized;
typedef char graph_capacity_check[SG_CAPACITY>=MAX_WINDOWS+LAYER_COUNT+1 ? 1 : -1];

static void ensure_graph(void) {
    if(initialized) return;
    sg_init(&graph);
    for(int i=0;i<=LAYER_COUNT;i++) layers[i]=sg_create(&graph,SG_GROUP,(uint32_t)i);
    initialized=1;
}
void scene_graph_reset(void) {
    sg_init(&graph);
    for(int i=0;i<MAX_WINDOWS;i++) bindings[i]=0;
    initialized=0;
}
static sg_id parent_of(int i) {
    const window_t *w=&desk.win[i];
    if(w->role==GUI_ROLE_SUBSURFACE)
        return w->parent>=0 && w->parent<desk.capacity ? bindings[w->parent] : 0;
    int layer=window_layer(w->role);
    return layer>=0 ? layers[layer] : 0;
}
void scene_window_attach(int i) {
    ensure_graph();
    if(i<0 || i>=desk.capacity || !desk.win[i].used) return;
    if(!bindings[i]) bindings[i]=sg_create(&graph,SG_SURFACE,(uint32_t)i);
    sg_id id=bindings[i], parent=parent_of(i), before=0;
    if(!id) return; /* capacity invariant: one node per live window */
    if(!parent) { sg_unlink(&graph,id); return; }
    int pos=window_order_pos(i);
    if(pos<0) { sg_unlink(&graph,id); return; }
    for(int k=pos+1;k<desk.count;k++) {
        int other=desk.order[k];
        const sg_node_t *n=sg_get(&graph,bindings[other]);
        if(n && n->parent==parent) { before=n->id; break; }
    }
    sg_link(&graph,id,parent,before);
}
void scene_window_detach(int i) {
    if(i>=0 && i<MAX_WINDOWS && bindings[i]) sg_unlink(&graph,bindings[i]);
}
void scene_window_destroy(int i) {
    if(i<0 || i>=MAX_WINDOWS || !bindings[i]) return;
    if(!sg_destroy(&graph,bindings[i])) bindings[i]=0;
}
int scene_has_children(void) {
    if(!initialized) return 0;
    for(unsigned i=0;i<SG_CAPACITY;i++) {
        const sg_node_t *n=&graph.nodes[i];
        if(n->id && ((n->kind==SG_SURFACE && n->first) || n->kind==SG_RECT)) return 1;
    }
    return 0;
}

/* Reserve one graph node for every possible client window. Internal
 * primitives must never exhaust that reservation. */
sg_id scene_solid_create(gui_rect_t r,uint32_t rgb) {
    ensure_graph();
    unsigned solids=0;
    for(unsigned i=0;i<SG_CAPACITY;i++)
        if(graph.nodes[i].id && graph.nodes[i].kind==SG_RECT) solids++;
    if(solids>=SG_CAPACITY-MAX_WINDOWS-LAYER_COUNT-1) return 0;
    sg_id id=sg_create(&graph,SG_RECT,0);
    if(!id) return 0;
    if(sg_set_rect(&graph,id,r.x,r.y,r.w,r.h,rgb) ||
       sg_link(&graph,id,layers[LAYER_COUNT],0)) {
        sg_destroy(&graph,id);
        return 0;
    }
    damage_rect(r.x,r.y,r.w,r.h);
    return id;
}
int scene_solid_update(sg_id id,gui_rect_t r,uint32_t rgb) {
    const sg_node_t *n=sg_get(&graph,id);
    if(!n || n->kind!=SG_RECT) return -1;
    gui_rect_t old={n->x,n->y,n->w,n->h};
    if(sg_set_rect(&graph,id,r.x,r.y,r.w,r.h,rgb)) return -1;
    damage_rect(old.x,old.y,old.w,old.h);
    damage_rect(r.x,r.y,r.w,r.h);
    return 0;
}
int scene_solid_destroy(sg_id id) {
    const sg_node_t *n=sg_get(&graph,id);
    if(!n || n->kind!=SG_RECT) return -1;
    gui_rect_t old={n->x,n->y,n->w,n->h};
    if(sg_destroy(&graph,id)) return -1;
    damage_rect(old.x,old.y,old.w,old.h);
    return 0;
}

/* Children use destination-space offsets and clip to all ancestors.
 * Only roots need the full policy visibility test: a child of a collected
 * parent is shown unless it is itself hidden or lacks a committed buffer. */
static void collect_node(sg_id id, scene_node_t *out, int *count,
                         int layer, const scene_node_t *parent) {
    const sg_node_t *entry=sg_get(&graph,id);
    if(!entry || !entry->enabled) return;
    if(entry->kind==SG_GROUP) {
        for(sg_id child=entry->first;child;child=sg_get(&graph,child)->next)
            collect_node(child,out,count,layer,parent);
        return;
    }
    if(entry->kind==SG_RECT) {
        if(*count>=MAX_SCENE_NODES || entry->w<=0 || entry->h<=0) return;
        int pos=(*count)++;
        out[pos]=(scene_node_t){.kind=SG_RECT,.rgb=entry->rgb,.node_id=id,
            .index=-1,.layer=layer,.order_pos=pos,.x=entry->x,.y=entry->y,
            .w=entry->w,.h=entry->h,.opaque=1};
        return;
    }
    int i=(int)entry->payload;
    if(i<0 || i>=desk.capacity) return;
    const window_t *w = &desk.win[i];
    if(*count >= MAX_SCENE_NODES ||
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
        if(!affine_bounds(&w->affine,dw,dh,&b)) return;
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
    *n = (scene_node_t){.kind=SG_SURFACE,.node_id=id,.index=i,.layer=layer,.order_pos=pos,
        .x=x0,.y=y0,.w=x1-x0,.h=y1-y0,.origin_x=ox,.origin_y=oy,
        .dst_w=dw,.dst_h=dh,.opaque=!w->affine_set && window_opaque(w),.source=source,
        .image=(render_image_id)i+1,.stride=w->w,.argb=!!(w->flags & GUI_FLAG_ARGB),
        .opacity=w->opacity_set?w->opacity:255,.transform=w->transform,.filter=w->filter,
        .affine_set=w->affine_set,.affine=w->affine};
    if(window_decorated(w)) {
        n->decoration.enabled=1;
        n->decoration.active=window_popup_root(desk.focus)==i;
        n->decoration.resizable=window_resizable(w);
        n->decoration.maximized=w->maximized;
        n->decoration.tiled=w->tiled;
        n->decoration.boxes=window_boxes(w);
        n->decoration.frame=window_frame(w);
        memcpy(n->decoration.title,w->title,sizeof(n->decoration.title));
        n->decoration.title_right=n->decoration.boxes?window_box_x(w,n->decoration.boxes-1)-5:w->x+w->w-5;
        n->decoration.hover_button=-1;
        n->decoration.style=decoration_style(n->decoration.active,w->maximized || w->tiled);
        for(int k=0;k<n->decoration.boxes;k++)
            n->decoration.box_x[k]=window_box_x(w,k);
    }
    if(!w->affine_set && !n->opaque && w->filter != GUI_FILTER_LINEAR && (!w->opacity_set || w->opacity == 255))
        for(int k=0; k<w->opaque_region_count; k++) {
            span_t rect;
            if(scene_map_rect(n, w->opaque_regions[k], &rect))
                n->cover[n->cover_count++] = rect;
        }
    for(sg_id child=entry->first;child;child=sg_get(&graph,child)->next)
        collect_node(child,out,count,layer,n);
}


int scene_collect(scene_node_t out[MAX_SCENE_NODES]) {
    ensure_graph();
    int count=0;
    for(int layer=0;layer<=LAYER_COUNT;layer++)
        collect_node(layers[layer],out,&count,layer,0);
    if(input.grab<0 && input.drag<0 && input.sizing<0) {
        int part,hover=window_at(input.x,input.y,&part);
        if(hover>=0 && (part==AT_CLOSE || part==AT_MAX || part==AT_MIN))
            for(int n=0;n<count;n++) if(out[n].index==hover && out[n].decoration.enabled) {
                out[n].decoration.hover_button=part==AT_CLOSE?0:part==AT_MAX?1:
                    (out[n].decoration.resizable?2:1);
                break;
            }
    }
    return count;
}

int scene_image(const scene_node_t *n,render_image_t *out) {
    if(!n || !out || n->kind!=SG_SURFACE || n->index<0 ||
       n->index>=desk.capacity || n->image!=(render_image_id)n->index+1 ||
       bindings[n->index]!=n->node_id) return -1;
    const window_t *w=&desk.win[n->index];
    if(!w->used || w->front<0 || w->front>=GUI_BUFFERS) return -1;
    const buffer_t *b=&w->buf[w->front];
    if(!b->pixels) return -1;
    *out=(render_image_t){.id=n->image,.identity=n->node_id,
        .slot=(uint32_t)w->front,.revision=w->serial,.storage_id=b->storage_id,
        .width=(uint32_t)b->w,.height=(uint32_t)b->h,.pitch=(uint32_t)b->w*4,
        .format=n->argb?RENDER_ARGB8888:RENDER_XRGB8888,
        .host_data=b->pixels,.vmo=b->has_vmo?b->vmo:MX_HANDLE_INVALID};
    return 0;
}
