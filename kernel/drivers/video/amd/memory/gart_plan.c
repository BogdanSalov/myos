#include "amd_memory.h"

/* GFX9 system-memory PDE: VALID | SYSTEM | SNOOPED. The root is a
 * physical DMA address plus flags, not a GPU virtual address. MyOS
 * coherent allocator uses cached, physically contiguous RAM. */
#define ROOT_FLAGS 7ULL
/* Prefer a low MC aperture for PSP12 and other firmware clients.
 * This is a placement policy, not a change to the GFX9 GPUVM VA width. */
#define VA_LIMIT (1ULL << 40)
#define ALIGN_4G (1ULL << 32)

int amd_gart_plan(uint64_t dma, uint64_t aperture, uint64_t fb_base,
                  uint64_t fb_size, amd_gart_plan_t *out) {
    if(!out)
        return -1;
    *out = (amd_gart_plan_t) {0};
    if(!dma || (dma & (AMD_GPU_PAGE - 1)) || !aperture ||
       aperture > AMD_GART_BYTES || (aperture & (AMD_GPU_PAGE - 1)) ||
       !fb_size || fb_base > AMD_GFX9_MC_MASK ||
       fb_size - 1 > AMD_GFX9_MC_MASK - fb_base)
        return -1;
    uint64_t table_size = aperture / AMD_GPU_PAGE * 8;
    if(dma > AMD_GFX9_DMA_MASK || table_size - 1 > AMD_GFX9_DMA_MASK - dma)
        return -1;
    uint64_t fb_end = fb_base + fb_size;
    uint64_t start = ALIGN_4G;
    if(start < fb_end && fb_base < start + aperture) {
        if(fb_end <= VA_LIMIT - ALIGN_4G)
            start = (fb_end + ALIGN_4G - 1) & ~(ALIGN_4G - 1);
        else if(fb_base >= aperture)
            start = 0;
        else
            return -1;
    }
    if(start > VA_LIMIT - aperture || (start < fb_end && fb_base < start + aperture))
        return -1;
    *out = (amd_gart_plan_t) { .root = dma | ROOT_FLAGS,
        .start = start, .end = start + aperture - 1, .valid = 1 };
    return 0;
}
