#ifndef HEAP_ARCH_H
#define HEAP_ARCH_H
#include <types.h>

#ifndef HEAP_CACHE_LINE
#define HEAP_CACHE_LINE 64
#endif
#ifdef HEAP_PROFILE
uint64_t arch_heap_ticks(void);
#endif

// Each port supplies a permanent boot range, a CPU hint and paired region hooks.
typedef struct {
    void *base;
    size_t size;
} heap_region_t;

heap_region_t arch_heap_boot(void);
unsigned arch_heap_cpu(void);
heap_region_t arch_heap_acquire(size_t bytes);
void arch_heap_release(heap_region_t region);
#endif
