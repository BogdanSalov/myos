#include "amd_internal.h"

int amd_memory_discover(amd_gpu_t *gpu) {
    uint32_t mib;
    int r = gpu->asic->integrated ? amd_soc15_read(gpu, 0x0d20U, 0x00c3U, &mib) :
        amd_reg_read(gpu, gpu->asic->memsize_reg, &mib);
    if(r < 0 || !mib || mib > AMD_MAX_VRAM_MIB)
        return -1;
    gpu->vram_size = (uint64_t) mib << 20;
    uint64_t aperture = gpu->dev->bar[AMD_VRAM_BAR].size;
    gpu->visible_vram_size = aperture < gpu->vram_size ? aperture : gpu->vram_size;
    /* BAR2 is a doorbell aperture on these ASICs. Record only; no mapping. */
    const pci_bar_t *doorbells = &gpu->dev->bar[2];
    if(amd_memory_bar(doorbells, 4)) {
        gpu->doorbell_base = doorbells->addr;
        gpu->doorbell_size = doorbells->size;
    }
    amd_vram_init(&gpu->vram, gpu->vram_size);
    amd_gmc_v9_discover(gpu);
    return 0;
}
