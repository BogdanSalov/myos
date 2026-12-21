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

#define BLOCKS_PER_BYTE 8
#define BLOCKS_LEN 4096
#define BYTE_SET 0xFFFFFFFF
// One bit per 4KB block: 0x80000 * 32 bits covers 64GB of physical memory
#define BITMAP_LEN 0x80000

/*
 * Memory layout (x86_64)
 *
 * 0x0000000000000000 - 0x00000000007FFFFF  kernel: identity mapped, never given out by the pmm
 *     0x100000 -  kernel image, then the kernel heap up to 0x800000
 * 0x0000000000800000 - 0x00007FFFFFFFFFFF  user programs (one address space per process)
 * 0xFFFF800000000000 - 0xFFFF800FFFFFFFFF  direct map of the first 64GB of physical memory
 *                                          (page tables, frames, framebuffer)
 *
 * The kernel's own page tables identity map the first 4GB (see kernel/arch/x86_64/boot/init.asm).
 */
#define KERNEL_SPACE_END    0x800000
#define USER_SPACE_START    KERNEL_SPACE_END
#define USER_SPACE_END      0x0000800000000000ULL
#define HHDM_BASE           0xFFFF800000000000ULL
#define HHDM_SIZE           0x1000000000ULL

typedef uint64_t mm_addr_t;     // physical address
typedef uint64_t vmm_addr_t;    // virtual address

// Physical address -> pointer through the direct map
#define PHYS_TO_VIRT(p) ((void *) ((uint64_t) (p) + HHDM_BASE))

// Kernel pointer (identity map or direct map) -> physical address
static inline mm_addr_t virt_to_phys(void *v) {
    uint64_t a = (uint64_t) v;
    return (a >= HHDM_BASE) ? a - HHDM_BASE : a;
}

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
void *pmm_malloc();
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
