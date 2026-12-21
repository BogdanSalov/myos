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

