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


#ifndef MM_H
#define MM_H

#include <types.h>

#if defined(__x86_64__)
#include <arch/x86_64/memory_layout.h>
#else
#error "Provide the target memory layout and page table definitions"
#endif

typedef struct mem_info {
    uint32_t size;          // free memory in KB at boot
    uint32_t used_blocks;
    uint32_t max_blocks;
    uint32_t *map;
} mem_info_t;

// Boot memory map entry (see boot_info.h)
typedef struct memory_region {
    uint32_t size;
    uint32_t addr_low;
    uint32_t addr_high;
    uint32_t len_low;
    uint32_t len_high;
    uint32_t type;
} __attribute__((__packed__)) mem_region_t;

void pmm_init(uint32_t mem_size, void *mmap_addr, uint32_t mmap_len);
void pmm_set_bit(uint32_t bit);
void pmm_unset_bit(uint32_t bit);
int pmm_first_free();
void pmm_init_reg(uint64_t addr, uint64_t size);
void pmm_deinit_reg(uint64_t addr, uint64_t size);
#define PMM_BATCH 32
typedef struct {
    uint64_t probes, searches, refills, hits, drains, free_batches;
    uint64_t lock_calls, busy_on_entry;
    uint32_t cached;
} pmm_stats_t;
void pmm_stats(pmm_stats_t *out);
// Returns a possibly short prefix. The caller owns every returned frame.
size_t pmm_alloc_batch(void **pages, size_t count);
void pmm_free_batch(void **pages, size_t count);
void *pmm_malloc(void);
void *pmm_malloc_contiguous(uint32_t blocks);
void *pmm_malloc_contiguous_below(uint32_t blocks, uint64_t max_addr);
void pmm_free_range(void *frame, uint32_t pages);
void pmm_free(void *frame);       // drops a reference of a shared block
int pmm_ref(void *frame);         // copy-on-write: one more owner (0: can't share)
int pmm_shared(void *frame);
uint32_t get_mem_size();
uint32_t get_used_blocks();
uint32_t get_max_blocks();

void load_pdbr(mm_addr_t addr);
mm_addr_t get_pdbr();
void flush_tlb(vmm_addr_t addr);
uint64_t get_cr0();
uint64_t get_cr2();

#endif
