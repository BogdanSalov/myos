#include "amd_internal.h"

/* Reusable, synchronous transfer on the owned SDMA0 queue. The caller
 * owns both preallocated GART BOs and serializes submissions. No raw GPU
 * address or command buffer is accepted. Each transaction restores the
 * original halted queue before releasing the caller. */
enum amd_hw_status amd_sdma_copy_bo(amd_gpu_t *g,const amd_bo_t *src,uint64_t so,
                    const amd_bo_t *dst,uint64_t doff,uint64_t bytes){
    if(!g || !src || !dst || !bytes || g->hw_unsafe || !g->gart_active ||
       !g->gart.frozen || !g->sdma_fw_loaded || !g->tmr.active ||
       !g->sdma_test.prepared || !dst->writable)return AMD_HW_UNAVAILABLE;
    amd_sdma_test_t *t=&g->sdma_test;
    if(t->attempted && !t->restored)return AMD_HW_BUSY;
    uint64_t sv,dv,qv;
    if(amd_bo_gpu_address(g,src,so,bytes,&sv)<0 ||
       amd_bo_gpu_address(g,dst,doff,bytes,&dv)<0 ||
       amd_bo_gpu_address(g,&t->bo,0,AMD_SDMA_TEST_BYTES,&qv)<0 ||
       (sv<dv+bytes && dv<sv+bytes) ||
       (sv<qv+AMD_SDMA_TEST_BYTES && qv<sv+bytes) ||
       (dv<qv+AMD_SDMA_TEST_BYTES && qv<dv+bytes))return AMD_HW_UNAVAILABLE;
    /* A single ring accommodates up to 128 linear copy packets; split
     * large transfers at the hardware packet limit and fence each batch. */
    uint64_t done=0;
    while(done<bytes){
        if(t->sequence==0xffffffffU)return AMD_HW_UNAVAILABLE;
        t->attempted=t->submitted=t->completed=t->restored=0;
        if(amd_sdma_ring_init(&t->ring,t->bo.cpu,AMD_SDMA_RING_BYTES/4)<0)return AMD_HW_UNAVAILABLE;
        unsigned packets=0;
        while(done<bytes && packets<128){
            uint32_t n=(bytes-done>AMD_SDMA_COPY_MAX)?AMD_SDMA_COPY_MAX:(uint32_t)(bytes-done);
            if(amd_sdma_copy(&t->ring,sv+done,dv+done,n)<0)return AMD_HW_UNAVAILABLE;
            done+=n;packets++;
        }
        t->sequence++;
        if(amd_sdma_fence(&t->ring,t->fence_va,t->sequence)<0 ||
           amd_sdma_ring_pad(&t->ring,64)<0 ||
           amd_sdma_ring_config(qv,t->fence_va+8,AMD_SDMA_RING_BYTES,t->ring.write,&t->config)<0)
            return AMD_HW_UNAVAILABLE;
        enum amd_hw_status s=amd_sdma_execute(g,0);
        if(s!=AMD_HW_READY)return s;
    }
    return AMD_HW_READY;
}
