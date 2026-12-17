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

#ifndef HEAP_H
#define HEAP_H

#define HEAP_MAGIC      0xA0B0C0

#include <types.h>
#include <mm/paging.h>

// 32 bytes, so that the data after a header stays 16 bytes aligned
typedef struct heap_header {
    int magic; // sanity check: 0xA0B0C0
    int is_free;
    size_t size;
    struct heap_header *next;
    uint64_t reserved;
} __attribute__((aligned(16))) heap_header_t;

typedef struct {
    size_t size;
    vmm_addr_t *start;
    size_t used;
    heap_header_t *first_header;
} heap_info_t;

// Maximum size of the heap of a program (malloc runs in the program, with sbrk)
#define USER_HEAP_MAX   (256 * 1024 * 1024)

// Generic first-fit allocator shared by the kernel heap and the user heaps
void heap_create(heap_info_t *info, void *start, size_t size);
void *heap_alloc(heap_info_t *info, size_t len);
void heap_free(heap_info_t *info, void *ptr);
void heap_extend(heap_info_t *info, size_t size);


#endif

