#include <mm/object_cache.h>
#include <mm/kheap.h>

void *object_alloc(object_cache_t *cache) {
    unsigned id = arch_heap_cpu() % OBJECT_SHARDS;
    unsigned *mask = &cache->shards[id].mask;
    unsigned old = __atomic_load_n(mask, __ATOMIC_RELAXED);
    while(old != (1U << OBJECT_SLOTS) - 1) {
        unsigned bit = __builtin_ctz(~old);
        if(__atomic_compare_exchange_n(mask, &old, old | (1U << bit), 0,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return (uint8_t *)cache->storage + (id * OBJECT_SLOTS + bit) * cache->stride;
    }
    return kmalloc(cache->size);
}

void object_free(object_cache_t *cache, void *ptr) {
    uintptr_t off = (uintptr_t)ptr - (uintptr_t)cache->storage;
    if(off >= OBJECT_SHARDS * OBJECT_SLOTS * cache->stride) {
        kfree(ptr);
        return;
    }
    unsigned index = off / cache->stride;
    __atomic_fetch_and(&cache->shards[index / OBJECT_SLOTS].mask,
                       ~(1U << (index % OBJECT_SLOTS)), __ATOMIC_RELEASE);
}
