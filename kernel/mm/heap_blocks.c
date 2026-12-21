#include "heap_blocks.h"

// Logarithmic size classes, with a final catch-all bin.
unsigned block_bin(size_t size) {
    size_t units = size / HEAP_ALIGNMENT;
    unsigned bin = sizeof(unsigned long long) * 8 - 1 - __builtin_clzll(units | 1);
    return bin < HEAP_BINS ? bin : HEAP_BINS - 1;
}

static int in_range(heap_info_t *a, heap_header_t *h) {
    uintptr_t offset = (uintptr_t)h - (uintptr_t)a->start;
    return !(offset & HEAP_MASK) && a->size >= MIN_BLOCK && offset <= a->size - MIN_BLOCK;
}

int block_valid(heap_info_t *a, heap_header_t *h) {
    if(!in_range(a, h) || h->magic != HEAP_MAGIC || h->size < HEAP_ALIGNMENT ||
       (h->size & HEAP_MASK) || h->size > (uintptr_t)a->start + a->size - (uintptr_t)(h + 1))
        return 0;
    uintptr_t end = (uintptr_t)(h + 1) + h->size;
    if(h->next ? !in_range(a, h->next) || (uintptr_t)h->next != end || h->next->prev != h
               : h != a->last_header || end != (uintptr_t)a->start + a->size)
        return 0;
    return h->prev ? in_range(a, h->prev) && (uintptr_t)h->prev < (uintptr_t)h && h->prev->next == h &&
                     (uintptr_t)h - (uintptr_t)h->prev >= MIN_BLOCK &&
                     h->prev->size == (uintptr_t)h - (uintptr_t)(h->prev + 1)
                   : h == a->first_header;
}

void block_insert(heap_info_t *a, heap_header_t *h) {
    unsigned b = block_bin(h->size);
    heap_header_t *first = a->bins[b];
    if(first && (!in_range(a, first) || !first->is_free || links(first)->prev)) {
        a->corrupt = 1;
        return;
    }
    h->is_free = 1;
    *links(h) = (free_links_t){NULL, first};
    if(first)
        links(first)->prev = h;
    a->bins[b] = h;
    a->nonempty |= 1U << b;
}

int block_remove(heap_info_t *a, heap_header_t *h) {
    if(!block_valid(a, h) || !h->is_free)
        goto invalid;
    unsigned b = block_bin(h->size);
    free_links_t l = *links(h);
    if(l.prev ? !in_range(a, l.prev) || !l.prev->is_free || links(l.prev)->next != h
              : a->bins[b] != h)
        goto invalid;
    if(l.next && (!in_range(a, l.next) || !l.next->is_free || links(l.next)->prev != h))
        goto invalid;
    if(l.prev)
        links(l.prev)->next = l.next;
    else
        a->bins[b] = l.next;
    if(l.next)
        links(l.next)->prev = l.prev;
    if(!a->bins[b])
        a->nonempty &= ~(1U << b);
    h->is_free = 0;
    return 1;
invalid:
    a->corrupt = 1;
    return 0;
}

// Physical order is independent of bin membership.
heap_header_t *block_append(heap_info_t *a, heap_header_t *prev, void *addr, size_t size) {
    heap_header_t *h = addr;
    *h = (heap_header_t){.magic = HEAP_MAGIC, .size = size, .prev = prev,
                         .next = prev ? prev->next : NULL};
    if(prev)
        prev->next = h;
    else
        a->first_header = h;
    if(h->next)
        h->next->prev = h;
    else
        a->last_header = h;
    a->used += sizeof(*h);
    return h;
}

void block_merge(heap_info_t *a, heap_header_t *left) {
    heap_header_t *right = left->next;
    left->size += sizeof(*right) + right->size;
    left->next = right->next;
    if(left->next)
        left->next->prev = left;
    else
        a->last_header = left;
    right->magic = 0;
    a->used -= sizeof(*right);
}
