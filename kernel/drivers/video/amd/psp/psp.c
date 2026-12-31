#include "amd_internal.h"
#include <drivers/dma_mem.h>
#include <mm/kheap.h>
#include <shared/string.h>

/* Stage the structurally validated SDMA payload in host-owned memory.
 * NOT a PSP command or authenticated image. No mailbox, TMR or upload. */
int amd_psp_stage_sdma(amd_gpu_t *gpu) {
    if(gpu->psp.cpu || !gpu->asic->sdma_firmware)
        return -1;
    uint8_t *image;
    uint32_t size;
    amd_fw_info_t info;
    gpu->sdma_fw_state = amd_firmware_read(gpu->asic->sdma_firmware, &image, &size, &info);
    if(gpu->sdma_fw_state != AMD_FW_VALID)
        return -1;
    if(amd_sdma_fw_parse(image,size,&info)<0) {
        gpu->sdma_fw_state=AMD_FW_INVALID;
        gpu->sdma_fw=(amd_fw_info_t){0};
        kfree(image);
        return -1;
    }
    gpu->sdma_fw = info;
    uint64_t dma;
    void *cpu = amd_dma_alloc(&gpu->gart.allocator,info.payload_size, AMD_GFX9_DMA_MASK, &dma);
    if(!cpu) {
        kfree(image);
        return -1;
    }
    memcpy(cpu, image + info.payload_offset, info.payload_size);
    kfree(image);
    gpu->psp = (amd_psp_staging_t) { .cpu = cpu, .dma = dma, .size = info.payload_size, .allocator = gpu->gart.allocator };
    return 0;
}

void amd_psp_fini(amd_psp_staging_t *psp) {
    if(!psp)
        return;
    if(psp->cpu && amd_dma_free(&psp->allocator,psp->cpu,psp->size,psp->dma)<0)return;
    *psp = (amd_psp_staging_t) {0};
}
