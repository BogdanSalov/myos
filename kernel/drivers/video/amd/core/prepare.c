#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* All resources remain CPU-owned. The explicit opt-in only prepares buffers;
 * no DMA engine or interrupt is enabled. Unwind partial failures in reverse. */
int amd_prepare_resources(amd_gpu_t *gpu) {
    if(gpu->asic->device != AMD_DEVICE_LUCIENNE || gpu->prepare_state)
        return -1;
    if(amd_lifecycle_move(gpu, AMD_LIFE_PREPARING) < 0)
        return -1;
    gpu->ih.allocator=gpu->gart.allocator;
    if(amd_vm_init(&gpu->vm, AMD_GART_BYTES) < 0 ||
       amd_gart_init(&gpu->gart, AMD_GART_BYTES) < 0 ||
       amd_ih_init(&gpu->ih) < 0)
        goto fail;

    /* Exercise the mapping path using a page we actually own, then unbind it. */
    amd_bo_t scratch={0};
    if(amd_bo_alloc(gpu,&scratch,AMD_GPU_PAGE,AMD_GPU_PAGE,1)<0 ||
       amd_bo_release(gpu,&scratch)<0)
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
    if(gpu->gfx_test.vm.frozen)return;
    amd_transfer_release(gpu);
    amd_screen_release(gpu);
    amd_sdma_queue_release(gpu);
    if(gpu->hw_unsafe)return;
    amd_graphics_release(gpu);
    if(gpu->hw_unsafe)return;
    amd_rlc_release(gpu);
    if(gpu->hw_unsafe)return;
    amd_mec_release(gpu);
    if(gpu->hw_unsafe)return;
    if(gpu->compute_context.ready && amd_context_destroy(&gpu->compute_context)<0){amd_quarantine(gpu);return;}
    amd_gfx_firmware_release(gpu);
    if(gpu->hw_unsafe)return;
    amd_gfx_release(gpu);
    if(gpu->hw_unsafe)return;
    amd_sdma_release(gpu);
    if(gpu->hw_unsafe) return;
    amd_tmr_release(gpu);
    if(gpu->hw_unsafe) return;
    amd_psp_queue_release(gpu);
    if(gpu->hw_unsafe || gpu->psp_queue.cpu)return;
    amd_psp_fini(&gpu->psp);
    if(gpu->psp.cpu || gpu->hw_unsafe)return;
    amd_ih_fini(&gpu->ih);
    if(gpu->ih.cpu || gpu->hw_unsafe)return;
    amd_gart_fini(&gpu->gart);
    if(gpu->gart.entries || gpu->hw_unsafe)return;
    gpu->vm = (amd_vm_t) {0};
    gpu->gart_plan = (amd_gart_plan_t) {0};
    gpu->prepare_state = 0;
    if(gpu->lifecycle == AMD_LIFE_PREPARED)
        amd_lifecycle_move(gpu, AMD_LIFE_DISCOVERED);
}
