#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "render_resource.h"

#define SLOT_BITS 7u
#define SLOT_MASK ((1u<<SLOT_BITS)-1)
static int descriptor_bytes(rr_desc_t d,size_t *bytes) {
    if(!d.width || !d.height || d.bytes_per_pixel<1 || d.bytes_per_pixel>4 ||
       (uint64_t)d.width*d.bytes_per_pixel>d.pitch ||
       (uint64_t)d.pitch*d.height>SIZE_MAX) return 0;
    *bytes=(size_t)d.pitch*d.height;
    return 1;
}
static int same(rr_desc_t a,rr_desc_t b) {
    return a.width==b.width && a.height==b.height && a.pitch==b.pitch &&
           a.bytes_per_pixel==b.bytes_per_pixel;
}
void rr_init(rr_manager_t *m,size_t budget) {
    memset(m,0,sizeof(*m)); m->budget=budget;
}
static unsigned slot(rr_id id) { return (id&SLOT_MASK)-1u; }
const rr_image_t *rr_get(const rr_manager_t *m,rr_id id) {
    unsigned i=slot(id);
    return i<RR_CAPACITY && id && m->images[i].id==id &&
           m->images[i].refs ? &m->images[i] : NULL;
}
static rr_id activate(rr_manager_t *m,unsigned i) {
    uint32_t gen=(m->generations[i]+1u)&(UINT32_MAX>>SLOT_BITS);
    if(!gen) gen=1;
    m->generations[i]=gen;
    rr_image_t *r=&m->images[i];
    r->id=(gen<<SLOT_BITS)|(i+1); r->refs=1;
    return r->id;
}
static void discard(rr_manager_t *m,unsigned i) {
    rr_image_t *r=&m->images[i];
    if(r->owned) { free(r->data); m->allocated-=r->bytes; }
    memset(r,0,sizeof(*r));
}
void rr_trim(rr_manager_t *m) {
    for(unsigned i=0;i<RR_CAPACITY;i++)
        if(!m->images[i].refs && m->images[i].data) discard(m,i);
}
static int free_slot(rr_manager_t *m) {
    for(unsigned i=0;i<RR_CAPACITY;i++) if(!m->images[i].data) return (int)i;
    for(unsigned i=0;i<RR_CAPACITY;i++) if(!m->images[i].refs) {
        discard(m,i); return (int)i;
    }
    return -1;
}
rr_id rr_acquire(rr_manager_t *m,rr_desc_t d,int cacheable) {
    size_t bytes;
    if(!descriptor_bytes(d,&bytes) || bytes>m->budget) return 0;
    for(unsigned i=0;i<RR_CAPACITY;i++) {
        rr_image_t *r=&m->images[i];
        if(!r->refs && r->owned && same(r->desc,d)) {
            r->cacheable=!!cacheable;
            return activate(m,i);
        }
    }
    if(bytes>m->budget-m->allocated) rr_trim(m);
    if(bytes>m->budget-m->allocated) return 0;
    int i=free_slot(m);
    if(i<0) return 0;
    uint8_t *data=malloc(bytes);
    if(!data) { rr_trim(m); data=malloc(bytes); }
    if(!data) return 0;
    m->images[i]=(rr_image_t){.desc=d,.data=data,.bytes=bytes,.owned=1,.cacheable=!!cacheable};
    m->allocated+=bytes;
    return activate(m,(unsigned)i);
}
rr_id rr_import(rr_manager_t *m,rr_desc_t d,void *data,size_t bytes) {
    size_t required;
    if(!data || !descriptor_bytes(d,&required) || bytes<required) return 0;
    int i=free_slot(m);
    if(i<0) return 0;
    m->images[i]=(rr_image_t){.desc=d,.data=data,.bytes=required};
    return activate(m,(unsigned)i);
}
int rr_retain(rr_manager_t *m,rr_id id) {
    if(!rr_get(m,id) || m->images[slot(id)].refs==UINT_MAX) return -1;
    m->images[slot(id)].refs++;
    return 0;
}
int rr_release(rr_manager_t *m,rr_id id) {
    if(!rr_get(m,id)) return -1;
    rr_image_t *r=&m->images[slot(id)];
    if(--r->refs) return 0;
    r->id=0;
    if(!r->owned || !r->cacheable) discard(m,slot(id));
    return 0;
}
int rr_close(rr_manager_t *m) {
    for(unsigned i=0;i<RR_CAPACITY;i++) if(m->images[i].refs) return -1;
    rr_trim(m);
    return 0;
}
