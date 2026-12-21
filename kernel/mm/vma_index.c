#include "vma_index.h"
#define PAGE_MASK_LOW ((uint64_t)PAGE_SIZE - 1)

// Under mmap_lock. Only skip a proven gapless prefix, preserving first fit.
void vma_invalidate(process_t *p) {
    p->vma_recent = p->vma_prefix = NULL;
}

vm_area_t *vma_find(process_t *p, uint64_t addr) {
    vm_area_t *last = p->vma_recent;
    if(last && addr >= last->start && addr < last->end)
        return last;
    for(vm_area_t *a = p->mmaps; a && a->start <= addr; a = a->next)
        if(addr < a->end)
            return p->vma_recent = a;
    return NULL;
}

/**
 * A free range of len bytes: hint if it is free, else the first one that fits
 */
uint64_t vma_gap(process_t *p, uint64_t hint, uint64_t len) {
    if(hint >= MMAP_BASE && hint <= MMAP_END - len && !(hint & PAGE_MASK_LOW)) {
        int free = 1;
        for(vm_area_t *a = p->mmaps; a && free; a = a->next)
            if(a->start < hint + len && hint < a->end)
                free = 0;
        if(free)
            return hint;
    }
    vm_area_t *prefix = p->vma_prefix;
    uint64_t cand = prefix ? prefix->end : MMAP_BASE;
    for(vm_area_t *a = prefix ? prefix->next : p->mmaps; a; a = a->next) {
        if(a->start == (p->vma_prefix ? p->vma_prefix->end : MMAP_BASE))
            p->vma_prefix = a;
        if(cand + len <= a->start)
            break;
        if(a->end > cand)
            cand = a->end;
    }
    return (cand + len <= MMAP_END) ? cand : 0;
}

void vma_insert(process_t *p, vm_area_t *n) {
    vm_area_t *prefix = p->vma_prefix;
    vm_area_t **pp = prefix && prefix->end <= n->start ? &prefix->next : &p->mmaps;
    while(*pp && (*pp)->start < n->start)
        pp = &(*pp)->next;
    n->next = *pp;
    *pp = n;
    p->vma_count++;
    if(n->start == (prefix ? prefix->end : MMAP_BASE))
        p->vma_prefix = n;
}
