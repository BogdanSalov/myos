/*
 * Heap allocator over one memory area (kernel/mm/heap.c)
 *
 * Based on code Copyright 2016 Davide Pianca (Apache 2.0)
 */

#ifndef HEAP_H
#define HEAP_H

#define HEAP_MAGIC      0xA0B0C0

#include <types.h>
#define HEAP_ALIGNMENT 16U
#define HEAP_MASK ((size_t)HEAP_ALIGNMENT - 1)
#define HEAP_BINS 20

// 32 bytes, so that the data after a header stays 16 bytes aligned
typedef struct heap_header {
    int magic; // sanity check: 0xA0B0C0
    int is_free;
    size_t size;
    struct heap_header *next;
    struct heap_header *prev;
} __attribute__((aligned(HEAP_ALIGNMENT))) heap_header_t;

typedef struct {
    size_t size;
    uint8_t *start;
    size_t used;
    heap_header_t *first_header, *last_header;
    heap_header_t *bins[HEAP_BINS];
    uint32_t nonempty;
    int corrupt;
    size_t probes;
} heap_info_t;

// Caller serializes access to each arena. Failed creation leaves size zero.
void heap_create(heap_info_t *info, void *start, size_t size);
void *heap_alloc(heap_info_t *info, size_t len);
void heap_free(heap_info_t *info, void *ptr);
void heap_extend(heap_info_t *info, size_t size);


#endif

