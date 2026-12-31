#include "amd_memory.h"
#include <drivers/dma_mem.h>

#define PTE_VALID (1ULL << 0)
#define PTE_SYSTEM (1ULL << 1)
#define PTE_SNOOPED (1ULL << 2)
#define PTE_READABLE (1ULL << 5)
#define PTE_WRITEABLE (1ULL << 6)
#define PTE_MTYPE_UC (3ULL << 57)

/* GFX9 coherent system-page mapping, data only (no execute permission). */
int amd_gfx9_pte(uint64_t dma, int writable, uint64_t *out) {
    if(!out || !dma || (dma & (AMD_GPU_PAGE - 1)) ||
       dma > AMD_GFX9_DMA_MASK - (AMD_GPU_PAGE - 1))
        return -1;
    *out = dma | PTE_VALID | PTE_SYSTEM | PTE_SNOOPED | PTE_READABLE |
           PTE_MTYPE_UC | (writable ? PTE_WRITEABLE : 0);
    return 0;
}

int amd_gart_init(amd_gart_t *gart, uint64_t aperture) {
    if(!gart || gart->entries || !aperture || aperture > AMD_GART_BYTES ||
       (aperture & (AMD_GPU_PAGE - 1)))
        return -1;
    uint32_t pages = (uint32_t) (aperture / AMD_GPU_PAGE);
    uint64_t dma;
    uint64_t *p = amd_dma_alloc(&gart->allocator,(size_t) pages * sizeof(uint64_t),
                                    AMD_GFX9_DMA_MASK, &dma);
    if(!p)
        return -1;
    *gart = (amd_gart_t) { .allocator = gart->allocator, .entries = p, .dma = dma, .aperture = aperture,
                         .pages = pages };
    return 0;
}

void amd_gart_fini(amd_gart_t *gart) {
    if(!gart || gart->frozen)
        return;
    if(gart->entries && amd_dma_free(&gart->allocator,gart->entries,
        (size_t)gart->pages*sizeof(uint64_t),gart->dma)<0)return;
    *gart = (amd_gart_t) {0};
}

static int span(const amd_gart_t *gart, uint64_t offset, uint32_t pages) {
    return gart && !gart->frozen && gart->entries && gart->bound <= gart->pages && pages && !(offset & (AMD_GPU_PAGE - 1)) &&
           offset < gart->aperture && pages <= (gart->aperture - offset) / AMD_GPU_PAGE &&
           offset / AMD_GPU_PAGE < gart->pages && pages <= gart->pages - offset / AMD_GPU_PAGE;
}

int amd_gart_bind(amd_gart_t *gart, uint64_t offset, uint64_t dma, uint32_t pages, int writable) {
    uint64_t pte;
    if(!span(gart, offset, pages) || pages > gart->pages - gart->bound || amd_gfx9_pte(dma, writable, &pte) < 0 ||
       (uint64_t) pages * AMD_GPU_PAGE - 1 > AMD_GFX9_DMA_MASK - dma)
        return -1;
    uint32_t first = (uint32_t) (offset / AMD_GPU_PAGE);
    for(uint32_t i = 0; i < pages; i++)
        if(gart->entries[first + i])
            return -1;
    for(uint32_t i = 0; i < pages; i++) {
        /* The whole span was validated before touching any entry. */
        gart->entries[first + i] = pte + (uint64_t) i * AMD_GPU_PAGE;
    }
    gart->bound += pages;
    return 0;
}

int amd_gart_unbind(amd_gart_t *gart, uint64_t offset, uint32_t pages) {
    if(!span(gart, offset, pages) || pages > gart->bound)
        return -1;
    uint32_t first = (uint32_t) (offset / AMD_GPU_PAGE);
    for(uint32_t i = 0; i < pages; i++)
        if(!(gart->entries[first + i] & PTE_VALID))
            return -1;
    for(uint32_t i = 0; i < pages; i++)
        gart->entries[first + i] = 0;
    gart->bound -= pages;
    return 0;
}
