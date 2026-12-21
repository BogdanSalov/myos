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
#include <mm/arch_memory.h>
#include "frame_map.h"
#include <shared/string.h>
#include <boot_info.h>

mem_info_t pmm;
static frame_index_t index_map;
static pmm_stats_t stats;
static void init_magazines(void);

// 2MB bitmap: one bit for each 4KB block of the first 64GB
static uint32_t bitmap[BITMAP_LEN] __attribute__((aligned(BLOCKS_LEN)));

/*
 * Copy-on-write sharing (fork): extra references of each block, one byte per
 * block, through the direct map. 0 = one owner (every block starts like that),
 * so only shared blocks are counted. pmm_free drops a reference before it frees
 */
static _Atomic uint8_t *refs;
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
    init_magazines();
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
        refs = PHYS_TO_VIRT(r);
        memset(refs, 0, (uint64_t) ref_blocks * BLOCKS_LEN);
    }
}

/**
 * Sets the block as used
 */
void pmm_set_bit(uint32_t bit) {
    uint32_t *word = &pmm.map[bit / 32];
    *word |= 1U << (bit % 32);
    if(*word == BYTE_SET)
        frame_update(&index_map, bit / 32, *word);
}

/**
 * Sets the block as free
 */
void pmm_unset_bit(uint32_t bit) {
    uint32_t *word = &pmm.map[bit / 32];
    int full = *word == BYTE_SET;
    *word &= ~(1U << (bit % 32));
    if(full)
        frame_update(&index_map, bit / 32, *word);
}

/**
 * Gets the first free block
 */
int pmm_first_free() {
    return frame_find(&index_map, pmm.map);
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

static spinlock_t pmm_lock = SPINLOCK_INIT("pmm");

// Sample contention without a second atomic exchange on the lock line.
static uint64_t lock_pmm(void) {
    int busy = __atomic_load_n(&pmm_lock.locked, __ATOMIC_RELAXED);
    uint64_t flags = spin_lock_irqsave(&pmm_lock);
    stats.lock_calls++;
    stats.busy_on_entry += !!busy;
    return flags;
}

// Lock order: PMM -> one magazine. A hit never needs the PMM lock.
// Reserved frames stay marked busy until consumed or returned on pressure.
#define MAGAZINES 32
#define REFILL 16
typedef struct {
    spinlock_t lock;
    _Atomic uint32_t count;
    uint32_t frame[REFILL];
    uint64_t hits;
} __attribute__((aligned(64))) magazine_t;
static magazine_t magazines[MAGAZINES];

static void init_magazines(void) {
    for(unsigned i = 0; i < MAGAZINES; i++)
        spinlock_init(&magazines[i].lock, "pmm local");
}

static void drain_locked(void) {
    stats.drains++;
    for(unsigned i = 0; i < MAGAZINES; i++) {
        magazine_t *m = &magazines[i];
        uint64_t f = spin_lock_irqsave(&m->lock);
        while(m->count) {
            pmm_unset_bit(m->frame[--m->count]);
            pmm.used_blocks--;
        }
        spin_unlock_irqrestore(&m->lock, f);
    }
}

static int take_locked(void) {
    stats.searches++;
    int p = pmm_first_free();
    if(p <= 0)
        return -1;
    pmm_set_bit(p);
    pmm.used_blocks++;
    return p;
}

// Partial success is allowed. Keep each critical section bounded.
size_t pmm_alloc_batch(void **pages, size_t count) {
    size_t n = 0;
    while(n < count) {
        uint64_t flags = lock_pmm();
        size_t start = n;
        while(n < count && n - start < PMM_BATCH) {
            int p = take_locked();
            if(p < 0) {
                drain_locked();
                p = take_locked();
                if(p < 0) {
                    spin_unlock_irqrestore(&pmm_lock, flags);
                    return n;
                }
            }
            pages[n++] = (void *)((uintptr_t)p * BLOCKS_LEN);
        }
        spin_unlock_irqrestore(&pmm_lock, flags);
    }
    return n;
}

void *pmm_malloc(void) {
    magazine_t *m = &magazines[arch_memory_cpu() % MAGAZINES];
    uint64_t f = spin_lock_irqsave(&m->lock);
    if(m->count) {
        uint32_t p = m->frame[--m->count];
        m->hits++;
        spin_unlock_irqrestore(&m->lock, f);
        return (void *)((uintptr_t)p * BLOCKS_LEN);
    }
    spin_unlock_irqrestore(&m->lock, f);

    uint64_t flags = lock_pmm();
    int p = take_locked();
    if(p < 0) {
        drain_locked();
        p = take_locked();
    } else {
        f = spin_lock_irqsave(&m->lock);
        if(!m->count && pmm.max_blocks - pmm.used_blocks >= REFILL * 2) {
            stats.refills++;
            for(unsigned i = 1; i < REFILL; i++) {
                int extra = take_locked();
                if(extra < 0)
                    break;
                m->frame[m->count++] = extra;
            }
        }
        spin_unlock_irqrestore(&m->lock, f);
    }
    spin_unlock_irqrestore(&pmm_lock, flags);
    return p < 0 ? NULL : (void *)((uintptr_t)p * BLOCKS_LEN);
}

// Includes only whole frames below the inclusive DMA ceiling.
void *pmm_malloc_contiguous_below(uint32_t blocks, uint64_t max_addr) {
    uint64_t end = max_addr >= HHDM_SIZE - 1 ? pmm.max_blocks : (max_addr + 1) / BLOCKS_LEN;
    if(end > pmm.max_blocks)
        end = pmm.max_blocks;
    if(!blocks || blocks >= end)
        return NULL;
    uint64_t flags = lock_pmm();
    stats.searches++;
    int first = frame_run(&index_map, pmm.map, blocks, end);
    if(first < 0) {
        drain_locked();
        first = frame_run(&index_map, pmm.map, blocks, end);
    }
    if(first > 0) {
        uint32_t i = first, stop = i + blocks;
        while(i < stop && i % 32)
            pmm_set_bit(i++);
        while(stop - i >= 32) {
            pmm.map[i / 32] = BYTE_SET;
            frame_update(&index_map, i / 32, BYTE_SET);
            i += 32;
        }
        while(i < stop)
            pmm_set_bit(i++);
        pmm.used_blocks += blocks;
    }
    spin_unlock_irqrestore(&pmm_lock, flags);
    return first < 0 ? NULL : (void *)((uintptr_t)first * BLOCKS_LEN);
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

static void release_locked(uint64_t bit) {
    if(bit < KERNEL_SPACE_END / BLOCKS_LEN || bit >= pmm.max_blocks)
        return;
    if(refs && refs[bit])
        refs[bit] = refs[bit] - 1;
    else if(pmm_test_bit(bit)) {
        pmm_unset_bit(bit);
        pmm.used_blocks--;
    }
}

static void release_pages(void **pages, uint64_t first, size_t n) {
    while(n) {
        size_t batch = n > PMM_BATCH ? PMM_BATCH : n;
        n -= batch;
        uint64_t flags = lock_pmm();
        stats.free_batches++;
        while(batch--)
            release_locked(pages ? (uintptr_t)*pages++ / BLOCKS_LEN : first++);
        spin_unlock_irqrestore(&pmm_lock, flags);
    }
}

void pmm_free_batch(void **pages, size_t count) {
    release_pages(pages, 0, count);
}

void pmm_free_range(void *frame, uint32_t pages) {
    uint64_t bit = (uintptr_t)frame / BLOCKS_LEN;
    if((uintptr_t)frame >= KERNEL_SPACE_END && bit < pmm.max_blocks && pages <= pmm.max_blocks - bit)
        release_pages(NULL, bit, pages);
}

/**
 * One more owner of a block (copy-on-write). 0 if it can't be shared: no
 * reference counts, or too many owners already (the caller copies it instead)
 */
int pmm_ref(void *frame) {
    uint64_t bit = (uint64_t) frame / BLOCKS_LEN;
    if(refs == NULL || (uint64_t) frame < KERNEL_SPACE_END || bit >= pmm.max_blocks)
        return 0;
    uint64_t flags = lock_pmm();
    int ok = refs[bit] < REFS_MAX;
    if(ok)
        refs[bit] = refs[bit] + 1;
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
    uint64_t f = lock_pmm();
    uint32_t used = pmm.used_blocks;
    for(unsigned i = 0; i < MAGAZINES; i++)
        used -= magazines[i].count;
    spin_unlock_irqrestore(&pmm_lock, f);
    return used;
}

uint32_t get_max_blocks() {
    return pmm.max_blocks;
}

void pmm_stats(pmm_stats_t *out) {
    uint64_t flags = lock_pmm();
    *out = stats;
    out->probes = index_map.probes;
    for(unsigned i = 0; i < MAGAZINES; i++) {
        magazine_t *m = &magazines[i];
        uint64_t f = spin_lock_irqsave(&m->lock);
        out->hits += m->hits;
        out->cached += m->count;
        spin_unlock_irqrestore(&m->lock, f);
    }
    spin_unlock_irqrestore(&pmm_lock, flags);
}
