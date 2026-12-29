#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* All resources remain CPU-owned. The explicit opt-in only prepares buffers;
 * no DMA engine or interrupt is enabled. Unwind partial failures in reverse. */
int amd_prepare_resources(amd_gpu_t *gpu) {
    if(gpu->asic->device != AMD_DEVICE_LUCIENNE || gpu->prepare_state)
        return -1;
    if(amd_lifecycle_move(gpu, AMD_LIFE_PREPARING) < 0)
        return -1;
    if(amd_vm_init(&gpu->vm, AMD_GART_BYTES) < 0 ||
       amd_gart_init(&gpu->gart, AMD_GART_BYTES) < 0 ||
       amd_ih_init(&gpu->ih) < 0)
        goto fail;

    /* Exercise the mapping path using a page we actually own, then unbind it. */
    uint64_t dma, offset;
    void *scratch = dma_alloc_coherent(AMD_GPU_PAGE, AMD_GFX9_DMA_MASK, &dma);
    if(!scratch)
        goto fail;
    int r = amd_vm_alloc(&gpu->vm, AMD_GPU_PAGE, AMD_GPU_PAGE, &offset);
    if(r == 0) {
        r = amd_gart_bind(&gpu->gart, offset, dma, 1, 1);
        if(r == 0)
            r = amd_gart_unbind(&gpu->gart, offset, 1);
        if(amd_vm_free(&gpu->vm, offset, AMD_GPU_PAGE) < 0)
            r = -1;
    }
    dma_free_coherent(scratch, AMD_GPU_PAGE);
    if(r < 0)
        goto fail;
    if(amd_lifecycle_move(gpu, AMD_LIFE_PREPARED) < 0)
        goto fail;
    gpu->prepare_state = 1;
    return 0;
fail:
    amd_release_resources(gpu);
    amd_lifecycle_move(gpu, AMD_LIFE_FAILED);
    gpu->prepare_state = -1;
    return -1;
}

void amd_release_resources(amd_gpu_t *gpu) {
    if(gpu->hw_unsafe || gpu->gart.frozen || gpu->sdma_test.attempted || gpu->ih_hw.vector || gpu->ih_hw.start_attempted)
        return; /* hardware state unknown; do not release referenced buffers */
    amd_sdma_release(gpu);
    if(gpu->hw_unsafe) return;
    amd_tmr_release(gpu);
    if(gpu->hw_unsafe) return;
    amd_psp_queue_release(gpu);
    amd_psp_fini(&gpu->psp);
    amd_ih_fini(&gpu->ih);
    amd_gart_fini(&gpu->gart);
    gpu->vm = (amd_vm_t) {0};
    gpu->gart_plan = (amd_gart_plan_t) {0};
    gpu->prepare_state = 0;
    if(gpu->lifecycle == AMD_LIFE_PREPARED)
        amd_lifecycle_move(gpu, AMD_LIFE_DISCOVERED);
}
