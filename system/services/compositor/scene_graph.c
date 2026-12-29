#include <string.h>
#include "scene_graph.h"

#define SLOT_BITS 9u
#define SLOT_MASK ((1u<<SLOT_BITS)-1)
void sg_init(scene_graph_t *g) { memset(g,0,sizeof(*g)); }

static unsigned slot(sg_id id) { return (id&SLOT_MASK)-1u; }
const sg_node_t *sg_get(const scene_graph_t *g,sg_id id) {
    unsigned i=slot(id);
    return i<SG_CAPACITY && id && g->nodes[i].id==id ? &g->nodes[i] : 0;
}
static sg_node_t *get(scene_graph_t *g,sg_id id) {
    return sg_get(g,id) ? &g->nodes[slot(id)] : 0;
}

sg_id sg_create(scene_graph_t *g,int kind,uint32_t payload) {
    if(kind!=SG_GROUP && kind!=SG_SURFACE && kind!=SG_RECT) return 0;
    for(unsigned i=0;i<SG_CAPACITY;i++) if(!g->nodes[i].id) {
        uint32_t gen=(g->generation[i]+1u)&(UINT32_MAX>>SLOT_BITS);
        if(!gen) gen=1;
        g->generation[i]=gen;
        sg_id id=(gen<<SLOT_BITS)|(i+1);
        g->nodes[i]=(sg_node_t){.id=id,.kind=kind,.payload=payload,.enabled=1};
        g->count++;
        return id;
    }
    return 0;
}
int sg_unlink(scene_graph_t *g,sg_id id) {
    sg_node_t *n=get(g,id);
    if(!n) return -1;
    sg_node_t *p=get(g,n->parent),*prev=get(g,n->prev),*next=get(g,n->next);
    if(prev) prev->next=n->next;
    else if(p) p->first=n->next;
    if(next) next->prev=n->prev;
    else if(p) p->last=n->prev;
    n->parent=n->prev=n->next=0;
    return 0;
}
int sg_link(scene_graph_t *g,sg_id id,sg_id parent,sg_id before) {
    sg_node_t *n=get(g,id),*p=get(g,parent),*b=get(g,before);
    if(!n || !p || p->kind==SG_RECT || (before && (!b || b->parent!=parent))) return -1;
    if(before==id) return n->parent==parent ? 0 : -1;
    for(const sg_node_t *a=p;a;a=sg_get(g,a->parent))
        if(a->id==id) return -1;
    sg_unlink(g,id);
    sg_id prev=before ? b->prev : p->last;
    n->parent=parent; n->prev=prev; n->next=before;
    if(prev) get(g,prev)->next=id;
    else p->first=id;
    if(b) b->prev=id;
    else p->last=id;
    return 0;
}
int sg_destroy(scene_graph_t *g,sg_id id) {
    sg_node_t *n=get(g,id);
    if(!n || n->first) return -1;
    sg_unlink(g,id);
    memset(n,0,sizeof(*n)); g->count--;
    return 0;
}
int sg_enable(scene_graph_t *g,sg_id id,int enabled) {
    sg_node_t *n=get(g,id);
    if(!n) return -1;
    n->enabled=!!enabled;
    return 0;
}

int sg_set_rect(scene_graph_t *g,sg_id id,int32_t x,int32_t y,int32_t w,int32_t h,uint32_t rgb) {
    sg_node_t *n=get(g,id);
    if(!n || n->kind!=SG_RECT || w<=0 || h<=0 ||
       (int64_t)x+w>INT32_MAX || (int64_t)y+h>INT32_MAX) return -1;
    n->x=x; n->y=y; n->w=w; n->h=h; n->rgb=rgb&0xffffffu;
    return 0;
}
