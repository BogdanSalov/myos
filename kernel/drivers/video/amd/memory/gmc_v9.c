#include "amd_internal.h"

/* Renoir/Lucienne MMHUB 1.x and GFXHUB 1.x, DWORD register indices. */
#define MMHUB_SEG0 0x1a000U
#define FB_BASE 0x082cU
#define FB_TOP 0x082dU
#define GC_SEG0 0x2000U
#define FB_OFFSET 0x096bU
#define FB_FIELD 0x00ffffffU

int amd_gmc_decode(uint32_t base, uint32_t top, uint32_t offset, amd_gmc_layout_t *out) {
    if(!out || base == 0xffffffffU || top == 0xffffffffU || offset == 0xffffffffU)
        return -1;
    uint64_t lo = (uint64_t) (base & FB_FIELD) << 24;
    uint64_t hi = ((uint64_t) (top & FB_FIELD) + 1) << 24;
    if(hi <= lo || hi - 1 > AMD_GFX9_MC_MASK)
        return -1;
    *out = (amd_gmc_layout_t) { .fb_base = lo, .fb_size = hi - lo,
        .fb_offset = (uint64_t) (offset & FB_FIELD) << 24, .valid = 1 };
    return 0;
}

void amd_gmc_v9_discover(amd_gpu_t *gpu) {
    gpu->gmc = (amd_gmc_layout_t) {0};
    if(gpu->asic->device != AMD_DEVICE_LUCIENNE)
        return;
    uint32_t base, top, offset;
    amd_gmc_layout_t layout;
    if(amd_soc15_read(gpu, MMHUB_SEG0, FB_BASE, &base) < 0 ||
       amd_soc15_read(gpu, MMHUB_SEG0, FB_TOP, &top) < 0 ||
       amd_soc15_read(gpu, GC_SEG0, FB_OFFSET, &offset) < 0 ||
       amd_gmc_decode(base, top, offset, &layout) < 0 ||
       layout.fb_size < gpu->vram_size)
        return;
    gpu->gmc = layout;
}
