#ifndef DRIVERS_DMA_MEM_H
#define DRIVERS_DMA_MEM_H

#include <types.h>

/*
 * Coherent DMA memory. dma_mask is the highest bus address the device can
 * address (inclusive). The returned CPU pointer is in the kernel direct map.
 * The allocation is physically contiguous and page aligned.
 */
typedef uint64_t dma_addr_t;

/* Physical allocation for remapper-owned tables and host tests only.
 * Peripheral drivers must use the domain-backed API. */
int dma_map_direct(uint64_t phys, size_t size, dma_addr_t mask, dma_addr_t *bus);

void *dma_alloc_coherent(size_t size, dma_addr_t dma_mask, dma_addr_t *dma_addr);
void dma_free_coherent(void *cpu_addr, size_t size);

/* Ordering between descriptor memory and MMIO doorbell accesses on x86-64. */
static inline void dma_wmb(void) {
    asm volatile("sfence" ::: "memory");
}

static inline void dma_rmb(void) {
    asm volatile("lfence" ::: "memory");
}

/* Domain-aware coherent memory; caller serializes the domain and quiesces
 * DMA before free. A failed unmap retains the allocation. */
struct iommu_domain;
void *dma_alloc_coherent_domain(struct iommu_domain *d, size_t size,
                                dma_addr_t mask, dma_addr_t *bus);
int dma_free_coherent_domain(struct iommu_domain *d, void *cpu, size_t size,
                              dma_addr_t bus);

#endif
