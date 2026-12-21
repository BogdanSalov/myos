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

#include <mm/kheap.h>
#include <mm/heap.h>
#include <mm/heap_arch.h>
#include <proc/spinlock.h>
#include <panic.h>

#define MAX_AREAS 128
#define AREA_MIN (1024 * 1024)
#define LOCAL_COUNT 16
#define LOCAL_BYTES 4096
#define LOCAL_LIMIT 256

#ifdef HEAP_PROFILE
#include <proc/mutex.h>
#endif

typedef struct {
    spinlock_t spin;
#ifdef HEAP_PROFILE
    uint64_t start, max_wait, max_irq;
    size_t requests[8];
#endif
} __attribute__((aligned(HEAP_CACHE_LINE))) arena_lock_t;

static inline uint64_t arena_lock(arena_lock_t *lock) {
#ifdef HEAP_PROFILE
    // Pin the timestamp pair to one CPU even if TSCs are not synchronized.
    uint64_t flags = irq_save();
    uint64_t start = arch_heap_ticks();
    spin_lock_irqsave(&lock->spin);
    uint64_t wait = arch_heap_ticks() - start;
    lock->start = start;
    if(wait > lock->max_wait)
        lock->max_wait = wait;
    return flags;
#else
    return spin_lock_irqsave(&lock->spin);
#endif
}

static inline void arena_unlock(arena_lock_t *lock, uint64_t flags) {
#ifdef HEAP_PROFILE
    uint64_t ticks = arch_heap_ticks() - lock->start;
    if(ticks > lock->max_irq)
        lock->max_irq = ticks;
#endif
    spin_unlock_irqrestore(&lock->spin, flags);
}

#ifdef HEAP_PROFILE
static void profile_request(arena_lock_t *lock, size_t len) {
    unsigned i = 0;
    while(i < 7 && len > (16U << i))
        i++;
    lock->requests[i]++;
}

static void profile_read(kheap_stats_t *s, arena_lock_t *lock) {
    if(lock->max_wait > s->max_wait_ticks)
        s->max_wait_ticks = lock->max_wait;
    if(lock->max_irq > s->max_irq_ticks)
        s->max_irq_ticks = lock->max_irq;
    for(int i = 0; i < 8; i++)
        s->requests[i] += lock->requests[i];
}
#endif

// A stable address range routes remote frees without touching the shared lock.
// The CPU number is only a hint: migration after sampling it remains safe.
typedef struct {
    arena_lock_t lock;
    heap_info_t heap, extra;
    size_t hits, misses;
} __attribute__((aligned(HEAP_CACHE_LINE))) local_heap_t;

static local_heap_t local[LOCAL_COUNT];
// Compact directory so a shared free does not read all the arena lock lines.
static uintptr_t extra_base[LOCAL_COUNT];
static uint8_t storage[LOCAL_COUNT][LOCAL_BYTES] __attribute__((aligned(HEAP_CACHE_LINE)));
static arena_lock_t shared_lock = {.spin = SPINLOCK_INIT("kheap")};
static heap_info_t boot;
static heap_info_t areas[MAX_AREAS];
static int nareas;

void kheap_init(void) {
    heap_region_t r = arch_heap_boot();
    heap_create(&boot, r.base, r.size);
    if(!boot.size)
        panic("invalid kernel heap");
    for(int i = 0; i < LOCAL_COUNT; i++) {
        spinlock_init(&local[i].lock.spin, "local heap");
        heap_create(&local[i].heap, storage[i], LOCAL_BYTES);
    }
}

static void check_heap(heap_info_t *a) {
    if(a->corrupt)
        panic("corrupt heap at %p", a->start);
}

static void *try_alloc(heap_info_t *a, size_t len) {
    void *p = heap_alloc(a, len);
    check_heap(a);
    return p;
}

static void *first_free_locked(size_t len) {
    void *p = try_alloc(&boot, len);
    for(int i = 0; !p && i < nareas; i++)
        p = try_alloc(&areas[i], len);
    return p;
}

// One optional overflow page per local arena. Acquire and return it outside
// the lock. Another CPU may have filled the arena while we were away.
static void *local_alloc(unsigned id, size_t len) {
    local_heap_t *l = &local[id];
    uint64_t flags = arena_lock(&l->lock);
#ifdef HEAP_PROFILE
    profile_request(&l->lock, len);
#endif
    void *p = try_alloc(&l->heap, len);
    if(!p && !l->extra.size) {
        arena_unlock(&l->lock, flags);
        heap_region_t r = arch_heap_acquire(LOCAL_BYTES);
        flags = arena_lock(&l->lock);
        p = try_alloc(&l->heap, len);
        if(!p && !l->extra.size && r.base && r.size == LOCAL_BYTES) {
            heap_create(&l->extra, r.base, r.size);
            if(l->extra.size) {
                __atomic_store_n(&extra_base[id], (uintptr_t)r.base, __ATOMIC_RELEASE);
                r.base = NULL;
            }
        }
        if(r.base) {
            arena_unlock(&l->lock, flags);
            arch_heap_release(r);
            flags = arena_lock(&l->lock);
        }
    }
    if(!p && l->extra.size)
        p = try_alloc(&l->extra, len);
    if(p)
        l->hits++;
    else
        l->misses++;
    arena_unlock(&l->lock, flags);
    return p;
}

void *kmalloc(size_t len) {
    if(!len || len > (size_t)-1 - HEAP_MASK - sizeof(heap_header_t))
        return NULL;
    if(len <= LOCAL_LIMIT) {
        void *p = local_alloc(arch_heap_cpu() % LOCAL_COUNT, len);
        if(p)
            return p;
    }

    uint64_t flags = arena_lock(&shared_lock);
#ifdef HEAP_PROFILE
    if(len > LOCAL_LIMIT)
        profile_request(&shared_lock, len);
#endif
    void *p = first_free_locked(len);
    int full = nareas == MAX_AREAS;
    arena_unlock(&shared_lock, flags);
    if(p || full)
        return p;

    // PMM never runs under a heap lock. Recheck after concurrent growth or free.
    size_t size = ((len + HEAP_MASK) & ~HEAP_MASK) + sizeof(heap_header_t);
    heap_region_t r = arch_heap_acquire(size < AREA_MIN ? AREA_MIN : size);
    flags = arena_lock(&shared_lock);
    p = first_free_locked(len);
    if(!p && r.base && nareas < MAX_AREAS) {
        heap_info_t *a = &areas[nareas];
        heap_create(a, r.base, r.size);
        p = try_alloc(a, len);
        if(p) {
            nareas++;
            r.base = NULL;
        }
    }
    arena_unlock(&shared_lock, flags);
    if(r.base)
        arch_heap_release(r);
    return p;
}

static int contains(heap_info_t *a, void *ptr) {
    return (uintptr_t)ptr - (uintptr_t)a->start < a->size;
}

// Detach under the lock, return pages after unlocking. Keep one ordinary spare.
static heap_region_t release_empty(int i) {
    heap_info_t *a = &areas[i];
    if(a->used != sizeof(heap_header_t))
        return (heap_region_t){0};
    if(a->size == AREA_MIN) {
        int j = 0;
        while(j < nareas && (j == i || areas[j].used != sizeof(heap_header_t)))
            j++;
        if(j == nareas)
            return (heap_region_t){0};
    }
    heap_region_t r = {a->start, a->size};
    *a = areas[--nareas];
    return r;
}

void kfree(void *ptr) {
    if(!ptr || ((uintptr_t)ptr & HEAP_MASK))
        return;
    uintptr_t offset = (uintptr_t)ptr - (uintptr_t)storage;
    if(offset < sizeof(storage)) {
        local_heap_t *l = &local[offset / LOCAL_BYTES];
        uint64_t flags = arena_lock(&l->lock);
        heap_free(&l->heap, ptr);
        check_heap(&l->heap);
        arena_unlock(&l->lock, flags);
        return;
    }
    heap_region_t r = {0};
    for(unsigned i = 0; i < LOCAL_COUNT; i++) {
        uintptr_t base = __atomic_load_n(&extra_base[i], __ATOMIC_ACQUIRE);
        if(!base || (uintptr_t)ptr - base >= LOCAL_BYTES)
            continue;
        local_heap_t *l = &local[i];
        uint64_t flags = arena_lock(&l->lock);
        if(contains(&l->extra, ptr)) {
            heap_free(&l->extra, ptr);
            check_heap(&l->extra);
            if(l->extra.used == sizeof(heap_header_t)) {
                r = (heap_region_t){l->extra.start, l->extra.size};
                __atomic_store_n(&extra_base[i], 0, __ATOMIC_RELEASE);
                l->extra = (heap_info_t){0};
            }
            arena_unlock(&l->lock, flags);
            if(r.base)
                arch_heap_release(r);
            return;
        }
        arena_unlock(&l->lock, flags);
    }
    uint64_t flags = arena_lock(&shared_lock);
    if(contains(&boot, ptr)) {
        heap_free(&boot, ptr);
        check_heap(&boot);
    } else {
        for(int i = 0; i < nareas; i++) {
            if(!contains(&areas[i], ptr))
                continue;
            heap_free(&areas[i], ptr);
            check_heap(&areas[i]);
            r = release_empty(i);
            break;
        }
    }
    arena_unlock(&shared_lock, flags);
    if(r.base)
        arch_heap_release(r);
}

static void count_heap(kheap_stats_t *s, heap_info_t *a) {
    s->total += a->size;
    s->used += a->used;
    s->probes += a->probes;
    s->areas++;
}

void kheap_stats(kheap_stats_t *s) {
    *s = (kheap_stats_t){0};
    // Each sample is consistent within its arena. Never nest arena locks.
    for(int i = 0; i < LOCAL_COUNT; i++) {
        uint64_t flags = arena_lock(&local[i].lock);
#ifdef HEAP_PROFILE
        profile_read(s, &local[i].lock);
#endif
        count_heap(s, &local[i].heap);
        if(local[i].extra.size)
            count_heap(s, &local[i].extra);
        s->local_hits += local[i].hits;
        s->local_misses += local[i].misses;
        arena_unlock(&local[i].lock, flags);
    }
    uint64_t flags = arena_lock(&shared_lock);
#ifdef HEAP_PROFILE
    profile_read(s, &shared_lock);
#endif
    count_heap(s, &boot);
    for(int i = 0; i < nareas; i++)
        count_heap(s, &areas[i]);
    arena_unlock(&shared_lock, flags);
}

size_t get_heap_size(void) {
    kheap_stats_t s;
    kheap_stats(&s);
    return s.total;
}

size_t get_used_heap(void) {
    kheap_stats_t s;
    kheap_stats(&s);
    return s.used;
}

int kheap_areas(void) {
    kheap_stats_t s;
    kheap_stats(&s);
    return s.areas;
}
