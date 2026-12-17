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

#include <proc/spinlock.h>
#include <proc/mutex.h>
#include <arch/x86_64/hal.h>
#include <mm/kheap.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <drivers/video.h>

/*
 * The kernel heap: the first area goes from the end of the kernel to the end of the
 * kernel area (8MB). When it is full, more areas (1MB or more) come from the
 * physical memory manager and are used through the direct map. An area that becomes
 * completely free goes back to the physical memory (except the first one and one
 * spare, so a loop that allocates and frees doesn't take and return pages).
 */
#define HEAP_END        KERNEL_SPACE_END
#define MAX_AREAS       128
#define AREA_MIN        (1024 * 1024)

extern uint8_t kernel_end[];

heap_info_t heap_info;              // the first area
static heap_info_t areas[MAX_AREAS];
static uint64_t area_phys[MAX_AREAS];
static int nareas = 0;

void kheap_init() {
    uintptr_t start = ((uintptr_t) kernel_end + 15) & ~15UL;
    heap_create(&heap_info, (void *) start, HEAP_END - start);
}

/**
 * A new area for at least len bytes. NULL if there is no memory
 */
static heap_info_t *new_area(size_t len) {
    if(nareas >= MAX_AREAS)
        return NULL;
    size_t size = len + 2 * sizeof(heap_header_t);
    if(size < AREA_MIN)
        size = AREA_MIN;
    uint32_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    void *phys = pmm_malloc_contiguous(pages);
    if(phys == NULL)
        return NULL;
    heap_info_t *a = &areas[nareas];
    area_phys[nareas] = (uint64_t) phys;
    nareas++;
    heap_create(a, PHYS_TO_VIRT(phys), (size_t) pages * PAGE_SIZE);
    return a;
}

static heap_info_t *area_of(void *ptr) {
    uint8_t *p = (uint8_t *) ptr;
    if(p >= (uint8_t *) heap_info.start && p < (uint8_t *) heap_info.start + heap_info.size)
        return &heap_info;
    for(int i = 0; i < nareas; i++)
        if(p >= (uint8_t *) areas[i].start && p < (uint8_t *) areas[i].start + areas[i].size)
            return &areas[i];
    return NULL;
}

// Kernel threads, system calls and interrupt handlers can all allocate:
// the heap is changed with interrupts disabled
static spinlock_t kheap_lock = SPINLOCK_INIT("kheap");

void *kmalloc(size_t len) {
    uint64_t flags = spin_lock_irqsave(&kheap_lock);
    void *p = first_free(len);
    spin_unlock_irqrestore(&kheap_lock, flags);
    return p;
}

/**
 * Gives an empty area back to the physical memory (one empty area is kept)
 */
static void release_empty(heap_info_t *a) {
    if(a == &heap_info || a->used != sizeof(heap_header_t))
        return;
    int empty = 0;
    for(int i = 0; i < nareas; i++)
        if(areas[i].used == sizeof(heap_header_t))
            empty++;
    if(empty < 2)
        return;     // keep a spare
    int i = a - areas;
    uint32_t pages = a->size / PAGE_SIZE;
    for(uint32_t k = 0; k < pages; k++)
        pmm_free((void *) (area_phys[i] + (uint64_t) k * PAGE_SIZE));
    areas[i] = areas[nareas - 1];
    area_phys[i] = area_phys[nareas - 1];
    nareas--;
}

void kfree(void *ptr) {
    if(ptr == NULL)
        return;
    uint64_t flags = spin_lock_irqsave(&kheap_lock);
    heap_info_t *a = area_of(ptr);
    if(a) {
        heap_free(a, ptr);
        release_empty(a);
    }
    spin_unlock_irqrestore(&kheap_lock, flags);
}

void *first_free(size_t len) {
    void *p = heap_alloc(&heap_info, len);
    for(int i = 0; p == NULL && i < nareas; i++)
        p = heap_alloc(&areas[i], len);
    if(p == NULL) {
        heap_info_t *a = new_area(len);
        if(a)
            p = heap_alloc(a, len);
    }
    return p;
}

int get_heap_size() {
    uint64_t s = heap_info.size;
    for(int i = 0; i < nareas; i++)
        s += areas[i].size;
    return s;
}

int get_used_heap() {
    uint64_t u = heap_info.used;
    for(int i = 0; i < nareas; i++)
        u += areas[i].used;
    return u;
}

int kheap_areas() {
    return 1 + nareas;
}

void print_header(heap_header_t *head) {
    printk(KERN_DEBUG "Size: %d Is free: %d Next: %x\n", head->size, head->is_free, head->next);
}
