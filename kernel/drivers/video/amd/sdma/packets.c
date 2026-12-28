#include "sdma.h"
#include "amd_memory.h"

static int span(uint64_t addr,uint32_t size) {
    return addr && size && addr<=AMD_GFX9_MC_MASK &&
        size-1<=AMD_GFX9_MC_MASK-addr;
}
/* GFX9 SDMA v4 linear packets. All values native LE on x86-64.
 * No indirect buffers, MMIO write packets or userspace input. */
int amd_sdma_write32(amd_sdma_ring_t *r,uint64_t dst,uint32_t value) {
    if((dst&3U) || !span(dst,4))return -1;
    uint32_t a[]={2,(uint32_t)dst,(uint32_t)(dst>>32),0,value};
    return amd_sdma_ring_push(r,a,5);
}
int amd_sdma_copy(amd_sdma_ring_t *r,uint64_t src,uint64_t dst,uint32_t bytes) {
    if(bytes>AMD_SDMA_COPY_MAX || !span(src,bytes) || !span(dst,bytes) ||
       (src<dst+bytes && dst<src+bytes))return -1;
    uint32_t a[]={1,bytes-1,0,(uint32_t)src,(uint32_t)(src>>32),
        (uint32_t)dst,(uint32_t)(dst>>32)};
    return amd_sdma_ring_push(r,a,7);
}
int amd_sdma_fence(amd_sdma_ring_t *r,uint64_t dst,uint32_t seq) {
    if(!seq || (dst&3U) || !span(dst,4))return -1;
    uint32_t a[]={5,(uint32_t)dst,(uint32_t)(dst>>32),seq};
    return amd_sdma_ring_push(r,a,4);
}
int amd_sdma_trap(amd_sdma_ring_t *r) {
    const uint32_t a[]={6,0};
    return amd_sdma_ring_push(r,a,2);
}
