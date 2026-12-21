#ifndef MM_OBJECT_CACHE_H
#define MM_OBJECT_CACHE_H
#include <mm/heap_arch.h>

// Four fixed slots per CPU shard. A remote free clears the owner's bit.
// Overflow objects always go through the ordinary kernel allocator.
#define OBJECT_SHARDS 16
#define OBJECT_SLOTS 4
typedef struct {
    unsigned mask;
} __attribute__((aligned(HEAP_CACHE_LINE))) object_shard_t;

typedef struct {
    object_shard_t shards[OBJECT_SHARDS];
    void *storage;
    size_t stride, size;
} object_cache_t;

#define OBJECT_CACHE(name, type) \
    static struct { type value; } __attribute__((aligned(HEAP_CACHE_LINE))) \
        name##_slots[OBJECT_SHARDS * OBJECT_SLOTS]; \
    static object_cache_t name = {.storage = name##_slots, \
        .stride = sizeof(name##_slots[0]), .size = sizeof(type)}

void *object_alloc(object_cache_t *cache);
void object_free(object_cache_t *cache, void *ptr);
#endif
