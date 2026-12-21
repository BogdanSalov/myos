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
#include <shared/string.h>
#include <boot_info.h>
#include <drivers/video.h>

mem_info_t pmm;

// 2MB bitmap: one bit for each 4KB block of the first 64GB
static uint32_t bitmap[BITMAP_LEN] __attribute__((aligned(BLOCKS_LEN)));

/*
 * Copy-on-write sharing (fork): extra references of each block, one byte per
 * block, through the direct map. 0 = one owner (every block starts like that),
 * so only shared blocks are counted. pmm_free drops a reference before it frees
 */
static uint8_t *refs = NULL;
#define REFS_MAX 255

static int pmm_test_bit(uint32_t bit) {
    return pmm.map[bit / 32] & (1U << (bit % 32));
}

/**
 * Initializes the physical memory manager
 * Every bit in the pmm.map indicates if a 4096 byte block is free or not
 * mem_size is in KB
 */
void pmm_init(uint32_t mem_size, void *mmap_addr, uint32_t mmap_len) {
    /*
     * Size the bitmap to the highest usable physical address supported by the
     * boot HHDM (64GB). mem_upper is a legacy value and cannot describe memory
     * above the first firmware memory-map hole.
     *
     * Keep mem_size in the function signature for the existing kernel ABI.
     */
    (void) mem_size;
    pmm.map = bitmap;
    mem_region_t *mm_reg = (mem_region_t *) mmap_addr;
    mem_region_t *mm_end = (mem_region_t *) ((uintptr_t) mmap_addr + mmap_len);

    uint64_t highest = 0;
    for(mem_region_t *reg = mm_reg; reg < mm_end;
        reg = (mem_region_t *) ((uintptr_t) reg + reg->size + sizeof(reg->size))) {
        if(reg->type != 1)
            continue;
        uint64_t addr = ((uint64_t) reg->addr_high << 32) | reg->addr_low;
        uint64_t len = ((uint64_t) reg->len_high << 32) | reg->len_low;
        if(addr >= HHDM_SIZE)
            continue;
        if(len > HHDM_SIZE - addr)
            len = HHDM_SIZE - addr;
        if(addr + len > highest)
            highest = addr + len;
    }

    pmm.max_blocks = (uint32_t) (highest / BLOCKS_LEN);
    if(pmm.max_blocks == 0)
        pmm.max_blocks = 1;
    if(pmm.max_blocks > BITMAP_LEN * 32)
        pmm.max_blocks = BITMAP_LEN * 32;
    pmm.used_blocks = pmm.max_blocks;

    // Set all represented blocks as used; only usable map entries are released.
    memset(pmm.map, 0xFF, sizeof(bitmap));

    // Parse the memory map again
    while(mm_reg < mm_end) {
        // Available memory: only the part covered by the 64GB direct map is used
        if(mm_reg->type == 1) {
            uint64_t addr = ((uint64_t) mm_reg->addr_high << 32) | mm_reg->addr_low;
            uint64_t len = ((uint64_t) mm_reg->len_high << 32) | mm_reg->len_low;
            if(addr < HHDM_SIZE) {
                if(addr + len > HHDM_SIZE)
                    len = HHDM_SIZE - addr;
                pmm_init_reg(addr, len);
            }
        }
        
        // Increment the pointer to the next map entry
        mm_reg = (mem_region_t *) ((uintptr_t) mm_reg + mm_reg->size + sizeof(mm_reg->size));
    }
    // The kernel area (identity mapped first 8MB) is never given out
    pmm_deinit_reg(0x0, KERNEL_SPACE_END);
    // Nor an optional boot module (the archive of the programs) until kernel/fs/initrd.c has unpacked it
    boot_info_t *bi = get_boot_info();
    if(bi->mod_end > bi->mod_start)
        pmm_deinit_reg(bi->mod_start, bi->mod_end - bi->mod_start);
    // Some firmwares put the framebuffer in RAM: the early console draws on it already
    if(bi->has_framebuffer && bi->fb_addr < HHDM_SIZE)
        pmm_deinit_reg(bi->fb_addr, (uint64_t) bi->fb_pitch * bi->fb_height);
    pmm.size = (pmm.max_blocks - pmm.used_blocks) * 4;
    
    // Reference counts (without them fork copies every page)
    uint32_t ref_blocks = (pmm.max_blocks + BLOCKS_LEN - 1) / BLOCKS_LEN;
    void *r = pmm_malloc_contiguous(ref_blocks);
    if(r != NULL) {
        refs = (uint8_t *) PHYS_TO_VIRT(r);
        memset(refs, 0, (uint64_t) ref_blocks * BLOCKS_LEN);
    }
}

/**
 * Sets the block as used
 */
void pmm_set_bit(uint32_t bit) {
    pmm.map[bit / 32] |= (1U << (bit % 32));
}

/**
 * Sets the block as free
 */
void pmm_unset_bit(uint32_t bit) {
    pmm.map[bit / 32] &= ~(1U << (bit % 32));
}

/**
 * Gets the first free block
 */
int pmm_first_free() {
    for(uint32_t i = 0; i < (pmm.max_blocks + 31) / 32; i++) {
        if(pmm.map[i] != BYTE_SET) {
            for(int j = 0; j < 32; j++) {
                if(!(pmm.map[i] & (1U << j))) {
                    return (i * 32) + j;
                }
            }
        }
    }
    return -1;
}

/**
 * Initializes a usable memory region
 */
void pmm_init_reg(uint64_t addr, uint64_t size) {
    // Only whole blocks inside the region can be used
    uint64_t start = (addr + BLOCKS_LEN - 1) / BLOCKS_LEN;
    uint64_t end = (addr + size) / BLOCKS_LEN;
    if(end > pmm.max_blocks)
        end = pmm.max_blocks;
    for(uint64_t i = start; i < end; i++) {
        if(pmm_test_bit(i)) {
            pmm_unset_bit(i);
            pmm.used_blocks--;
        }
    }
    // Block 0 is never handed out (NULL)
    if(!pmm_test_bit(0)) {
        pmm_set_bit(0);
        pmm.used_blocks++;
    }
}

/**
 * Deinitializes a reserved memory region
 */
void pmm_deinit_reg(uint64_t addr, uint64_t size) {
    uint64_t start = addr / BLOCKS_LEN;
    uint64_t end = (addr + size + BLOCKS_LEN - 1) / BLOCKS_LEN;
    if(end > pmm.max_blocks)
        end = pmm.max_blocks;
    for(uint64_t i = start; i < end; i++) {
        if(!pmm_test_bit(i)) {
            pmm_set_bit(i);
            pmm.used_blocks++;
        }
    }
}

/**
 * Returns the physical address of a free 4KB block, NULL if memory is exhausted
 */
static spinlock_t pmm_lock = SPINLOCK_INIT("pmm");

void *pmm_malloc() {
    uint64_t flags = spin_lock_irqsave(&pmm_lock);
    int p = pmm_first_free();
    // pmm_first_free returns -1 when memory is exhausted; block 0 is never valid
    if(p <= 0) {
        spin_unlock_irqrestore(&pmm_lock, flags);
        return NULL;
    }
    pmm_set_bit(p);
    pmm.used_blocks++;
    spin_unlock_irqrestore(&pmm_lock, flags);
    return (void *) ((uint64_t) BLOCKS_LEN * p);
}

/**
 * Returns the physical address of `blocks` contiguous free blocks, NULL if not found
 */
void *pmm_malloc_contiguous_below(uint32_t blocks, uint64_t max_addr) {
    if(blocks == 0 || max_addr < BLOCKS_LEN)
        return NULL;
    uint64_t max_block = max_addr >= HHDM_SIZE - 1 ? pmm.max_blocks : (max_addr + 1) / BLOCKS_LEN;
    if(max_block > pmm.max_blocks)
        max_block = pmm.max_blocks;
    if(max_block <= (uint64_t) blocks)
        return NULL;

    uint64_t flags = spin_lock_irqsave(&pmm_lock);
    uint32_t run = 0;
    for(uint32_t i = 1; i < max_block; i++) {
        if(pmm_test_bit(i)) {
            run = 0;
            continue;
        }
        if(++run == blocks) {
            uint32_t first = i - blocks + 1;
            for(uint32_t j = first; j <= i; j++)
                pmm_set_bit(j);
            pmm.used_blocks += blocks;
            spin_unlock_irqrestore(&pmm_lock, flags);
            return (void *) ((uint64_t) BLOCKS_LEN * first);
        }
    }
    spin_unlock_irqrestore(&pmm_lock, flags);
    return NULL;
}

void *pmm_malloc_contiguous(uint32_t blocks) {
    return pmm_malloc_contiguous_below(blocks, HHDM_SIZE - 1);
}

/**
 * Frees a block (physical address)
 */
void pmm_free(void *frame) {
    pmm_free_range(frame, 1);
}

void pmm_free_range(void *frame, uint32_t pages) {
    uint64_t addr = (uint64_t)frame;
    uint64_t bit = addr / BLOCKS_LEN;
    if(addr < KERNEL_SPACE_END || bit >= pmm.max_blocks || pages > pmm.max_blocks - bit)
        return;
    // Bound each IRQ-off section even when returning large heap areas.
    while(pages) {
        uint32_t batch = pages > 64 ? 64 : pages;
        pages -= batch;
        uint64_t flags = spin_lock_irqsave(&pmm_lock);
        for(; batch; batch--, bit++) {
            if(refs && refs[bit])
                refs[bit]--;
            else if(pmm_test_bit(bit)) {
                pmm_unset_bit(bit);
                pmm.used_blocks--;
            }
        }
        spin_unlock_irqrestore(&pmm_lock, flags);
    }
}

/**
 * One more owner of a block (copy-on-write). 0 if it can't be shared: no
 * reference counts, or too many owners already (the caller copies it instead)
 */
int pmm_ref(void *frame) {
    uint64_t bit = (uint64_t) frame / BLOCKS_LEN;
    if(refs == NULL || (uint64_t) frame < KERNEL_SPACE_END || bit >= pmm.max_blocks)
        return 0;
    uint64_t flags = spin_lock_irqsave(&pmm_lock);
    int ok = refs[bit] < REFS_MAX;
    if(ok)
        refs[bit]++;
    spin_unlock_irqrestore(&pmm_lock, flags);
    return ok;
}

/**
 * Is the block used by more than one address space?
 */
int pmm_shared(void *frame) {
    uint64_t bit = (uint64_t) frame / BLOCKS_LEN;
    if(refs == NULL || bit >= pmm.max_blocks)
        return 0;
    return refs[bit] != 0;
}

uint32_t get_mem_size() {
    return pmm.size;
}

uint32_t get_used_blocks() {
    return pmm.used_blocks;
}

uint32_t get_max_blocks() {
    return pmm.max_blocks;
}

/**
 * Loads CR3 with the physical address of a PML4
 */
void load_pdbr(mm_addr_t addr) {
    asm volatile("mov %0, %%cr3" : : "r" (addr) : "memory");
}

mm_addr_t get_pdbr() {
    mm_addr_t ret;
    asm volatile("mov %%cr3, %0" : "=r" (ret));
    return ret;
}

/**
 * Flushes a TLB entry
 */
void flush_tlb(vmm_addr_t addr) {
    asm volatile("invlpg (%0)" : : "r" (addr) : "memory");
}

uint64_t get_cr0() {
    uint64_t ret;
    asm volatile("mov %%cr0, %0" : "=r" (ret));
    return ret;
}

uint64_t get_cr2() {
    uint64_t ret;
    asm volatile("mov %%cr2, %0" : "=r" (ret));
    return ret;
}
