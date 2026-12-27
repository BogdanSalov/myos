#ifndef MM_H
#define MM_H

#include <types.h>
#include <boot_info.h>

#if defined(__x86_64__)
#include <arch/x86_64/memory_layout.h>
#else
#error "Provide the target memory layout and page table definitions"
#endif

/*
 * Physical memory manager (kernel/mm/mm.c): blocks of 4 KB, named by their
 * physical address
 */
void pmm_init(const ram_range_t *ram, uint32_t count);

void *pmm_malloc(void);                                 // NULL: no memory
void *pmm_malloc_contiguous(uint32_t blocks);
void *pmm_malloc_contiguous_below(uint32_t blocks, uint64_t max_addr);
void pmm_free(void *frame);                             // drops a reference of a shared block
void pmm_free_range(void *frame, uint32_t pages);
#define PMM_BATCH 32
// Returns a possibly short prefix. The caller owns every returned frame.
size_t pmm_alloc_batch(void **pages, size_t count);
void pmm_free_batch(void **pages, size_t count);

/*
 * Called without the locks of the pmm when no page is free: gives some back and tells
 * how many (0: there are none). Any spinlock may be held then
 */
void pmm_set_reclaim(unsigned (*fn)(void));

int pmm_ref(void *frame);                               // copy-on-write: one more owner (0: can't share)
int pmm_shared(void *frame);

uint32_t get_max_blocks();                              // all up to the end of RAM, holes included
uint32_t get_used_blocks();                             // not free, or not RAM

typedef struct {
    uint64_t probes, searches, refills, hits, drains, free_batches;
    uint64_t lock_calls, busy_on_entry;
    uint32_t cached;
} pmm_stats_t;
void pmm_stats(pmm_stats_t *out);

#endif
