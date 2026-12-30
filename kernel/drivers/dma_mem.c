/*
 * Coherent DMA allocator for x86-64.
 *
 * x86 platforms supported by MyOS have hardware-coherent DMA caches. Pages
 * are therefore directly shared with devices; fences provide descriptor
 * ordering, while no explicit cache clean/invalidate is needed.
 */
#include <types.h>
#include <drivers/dma_mem.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <shared/errno.h>

int dma_map_direct(uint64_t phys, size_t size, dma_addr_t mask, dma_addr_t *bus) {
    if(!size || !bus)
        return -EINVAL;
    if(phys > mask || size - 1 > mask - phys)
        return -EFBIG;
    *bus = phys;
    return 0;
}

void *dma_alloc_coherent(size_t size, dma_addr_t dma_mask, dma_addr_t *dma_addr) {
    if(size == 0 || dma_addr == NULL || dma_mask < PAGE_SIZE - 1)
        return NULL;
    if(size > (size_t) (~(size_t) 0) - (PAGE_SIZE - 1))
        return NULL;

    size_t aligned = (size + PAGE_SIZE - 1) & ~((size_t) PAGE_SIZE - 1);
    size_t pages = aligned / PAGE_SIZE;
    if(pages > 0xFFFFFFFFUL)
        return NULL;

    void *phys = pmm_malloc_contiguous_below((uint32_t) pages, dma_mask);
    if(phys == NULL)
        return NULL;

    dma_addr_t bus;
    if(dma_map_direct((uint64_t)phys, aligned, dma_mask, &bus)) {
        for(size_t i = 0; i < pages; i++)
            pmm_free((void *) ((uint64_t)phys + i * PAGE_SIZE));
        return NULL;
    }

    void *cpu = PHYS_TO_VIRT(phys);
    memset(cpu, 0, aligned);
    *dma_addr = bus;
    return cpu;
}

void dma_free_coherent(void *cpu_addr, size_t size) {
    if(cpu_addr == NULL || size == 0)
        return;
    dma_addr_t phys = virt_to_phys(cpu_addr);
    if(phys & (PAGE_SIZE - 1))
        return;
    if(size > (size_t) (~(size_t) 0) - (PAGE_SIZE - 1))
        return;
    size_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    for(size_t i = 0; i < pages; i++)
        pmm_free((void *) (phys + i * PAGE_SIZE));
}
