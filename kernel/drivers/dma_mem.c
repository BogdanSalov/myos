/*
 * Coherent DMA allocator for x86-64.
 *
 * x86 platforms supported by MyOS have hardware-coherent DMA caches. Pages
 * are therefore directly shared with devices; fences provide descriptor
 * ordering, while no explicit cache clean/invalidate is needed.
 */
#include <types.h>
#include <drivers/dma_mem.h>
#include <drivers/iommu.h>
#include <mm/kheap.h>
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
    uint64_t va = (uint64_t)cpu_addr;
    if(va < HHDM_BASE || va - HHDM_BASE >= HHDM_SIZE)
        return;
    dma_addr_t phys = va - HHDM_BASE;
    if(phys & (PAGE_SIZE - 1))
        return;
    if(size > (size_t) (~(size_t) 0) - (PAGE_SIZE - 1))
        return;
    size_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    if(pages > (HHDM_SIZE - phys) / PAGE_SIZE)
        return;
    for(size_t i = 0; i < pages; i++)
        pmm_free((void *) (phys + i * PAGE_SIZE));
}

void *dma_alloc_coherent_domain(iommu_domain_t *d, size_t size,
                                dma_addr_t mask, dma_addr_t *bus) {
    if(!d) return dma_alloc_coherent(size, mask, bus);
    if(!size || size > 4096ULL * PAGE_SIZE || !bus) return NULL;
    size_t n = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t pa;
    void *cpu = dma_alloc_coherent(size, ~(dma_addr_t)0, &pa);
    if(!cpu) return NULL;
    uint64_t *frames = kmalloc(n * sizeof(*frames));
    if(!frames) {
        dma_free_coherent(cpu, size);
        return NULL;
    }
    for(size_t i = 0; i < n; i++) frames[i] = pa + i * PAGE_SIZE;
    int err = iommu_domain_map(d, frames, n, mask, IOMMU_READ | IOMMU_WRITE, bus);
    kfree(frames);
    if(err) {
        /* Domain holds its own frame refs even on an invalidation timeout. */
        dma_free_coherent(cpu, size);
        return NULL;
    }
    return cpu;
}

int dma_free_coherent_domain(iommu_domain_t *d, void *cpu, size_t size, dma_addr_t bus) {
    if(!cpu || !size || size > ~(size_t)0 - (PAGE_SIZE - 1)) return -EINVAL;
    uint64_t va = (uint64_t)cpu;
    if(va < HHDM_BASE || va - HHDM_BASE >= HHDM_SIZE ||
       ((va | bus) & (PAGE_SIZE - 1))) return -EINVAL;
    uint64_t pa = va - HHDM_BASE;
    size_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    if(!pa || pages > (HHDM_SIZE - pa) / PAGE_SIZE) return -EINVAL;
    if(d) {
        if(pages > 4096 || pages > (~0ULL - bus) / PAGE_SIZE) return -EINVAL;
        /* Verify that the IOVA being released belongs to this CPU buffer,
         * before unmap can drop the domain's references. */
        for(size_t i = 0; i < pages; i++) {
            uint64_t mapped;
            if(iommu_domain_lookup(d, bus + i * PAGE_SIZE, &mapped, NULL) ||
               mapped != pa + i * PAGE_SIZE)
                return -EINVAL;
        }
        int err = iommu_domain_unmap(d, bus, pages);
        if(err) return err;
    } else if(bus != pa) return -EINVAL;
    dma_free_coherent(cpu, size);
    return 0;
}
