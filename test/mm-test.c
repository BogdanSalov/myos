#include "pmm-host.h"
#include "page_index.h"
#include "vma_index.h"
#include <mm/object_cache.h>

extern void *malloc(size_t);
extern void free(void *);
#define CHECK(x) do { if(!(x)) { printf("memory test line %d\n", __LINE__); abort(); } } while(0)
static unsigned heap_live;
void *kmalloc(size_t n) { heap_live++; return malloc(n); }
void kfree(void *p) { if(p) heap_live--; free(p); }
unsigned arch_heap_cpu(void) { return host_cpu; }

static unsigned seed = 343;
static unsigned next(void) {
    seed = seed * 1664525U + 1013904223U;
    return seed;
}

static void test_runs(void) {
    static frame_index_t idx;
    uint32_t words[10];
    for(unsigned k = 0; k < 30000; k++) {
        unsigned end = 2 + next() % 318;
        unsigned count = 1 + next() % 98;
        for(int i = 0; i < 10; i++)
            words[i] = next() % 3 ? 0 : next();
        words[0] |= 1;
        idx.run = next() % 321;
        int found = frame_run(&idx, words, count, end);
        unsigned run = 0, longest = 0;
        for(unsigned i = 1; i < end; i++) {
            run = (words[i/32] & (1U << (i%32))) ? 0 : run+1;
            if(run > longest)
                longest = run;
        }
        CHECK((found >= 0) == (longest >= count));
        if(found >= 0) {
            CHECK(found > 0 && found + count <= end);
            for(unsigned i = found; i < found + count; i++)
                CHECK(!(words[i/32] & (1U << (i%32))));
        }
    }
}

// Force a transition at each summary boundary, including the last frame
// mapped by the 64 GiB direct map. No actual backing RAM is required.
static void test_summary(void) {
    static frame_index_t idx;
    static uint32_t bits[BITMAP_LEN];
    for(unsigned i = 0; i < BITMAP_LEN; i++)
        bits[i] = BYTE_SET;
    unsigned words[] = {1, 63, 64, 4095, 4096, 262143, 262144, BITMAP_LEN-1};
    for(unsigned i = 0; i < sizeof(words)/sizeof(words[0]); i++) {
        unsigned w = words[i];
        bits[w] = 0x7fffffff;
        frame_update(&idx, w, bits[w]);
    }
    for(unsigned i = 0; i < sizeof(words)/sizeof(words[0]); i++) {
        unsigned w = words[i];
        CHECK(frame_find(&idx, bits) == (int)(w * 32 + 31));
        bits[w] = BYTE_SET;
        frame_update(&idx, w, bits[w]);
    }
    CHECK(frame_find(&idx, bits) == -1);
}

static void test_frames(void) {
    ram_range_t region = {.base = KERNEL_SPACE_END, .size = 517 * BLOCKS_LEN};
    pmm_init(&region, 1);
    unsigned initial = get_used_blocks();
    void *frames[520];
    unsigned n = 0;
    for(host_cpu = 0; host_cpu < 8; host_cpu++) {
        frames[n] = pmm_malloc();
        CHECK(frames[n++]);
    }
    n += pmm_alloc_batch(frames + n, 520 - n);
    CHECK(n == get_max_blocks() - initial && !pmm_malloc());
    for(unsigned i = 0; i < n; i++) {
        CHECK((uintptr_t)frames[i] < KERNEL_SPACE_END + region.size);
        for(unsigned j = 0; j < i; j++)
            CHECK(frames[j] != frames[i]);
    }
    CHECK(pmm_ref(frames[0]));
    pmm_free_batch(frames, n);
    CHECK(!pmm_shared(frames[0]) && get_used_blocks() == initial + 1);
    pmm_free(frames[0]);
    CHECK(get_used_blocks() == initial);
    uintptr_t first = (uintptr_t)initial * BLOCKS_LEN;
    CHECK(!pmm_malloc_contiguous_below(33, first + 33 * BLOCKS_LEN - 2));
    CHECK((uintptr_t)pmm_malloc_contiguous_below(33, first + 33 * BLOCKS_LEN - 1) == first);
    pmm_free_range((void *)first, 33);
    void *one = pmm_malloc();
    pmm_free(one);
    // All free frames fit only after draining the local reserve.
    CHECK((uintptr_t)pmm_malloc_contiguous(n) == first);
    pmm_free_range((void *)first, n);
    pmm_stats_t counters;
    pmm_stats(&counters);
    CHECK(counters.drains && !counters.cached && get_used_blocks() == initial);
}

static void test_index(void) {
    unsigned initial = get_used_blocks();
    pc_key_t key = {.mnt = (void *)0x1000, .ino = 17};
    pc_file_t *f = pc_entry(&key, 1ULL << 40);
    CHECK(f && pc_lookup(&key) == f);
    void *p = pmm_malloc(), *q = pmm_malloc();
    CHECK(pc_store(f, 0, (uintptr_t)p));
    CHECK(pc_store(f, (1U << 28) - 1, (uintptr_t)q));
    CHECK(pc_get(f, 0) == (uintptr_t)p && !pc_get(f, 512));
    CHECK(pc_get(f, (1U << 28) - 1) == (uintptr_t)q);
    // What is taken goes with a reference, up to the first gap
    void *taken[4];
    CHECK(pc_take(f, 0, taken, 4) == 1 && taken[0] == p);
    pmm_free(taken[0]);
    pmm_free(p);
    pc_shrink(2);
    CHECK(pagecache_pages() == 1 && f->resident == 1 && pmm_shared(q));
    pmm_free(q);
    pc_shrink(1);
    CHECK(!pc_lookup(&key) && !pagecache_pages());
    for(int i = 0; i < 400; i++) {
        key.ino = i + 1;
        f = pc_entry(&key, 4097);
        CHECK(f && f == pc_lookup(&key));
        void *page = pmm_malloc();
        CHECK(page && pc_store(f, 1, (uintptr_t)page));
        pmm_free(page);
    }
    while((f = pc_drop_start_mount(key.mnt)) != NULL) {
        key.ino = f->ino;
        CHECK(!pc_lookup(&key));
        while(pc_drop_some(f)) {}
    }
    CHECK(!pagecache_pages() && !heap_live && get_used_blocks() == initial);
}

OBJECT_CACHE(pool, vm_area_t);
static void test_vma(void) {
    static aspace_t as;
    vm_area_t *a[12];
    for(int i = 0; i < 12; i++) {
        a[i] = object_alloc(&pool);
        uint64_t start = vma_gap(&as, 0, PAGE_SIZE);
        CHECK(start == MMAP_BASE + (uint64_t)i * PAGE_SIZE);
        *a[i] = (vm_area_t){.start=start, .end=start+PAGE_SIZE};
        vma_insert(&as, a[i]);
        CHECK(vma_find(&as, start) == a[i] && vma_find(&as, start + 1) == a[i]);
    }
    CHECK(as.count == 12 && heap_live == 8);
    vma_invalidate(&as);
    a[3]->next = a[5];
    CHECK(vma_gap(&as, 0, PAGE_SIZE) == a[4]->start);
    CHECK(!vma_find(&as, a[4]->start));
    host_cpu++;
    for(int i = 0; i < 12; i++)
        object_free(&pool, a[i]);
    CHECK(!heap_live);
}

int main(void) {
    test_runs();
    test_summary();
    test_frames();
    test_index();
    test_vma();
    printf("memory: bitmap, DMA, reserves, sharing, sparse eviction, VMA and remote free passed\n");
    return 0;
}
