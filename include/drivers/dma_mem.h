#ifndef DRIVERS_DMA_MEM_H
#define DRIVERS_DMA_MEM_H

#include <types.h>

/*
 * Coherent DMA memory. dma_mask is the highest bus address the device can
 * address (inclusive). The returned CPU pointer is in the kernel direct map.
 * The allocation is physically contiguous and page aligned.
 */
typedef uint64_t dma_addr_t;

void *dma_alloc_coherent(size_t size, dma_addr_t dma_mask, dma_addr_t *dma_addr);
void dma_free_coherent(void *cpu_addr, size_t size);

/* Ordering between descriptor memory and MMIO doorbell accesses on x86-64. */
static inline void dma_wmb(void) {
    asm volatile("sfence" ::: "memory");
}

static inline void dma_rmb(void) {
    asm volatile("lfence" ::: "memory");
}

#endif
