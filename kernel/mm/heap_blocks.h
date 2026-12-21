#ifndef HEAP_BLOCKS_H
#define HEAP_BLOCKS_H

#include <mm/heap.h>

// Intrusive links occupy the payload only while the block is free.
typedef struct {
    heap_header_t *prev, *next;
} free_links_t;

#define MIN_BLOCK (sizeof(heap_header_t) + HEAP_ALIGNMENT)
_Static_assert((HEAP_ALIGNMENT & HEAP_MASK) == 0, "power of two alignment");
_Static_assert(sizeof(heap_header_t) % HEAP_ALIGNMENT == 0, "payload alignment");
_Static_assert(sizeof(free_links_t) <= HEAP_ALIGNMENT, "free links must fit");
_Static_assert(HEAP_BINS <= 32, "bin bitmap");

static inline free_links_t *links(heap_header_t *h) {
    return (free_links_t *)(h + 1);
}

unsigned block_bin(size_t size);
int block_valid(heap_info_t *a, heap_header_t *h);
void block_insert(heap_info_t *a, heap_header_t *h);
int block_remove(heap_info_t *a, heap_header_t *h);
heap_header_t *block_append(heap_info_t *a, heap_header_t *prev, void *addr, size_t size);
void block_merge(heap_info_t *a, heap_header_t *left);
#endif
