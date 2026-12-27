/*
 * Physical memory: a bitmap of 4 KB blocks, their extra references (copy-on-write) and
 * small per-CPU stocks of free blocks
 */

#include <proc/spinlock.h>
#include <mm/arch_memory.h>
#include <mm/mm.h>
#include "frame_map.h"
#include <shared/string.h>
#include <boot_info.h>

// One bit for each block of the direct map (64 GB: 2 MB of bits), set: not free.
// A block that waits in a stock (magazine) is set too
static uint32_t bitmap[BITMAP_LEN] __attribute__((aligned(BLOCKS_LEN)));
static frame_index_t index_map;
static uint32_t max_blocks;         // the bitmap ends at the highest block of RAM
static uint32_t used_blocks;        // bits set below max_blocks
static pmm_stats_t stats;
static spinlock_t pmm_lock = SPINLOCK_INIT("pmm");

/*
 * Copy-on-write sharing (fork): extra references of each block, one byte per
 * block, through the direct map. 0 = one owner (every block starts like that),
 * so only shared blocks are counted. pmm_free drops a reference before it frees
 */
static _Atomic uint8_t *refs;
#define REFS_MAX 255

static void init_magazines(void);

/*
 * The bitmap (pmm_lock held, or still at boot). The index over it only wants to
 * know when a word becomes full or stops being full
 */
static void store_word(uint32_t word, uint32_t bits) {
    int was_full = bitmap[word] == BYTE_SET;
    bitmap[word] = bits;
    if(was_full != (bits == BYTE_SET))
        frame_update(&index_map, word, bits);
}

static int is_used(uint32_t block) {
    return (bitmap[block / 32] >> (block % 32)) & 1;
}

// Marks the blocks first .. end - 1, a word at a time, and counts the changes
static void mark_blocks(uint64_t first, uint64_t end, int used) {
    while(first < end) {
        uint32_t word = first / 32, from = first % 32;
        uint32_t count = end - first < 32 - from ? end - first : 32 - from;
        uint32_t mask = (count == 32 ? BYTE_SET : (1U << count) - 1) << from;
        uint32_t old = bitmap[word];
        uint32_t bits = used ? old | mask : old & ~mask;
        if(bits != old) {
            int changed = __builtin_popcount(bits ^ old);
            used_blocks += used ? changed : -changed;
            store_word(word, bits);
        }
        first += count;
    }
}

// Memory that must not be given out: every block it touches
static void reserve(uint64_t base, uint64_t size) {
    uint64_t end = (base + size + BLOCKS_LEN - 1) / BLOCKS_LEN;
    mark_blocks(base / BLOCKS_LEN, end < max_blocks ? end : max_blocks, 1);
}

// The part of a range of RAM the direct map reaches; 0 if there is none
static int reachable(const ram_range_t *ram, uint64_t *end) {
    if(ram->base >= HHDM_SIZE || ram->size == 0)
        return 0;
    *end = ram->size > HHDM_SIZE - ram->base ? HHDM_SIZE : ram->base + ram->size;
    return 1;
}

/**
 * Everything is used but the whole blocks of the ranges of RAM; then the kernel's
 * own memory is taken out again
 */
void pmm_init(const ram_range_t *ram, uint32_t count) {
    init_magazines();
    memset(bitmap, 0xFF, sizeof(bitmap));
    uint64_t end, highest = BLOCKS_LEN;
    for(uint32_t i = 0; i < count; i++)
        if(reachable(&ram[i], &end) && end > highest)
            highest = end;
    max_blocks = highest / BLOCKS_LEN;
    used_blocks = max_blocks;
    for(uint32_t i = 0; i < count; i++)
        if(reachable(&ram[i], &end))
            mark_blocks((ram[i].base + BLOCKS_LEN - 1) / BLOCKS_LEN, end / BLOCKS_LEN, 0);

    // The identity mapped first 8 MB: the kernel and its heap (and block 0, NULL)
    reserve(0, KERNEL_SPACE_END);
    // Some firmwares put the framebuffer in RAM: the early console draws on it already
    boot_info_t *bi = get_boot_info();
    if(bi->has_framebuffer && bi->fb_addr < HHDM_SIZE)
        reserve(bi->fb_addr, (uint64_t) bi->fb_pitch * bi->fb_height);

    // Without the reference counts fork copies every page
    uint32_t ref_blocks = (max_blocks + BLOCKS_LEN - 1) / BLOCKS_LEN;
    void *r = pmm_malloc_contiguous(ref_blocks);
    if(r != NULL) {
        refs = PHYS_TO_VIRT(r);
        memset(refs, 0, (uint64_t) ref_blocks * BLOCKS_LEN);
    }
}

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
            uint32_t block = m->frame[--m->count];
            mark_blocks(block, block + 1, 0);
        }
        spin_unlock_irqrestore(&m->lock, f);
    }
}

static int take_locked(void) {
    stats.searches++;
    int block = frame_find(&index_map, bitmap);
    if(block <= 0)
        return -1;
    mark_blocks(block, block + 1, 1);
    return block;
}

// Whoever keeps pages only to save time (the page cache) gives some of them back
static unsigned (*reclaim)(void);

void pmm_set_reclaim(unsigned (*fn)(void)) {
    reclaim = fn;
}

// Partial success is allowed. Keep each critical section bounded.
static size_t alloc_batch(void **pages, size_t count) {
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

size_t pmm_alloc_batch(void **pages, size_t count) {
    size_t n = alloc_batch(pages, count);
    while(n < count && reclaim && reclaim())
        n += alloc_batch(pages + n, count - n);
    return n;
}

static void *alloc_one(void) {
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
        if(!m->count && max_blocks - used_blocks >= REFILL * 2) {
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

void *pmm_malloc(void) {
    void *p = alloc_one();
    while(p == NULL && reclaim && reclaim())
        p = alloc_one();
    return p;
}

// Includes only whole frames below the inclusive DMA ceiling.
void *pmm_malloc_contiguous_below(uint32_t blocks, uint64_t max_addr) {
    uint64_t end = max_addr >= HHDM_SIZE - 1 ? max_blocks : (max_addr + 1) / BLOCKS_LEN;
    if(end > max_blocks)
        end = max_blocks;
    if(!blocks || blocks >= end)
        return NULL;
    uint64_t flags = lock_pmm();
    stats.searches++;
    int first = frame_run(&index_map, bitmap, blocks, end);
    if(first < 0) {
        drain_locked();
        first = frame_run(&index_map, bitmap, blocks, end);
    }
    if(first > 0)
        mark_blocks(first, (uint64_t) first + blocks, 1);
    spin_unlock_irqrestore(&pmm_lock, flags);
    return first < 0 ? NULL : (void *)((uintptr_t)first * BLOCKS_LEN);
}

void *pmm_malloc_contiguous(uint32_t blocks) {
    void *p = pmm_malloc_contiguous_below(blocks, HHDM_SIZE - 1);
    while(p == NULL && blocks && blocks < max_blocks && reclaim && reclaim())
        p = pmm_malloc_contiguous_below(blocks, HHDM_SIZE - 1);
    return p;
}

/**
 * Frees a block (physical address)
 */
void pmm_free(void *frame) {
    pmm_free_range(frame, 1);
}

static void release_locked(uint64_t bit) {
    if(bit < KERNEL_SPACE_END / BLOCKS_LEN || bit >= max_blocks)
        return;
    if(refs && refs[bit])
        refs[bit] = refs[bit] - 1;
    else if(is_used(bit))
        mark_blocks(bit, bit + 1, 0);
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
    if((uintptr_t)frame >= KERNEL_SPACE_END && bit < max_blocks && pages <= max_blocks - bit)
        release_pages(NULL, bit, pages);
}

/**
 * One more owner of a block (copy-on-write). 0 if it can't be shared: no
 * reference counts, or too many owners already (the caller copies it instead)
 */
int pmm_ref(void *frame) {
    uint64_t bit = (uint64_t) frame / BLOCKS_LEN;
    if(refs == NULL || (uint64_t) frame < KERNEL_SPACE_END || bit >= max_blocks)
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
    if(refs == NULL || bit >= max_blocks)
        return 0;
    return refs[bit] != 0;
}

uint32_t get_used_blocks() {
    uint64_t f = lock_pmm();
    uint32_t used = used_blocks;
    for(unsigned i = 0; i < MAGAZINES; i++)
        used -= magazines[i].count;
    spin_unlock_irqrestore(&pmm_lock, f);
    return used;
}

uint32_t get_max_blocks() {
    return max_blocks;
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
