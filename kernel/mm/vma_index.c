#include "vma_index.h"
#define PAGE_MASK_LOW ((uint64_t)PAGE_SIZE - 1)

// Under mmap_lock. Only skip a proven gapless prefix, preserving first fit.
void vma_invalidate(aspace_t *as) {
    as->recent = as->prefix = NULL;
}

vm_area_t *vma_find(aspace_t *as, uint64_t addr) {
    vm_area_t *last = as->recent;
    if(last && addr >= last->start && addr < last->end)
        return last;
    for(vm_area_t *a = as->areas; a && a->start <= addr; a = a->next)
        if(addr < a->end)
            return as->recent = a;
    return NULL;
}

/**
 * A free range of len bytes: hint if it is free, else the first one that fits
 */
uint64_t vma_gap(aspace_t *as, uint64_t hint, uint64_t len) {
    if(hint >= MMAP_BASE && hint <= MMAP_END - len && !(hint & PAGE_MASK_LOW)) {
        int free = 1;
        for(vm_area_t *a = as->areas; a && free; a = a->next)
            if(a->start < hint + len && hint < a->end)
                free = 0;
        if(free)
            return hint;
    }
    vm_area_t *prefix = as->prefix;
    uint64_t cand = prefix ? prefix->end : MMAP_BASE;
    for(vm_area_t *a = prefix ? prefix->next : as->areas; a; a = a->next) {
        if(a->start == (as->prefix ? as->prefix->end : MMAP_BASE))
            as->prefix = a;
        if(cand + len <= a->start)
            break;
        if(a->end > cand)
            cand = a->end;
    }
    return (cand + len <= MMAP_END) ? cand : 0;
}

void vma_insert(aspace_t *as, vm_area_t *n) {
    vm_area_t *prefix = as->prefix;
    vm_area_t **pp = prefix && prefix->end <= n->start ? &prefix->next : &as->areas;
    while(*pp && (*pp)->start < n->start)
        pp = &(*pp)->next;
    n->next = *pp;
    *pp = n;
    as->count++;
    if(n->start == (prefix ? prefix->end : MMAP_BASE))
        as->prefix = n;
}
