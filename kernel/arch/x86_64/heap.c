#include <arch/x86_64/percpu.h>
#include <mm/heap_arch.h>
#include <mm/mm.h>
#include <mm/paging.h>

#ifdef HEAP_PROFILE
uint64_t arch_heap_ticks(void) {
    uint32_t lo, hi;
    asm volatile("lfence; rdtsc; lfence" : "=a"(lo), "=d"(hi) :: "memory");
    return ((uint64_t)hi << 32) | lo;
}
#endif

extern uint8_t kernel_end[];

heap_region_t arch_heap_boot(void) {
    uintptr_t start = ((uintptr_t)kernel_end + HEAP_CACHE_LINE - 1) & ~(uintptr_t)(HEAP_CACHE_LINE - 1);
    return (heap_region_t){(void *)start, start < KERNEL_SPACE_END ? KERNEL_SPACE_END - start : 0};
}

unsigned arch_heap_cpu(void) {
    return this_cpu_read(id);
}

heap_region_t arch_heap_acquire(size_t bytes) {
    if(!bytes || bytes > HHDM_SIZE || bytes > (size_t)-1 - (PAGE_SIZE - 1))
        return (heap_region_t){0};
    size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    if(pages > (uint32_t)-1)
        return (heap_region_t){0};
    void *phys = pages == 1 ? pmm_malloc() : pmm_malloc_contiguous(pages);
    if(!phys)
        return (heap_region_t){0};
    return (heap_region_t){PHYS_TO_VIRT(phys), pages * PAGE_SIZE};
}

void arch_heap_release(heap_region_t region) {
    pmm_free_range((void *)virt_to_phys(region.base), region.size / PAGE_SIZE);
}
