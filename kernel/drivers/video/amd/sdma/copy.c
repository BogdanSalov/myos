#include "amd_internal.h"

/* A synchronous copy between two GART BOs on the runtime queue. No raw GPU
 * address or command buffer is accepted from the caller. */
enum amd_hw_status amd_sdma_copy_bo(amd_gpu_t *g,const amd_bo_t *src,uint64_t so,
                    const amd_bo_t *dst,uint64_t doff,uint64_t bytes){
    uint64_t sv,dv;
    uint32_t seq;
    if(!g || !src || !dst || !dst->writable ||
       amd_bo_gpu_address(g,src,so,bytes,&sv)<0 ||
       amd_bo_gpu_address(g,dst,doff,bytes,&dv)<0)return AMD_HW_UNAVAILABLE;
    enum amd_hw_status s=amd_sdma_queue_copy(g,sv,dv,bytes,&seq);
    return s==AMD_HW_READY?amd_sdma_queue_wait(g,seq):s;
}
