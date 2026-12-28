#include "amd_memory.h"

/* Fixed-size, non-overlapping reservations. Never wrap an exclusive end. */
int amd_range_init(amd_range_pool_t *pool, uint64_t start, uint64_t size) {
    if(!pool || !size || size > ~(uint64_t) 0 - start)
        return -1;
    *pool = (amd_range_pool_t) { .region = {start, size} };
    return 0;
}

int amd_range_alloc(amd_range_pool_t *pool, uint64_t size, uint64_t align, uint64_t *out) {
    if(!pool || !out || !size || !align || (align & (align - 1)) ||
       !pool->region.size)
        return -1;
    unsigned slot = AMD_RANGE_SLOTS;
    for(unsigned i = 0; i < AMD_RANGE_SLOTS; i++)
        if(!pool->used[i].size) { slot = i; break; }
    if(slot == AMD_RANGE_SLOTS)
        return -1;
    uint64_t end = pool->region.start + pool->region.size;
    uint64_t pos = pool->region.start;
    /* Each collision advances past at least one existing reservation. */
    for(unsigned pass = 0; pass <= AMD_RANGE_SLOTS; pass++) {
        if(pos > ~(uint64_t) 0 - (align - 1))
            return -1;
        pos = (pos + align - 1) & ~(align - 1);
        if(pos > end || size > end - pos)
            return -1;
        uint64_t next = pos;
        for(unsigned i = 0; i < AMD_RANGE_SLOTS; i++) {
            amd_range_t r = pool->used[i];
            if(r.size && r.start < pos + size && pos < r.start + r.size &&
               r.start + r.size > next)
                next = r.start + r.size;
        }
        if(next == pos) {
            pool->used[slot] = (amd_range_t) {pos, size};
            *out = pos;
            return 0;
        }
        pos = next;
    }
    return -1;
}

int amd_range_free(amd_range_pool_t *pool, uint64_t start, uint64_t size) {
    if(!pool || !size)
        return -1;
    for(unsigned i = 0; i < AMD_RANGE_SLOTS; i++)
        if(pool->used[i].start == start && pool->used[i].size == size) {
            pool->used[i] = (amd_range_t) {0};
            return 0;
        }
    return -1;
}
