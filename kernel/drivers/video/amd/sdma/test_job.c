#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* Four pages: commands, source, destination and fence/read-pointer area.
 * The GART entries are offline; never publish the ring or its wptr here. */
int amd_sdma_prepare(amd_gpu_t *g) {
    if(g->hw_unsafe || g->gart.frozen || g->prepare_state!=1 || !g->gart_plan.valid ||
       g->sdma_test.cpu || g->ih_hw.start_attempted)return -1;
    amd_sdma_test_t t={0};
    if(amd_vm_alloc(&g->vm,AMD_SDMA_TEST_BYTES,AMD_GPU_PAGE,&t.offset)<0)return -1;
    t.cpu=dma_alloc_coherent(AMD_SDMA_TEST_BYTES,AMD_GFX9_DMA_MASK,&t.dma);
    if(!t.cpu)goto free_range;
    if(amd_gart_bind(&g->gart,t.offset,t.dma,4,1)<0)goto free_dma;
    uint64_t va=g->gart_plan.start+t.offset;
    t.src_va=va+4096;t.dst_va=va+8192;t.fence_va=va+12288;
    t.sequence=1;
    if(amd_sdma_ring_init(&t.ring,t.cpu,AMD_SDMA_RING_BYTES/4)<0 ||
       amd_sdma_write32(&t.ring,t.src_va,AMD_SDMA_TEST_WORD)<0 ||
       amd_sdma_copy(&t.ring,t.src_va,t.dst_va,4)<0 ||
       amd_sdma_fence(&t.ring,t.fence_va,t.sequence)<0 ||
       amd_sdma_ring_pad(&t.ring,64)<0 ||
       amd_sdma_ring_config(va,t.fence_va+8,AMD_SDMA_RING_BYTES,t.ring.write,&t.config)<0)goto unbind;
    t.prepared=1;g->sdma_test=t;return 0;
unbind:
    amd_gart_unbind(&g->gart,t.offset,4);
free_dma:
    dma_free_coherent(t.cpu,AMD_SDMA_TEST_BYTES);
free_range:
    amd_vm_free(&g->vm,t.offset,AMD_SDMA_TEST_BYTES);
    return -1;
}
void amd_sdma_release(amd_gpu_t *g) {
    amd_sdma_test_t *t=&g->sdma_test;
    if(g->hw_unsafe || g->gart.frozen || !t->cpu)return;
    if(amd_gart_unbind(&g->gart,t->offset,4)<0){
        amd_quarantine(g);return;
    }
    if(amd_vm_free(&g->vm,t->offset,AMD_SDMA_TEST_BYTES)<0){
        amd_quarantine(g);return;
    }
    dma_free_coherent(t->cpu,AMD_SDMA_TEST_BYTES);
    *t=(amd_sdma_test_t){0};
}
/* 0 pending, 1 verified data, -1 inconsistent. Used by future submission
 * after observing the GPU fence; an offline test must stay pending. */
int amd_sdma_test_result(const amd_sdma_test_t *t) {
    if(!t || !t->prepared || !t->cpu || !t->sequence)return -1;
    volatile const uint32_t *p=t->cpu;
    uint32_t fence=p[3072];
    if(!fence)return 0;
    if(fence!=t->sequence)return -1;
    dma_rmb();
    return p[1024]==AMD_SDMA_TEST_WORD && p[2048]==AMD_SDMA_TEST_WORD ? 1:-1;
}
