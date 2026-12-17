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

#include <arch/x86_64/hal.h>
#include <mm/heap.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <proc/sched.h>
#include <proc/proc.h>
#include <drivers/video.h>

// Don't split a block if the remaining part would be smaller than this
#define HEAP_MIN_SPLIT 16

/**
 * Sets up a heap that manages the memory region [start, start + size)
 * The first block header is placed at the beginning of the region
 */
void heap_create(heap_info_t *info, void *start, size_t size) {
    info->start = (vmm_addr_t *) start;
    info->size = size;
    info->first_header = (heap_header_t *) start;
    info->first_header->magic = HEAP_MAGIC;
    info->first_header->size = size - sizeof(heap_header_t);
    info->first_header->is_free = 1;
    info->first_header->next = NULL;
    // The first header is always "used" memory
    info->used = sizeof(heap_header_t);
}

/**
 * First-fit allocation
 */
void *heap_alloc(heap_info_t *info, size_t len) {
    if(len == 0)
        return NULL;

    // Keep blocks 16 bytes aligned (stacks and SSE data need it on x86_64)
    len = (len + 15) & ~15UL;

    for(heap_header_t *head = info->first_header; head != NULL; head = head->next) {
        if(head->magic != HEAP_MAGIC)
            return NULL; // Heap corrupted, refuse to go on

        if(!head->is_free || head->size < len)
            continue;

        // Split the block if what remains can hold a header and some data
        if(head->size >= len + sizeof(heap_header_t) + HEAP_MIN_SPLIT) {
            heap_header_t *rest = (heap_header_t *) ((uint8_t *) head + sizeof(heap_header_t) + len);
            rest->magic = HEAP_MAGIC;
            rest->is_free = 1;
            rest->size = head->size - len - sizeof(heap_header_t);
            rest->next = head->next;
            head->next = rest;
            head->size = len;
            info->used += sizeof(heap_header_t);
        }

        head->is_free = 0;
        info->used += head->size;
        return (uint8_t *) head + sizeof(heap_header_t);
    }
    return NULL;
}

/**
 * Frees a block and merges adjacent free blocks
 */
void heap_free(heap_info_t *info, void *ptr) {
    if(ptr == NULL)
        return;

    uint8_t *start = (uint8_t *) info->start;
    if((uint8_t *) ptr < start + sizeof(heap_header_t) || (uint8_t *) ptr >= start + info->size)
        return; // Not a pointer from this heap

    heap_header_t *head = (heap_header_t *) ((uint8_t *) ptr - sizeof(heap_header_t));
    if((head->magic != HEAP_MAGIC) || head->is_free)
        return; // Invalid pointer or double free

    head->is_free = 1;
    info->used -= head->size;

    // Blocks in the list are ordered by address, so neighbours in the list are neighbours in memory
    heap_header_t *cur = info->first_header;
    while(cur != NULL && cur->next != NULL) {
        if(cur->is_free && cur->next->is_free) {
            heap_header_t *next = cur->next;
            cur->size += next->size + sizeof(heap_header_t);
            cur->next = next->next;
            next->magic = 0;
            info->used -= sizeof(heap_header_t);
        } else {
            cur = cur->next;
        }
    }
}

/**
 * Adds size bytes at the end of the heap region (the memory must be mapped)
 */
void heap_extend(heap_info_t *info, size_t size) {
    heap_header_t *last = info->first_header;
    while(last->next != NULL)
        last = last->next;
    if(last->is_free) {
        last->size += size;
    } else {
        heap_header_t *h = (heap_header_t *) ((uint8_t *) info->start + info->size);
        h->magic = HEAP_MAGIC;
        h->is_free = 1;
        h->size = size - sizeof(heap_header_t);
        h->next = NULL;
        last->next = h;
        info->used += sizeof(heap_header_t);
    }
    info->size += size;
}

