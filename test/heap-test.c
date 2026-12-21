// Host integration test: use the real arena and kernel routing with mock IRQ/PMM.
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <mm/kheap.h>
#include <mm/heap_arch.h>
#include <proc/spinlock.h>
#include "heap_blocks.h"

static _Alignas(64) unsigned char memory[256 * 1024];
static _Thread_local unsigned cpu;
static _Thread_local int held;
static int regions;
static int fail_growth;

#ifdef HEAP_PROFILE
uint64_t irq_save(void) { return 0; }

uint64_t arch_heap_ticks(void) {
    static _Thread_local uint64_t ticks;
    return ++ticks;
}
#endif

void panic(const char *fmt, ...) {
    (void)fmt;
    abort();
}

void spinlock_init(spinlock_t *l, const char *name) {
    *l = (spinlock_t)SPINLOCK_INIT(name);
}

uint64_t spin_lock_irqsave(spinlock_t *l) {
    assert(!held++);
    while(__atomic_exchange_n(&l->locked, 1, __ATOMIC_ACQUIRE)) {}
    return 0;
}

void spin_unlock_irqrestore(spinlock_t *l, uint64_t flags) {
    assert(held-- && !flags);
    __atomic_store_n(&l->locked, 0, __ATOMIC_RELEASE);
}

unsigned arch_heap_cpu(void) { return cpu; }
heap_region_t arch_heap_boot(void) { return (heap_region_t){memory, sizeof(memory)}; }

heap_region_t arch_heap_acquire(size_t bytes) {
    assert(!held);
    if(fail_growth)
        return (heap_region_t){0};
    void *p = aligned_alloc(64, (bytes + 63) & ~(size_t)63);
    assert(p);
    __atomic_add_fetch(&regions, 1, __ATOMIC_RELAXED);
    return (heap_region_t){p, bytes};
}

void arch_heap_release(heap_region_t r) {
    assert(!held);
    __atomic_sub_fetch(&regions, 1, __ATOMIC_RELAXED);
    free(r.base);
}

static void validate(heap_info_t *a) {
    size_t used = 0, count = 0;
    assert(!a->corrupt);
    for(heap_header_t *h = a->first_header; h; h = h->next) {
        assert(block_valid(a, h));
        used += sizeof(*h);
        if(h->is_free) {
            assert(!h->next || !h->next->is_free);
            count++;
        } else {
            used += h->size;
        }
    }
    assert(a->used == used);
    for(unsigned i = 0; i < HEAP_BINS; i++) {
        assert(!!a->bins[i] == !!(a->nonempty & (1U << i)));
        heap_header_t *prev = NULL;
        for(heap_header_t *h = a->bins[i]; h; h = links(h)->next) {
            assert(count && h->is_free && block_bin(h->size) == i && links(h)->prev == prev);
            count--;
            prev = h;
        }
    }
    assert(!count);
}

static void test_arena(void) {
    heap_info_t a;
    heap_create(&a, memory + 1, 4096);
    assert(!a.size);
    heap_create(&a, memory, 16);
    assert(!a.size);
    heap_create(&a, memory, 4096);
    assert(!heap_alloc(&a, SIZE_MAX) && !heap_alloc(&a, 0));
    void *p = heap_alloc(&a, 4096 - sizeof(heap_header_t));
    assert(p);
    heap_extend(&a, 16);
    assert(a.size == 4096);
    heap_extend(&a, 4096);
    heap_extend(&a, 4096);
    assert(a.size == 12288);
    heap_free(&a, (char *)p + 1);
    heap_free(&a, (char *)p + 16);
    assert(a.used == 4096 + sizeof(heap_header_t));
    heap_free(&a, p);
    heap_free(&a, p);
    validate(&a);
    heap_create(&a, memory, sizeof(memory));
    void *all[4096];
    for(int i = 0; i < 4096; i++)
        assert((all[i] = heap_alloc(&a, 16)));
    assert(a.probes == 4096);
    for(int i = 4095; i >= 0; i--)
        heap_free(&a, all[i]);
    validate(&a);
    memset(all, 0, sizeof(all));
    for(int i = 0; i < 30000; i++) {
        int j = rand() % 256;
        if(all[j]) {
            heap_free(&a, all[j]);
            all[j] = NULL;
        } else {
            size_t n = 1 + rand() % 4096;
            all[j] = heap_alloc(&a, n);
            if(all[j])
                memset(all[j], j, n);
        }
        if(i % 31 == 0)
            validate(&a);
    }
    for(int i = 0; i < 256; i++)
        heap_free(&a, all[i]);
    validate(&a);
    assert(a.used == sizeof(heap_header_t));
    a.first_header->magic = 0;
    assert(!heap_alloc(&a, 32) && a.corrupt);
}

#define THREADS 8
static pthread_barrier_t barrier;
static unsigned char *slots[THREADS][64];

static void *worker(void *arg) {
    unsigned id = (uintptr_t)arg;
    cpu = id;
    unsigned owner = (id + 1) % THREADS;
    for(unsigned round = 0; round < 150; round++) {
        for(unsigned j = 0; j < 64; j++) {
            size_t n = j < 32 ? 32 : 1024;
            slots[id][j] = kmalloc(n);
            assert(slots[id][j]);
            memset(slots[id][j], id, n);
        }
        pthread_barrier_wait(&barrier);
        for(unsigned j = 0; j < 64; j++) {
            assert(slots[owner][j][j < 32 ? 31 : 1023] == owner);
            kfree(slots[owner][j]);
        }
        kheap_stats_t stats;
        kheap_stats(&stats);
        assert(stats.used <= stats.total);
        pthread_barrier_wait(&barrier);
    }
    return NULL;
}

int main(void) {
    test_arena();
    kheap_init();
    size_t initial = get_used_heap();
    assert(!kmalloc(0) && !kmalloc(SIZE_MAX) && !regions);
    fail_growth = 1;
    assert(!kmalloc(2000000) && !regions && get_used_heap() == initial);
    fail_growth = 0;
    void *big = kmalloc(2000000);
    assert(big && regions == 1);
    kfree(big);
    assert(!regions);
    void *small[20];
    for(int i = 0; i < 20; i++) {
        small[i] = kmalloc(256);
        assert(small[i]);
    }
    assert(regions == 1);
    cpu = 1;
    for(int i = 0; i < 20; i++)
        kfree(small[i]);
    assert(!regions && get_used_heap() == initial);
    pthread_t threads[THREADS];
    pthread_barrier_init(&barrier, NULL, THREADS);
    for(uintptr_t i = 0; i < THREADS; i++)
        assert(!pthread_create(&threads[i], NULL, worker, (void *)i));
    for(int i = 0; i < THREADS; i++)
        pthread_join(threads[i], NULL);
    assert(regions == 1 && get_used_heap() == initial + sizeof(heap_header_t));
    kheap_stats_t stats;
    kheap_stats(&stats);
    assert(stats.local_hits == THREADS * 150 * 32 + 20);
#ifdef HEAP_PROFILE
    assert(stats.max_irq_ticks >= stats.max_wait_ticks && stats.max_wait_ticks);
    assert(stats.requests[1] + stats.requests[4] == stats.local_hits && stats.requests[7] == 2);
#endif
    puts("heap: arena invariants, overflow, growth, remote free and concurrent stats passed");
}
