#ifndef VMA_INDEX_H
#define VMA_INDEX_H
#include <mm/mmap.h>
#include <proc/proc.h>
vm_area_t *vma_find(process_t *p, uint64_t addr);
uint64_t vma_gap(process_t *p, uint64_t hint, uint64_t len);
void vma_insert(process_t *p, vm_area_t *n);
void vma_invalidate(process_t *p);
#endif
