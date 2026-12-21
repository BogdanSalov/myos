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

#ifndef KHEAP_H
#define KHEAP_H

#include <types.h>

void kheap_init(void);
void *kmalloc(size_t len);
void kfree(void *ptr);
int kheap_areas(void);  // local, boot and dynamic arenas

typedef struct {
    size_t total, used, probes, local_hits, local_misses;
    int areas;
#ifdef HEAP_PROFILE
    uint64_t max_wait_ticks, max_irq_ticks;
    size_t requests[8]; // <=16, 32, 64, 128, 256, 512, 1024, larger
#endif
} kheap_stats_t;

void kheap_stats(kheap_stats_t *out);
size_t get_heap_size(void);
size_t get_used_heap(void);

#endif
