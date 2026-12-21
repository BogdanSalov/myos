/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#include "heap_blocks.h"

void heap_create(heap_info_t *a, void *start, size_t size) {
    *a = (heap_info_t){0};
    if(!start || ((uintptr_t)start & HEAP_MASK) || (size & HEAP_MASK) ||
       size < MIN_BLOCK || size > (uintptr_t)-1 - (uintptr_t)start)
        return;
    a->start = start;
    a->size = size;
    block_insert(a, block_append(a, NULL, start, size - sizeof(heap_header_t)));
}

void *heap_alloc(heap_info_t *a, size_t len) {
    if(!len || len > (size_t)-1 - HEAP_MASK || a->corrupt)
        return NULL;
    len = (len + HEAP_MASK) & ~HEAP_MASK;
    uint32_t mask = a->nonempty & (~0U << block_bin(len));
    size_t limit = a->size / MIN_BLOCK;
    for(; mask; mask &= mask - 1) {
        unsigned b = __builtin_ctz(mask);
        for(heap_header_t *h = a->bins[b]; h; h = links(h)->next) {
            a->probes++;
            if(!limit-- || !block_valid(a, h) || !h->is_free || block_bin(h->size) != b) {
                a->corrupt = 1;
                return NULL;
            }
            if(h->size < len)
                continue;
            if(!block_remove(a, h))
                return NULL;
            size_t remaining = h->size - len;
            if(remaining >= MIN_BLOCK) {
                h->size = len;
                block_insert(a, block_append(a, h, (uint8_t *)(h + 1) + len,
                                             remaining - sizeof(*h)));
                if(a->corrupt)
                    return NULL;
            }
            a->used += h->size;
            return h + 1;
        }
    }
    return NULL;
}

void heap_free(heap_info_t *a, void *ptr) {
    if(!ptr || a->corrupt || ((uintptr_t)ptr & HEAP_MASK))
        return;
    heap_header_t *h = (void *)((uintptr_t)ptr - sizeof(*h));
    if(!block_valid(a, h) || h->is_free)
        return;
#ifdef HEAP_DEBUG
    // Free-list pointers will overwrite the first two words.
    for(size_t i = 0; i < h->size; i++)
        ((uint8_t *)ptr)[i] = 0xdd;
#endif
    a->used -= h->size;
    if(h->next && h->next->is_free) {
        if(!block_remove(a, h->next))
            return;
        block_merge(a, h);
    }
    if(h->prev && h->prev->is_free) {
        if(!block_remove(a, h->prev))
            return;
        h = h->prev;
        block_merge(a, h);
    }
    block_insert(a, h);
}

// The caller has already mapped the contiguous extension.
void heap_extend(heap_info_t *a, size_t size) {
    heap_header_t *last = a->last_header;
    if(!last || a->corrupt || !size || (size & HEAP_MASK) ||
       size > (uintptr_t)-1 - (uintptr_t)a->start - a->size)
        return;
    if(last->is_free) {
        if(!block_remove(a, last))
            return;
        last->size += size;
    } else {
        if(size < MIN_BLOCK)
            return;
        last = block_append(a, last, a->start + a->size, size - sizeof(*last));
    }
    a->size += size;
    block_insert(a, last);
}
