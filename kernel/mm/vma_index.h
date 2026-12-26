#ifndef VMA_INDEX_H
#define VMA_INDEX_H
#include <mm/mmap.h>
vm_area_t *vma_find(aspace_t *as, uint64_t addr);
uint64_t vma_gap(aspace_t *as, uint64_t hint, uint64_t len);
void vma_insert(aspace_t *as, vm_area_t *n);
void vma_invalidate(aspace_t *as);
#endif
