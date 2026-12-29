#ifndef COMPOSITOR_RENDER_RESOURCE_H
#define COMPOSITOR_RENDER_RESOURCE_H
#include <stddef.h>
#include <stdint.h>

/* CPU image storage, independent of window policy and render passes.
 * A lease owns one reference. Views borrow storage until the final release.
 * Imported storage is never freed or charged to the owned allocation budget. */
#define RR_CAPACITY 64
typedef uint32_t rr_id;
typedef struct {
    uint32_t width,height,pitch,bytes_per_pixel;
} rr_desc_t;
typedef struct {
    rr_id id;
    rr_desc_t desc;
    uint8_t *data;
    size_t bytes;
    unsigned refs;
    int owned,cacheable;
} rr_image_t;
typedef struct {
    rr_image_t images[RR_CAPACITY];
    uint32_t generations[RR_CAPACITY];
    size_t budget,allocated;
} rr_manager_t;
void rr_init(rr_manager_t *m,size_t budget);
int rr_close(rr_manager_t *m); /* fails while any lease remains */
rr_id rr_acquire(rr_manager_t *m,rr_desc_t desc,int cacheable);
rr_id rr_import(rr_manager_t *m,rr_desc_t desc,void *data,size_t bytes);
const rr_image_t *rr_get(const rr_manager_t *m,rr_id id);
int rr_retain(rr_manager_t *m,rr_id id);
int rr_release(rr_manager_t *m,rr_id id);
void rr_trim(rr_manager_t *m); /* discard idle owned storage */
#endif
