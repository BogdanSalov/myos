#ifndef ATOMIC_H
#define ATOMIC_H

#include <types.h>

/*
 * Atomic operations (lock prefixed instructions through the compiler's __atomic builtins) and
 * memory barriers: what several CPUs need to share counters and flags
 */
typedef struct {
    volatile int32_t v;
} atomic_t;

#define ATOMIC_INIT(x) {(x)}

static inline int32_t atomic_read(atomic_t *a) {
    return __atomic_load_n(&a->v, __ATOMIC_SEQ_CST);
}

static inline void atomic_set(atomic_t *a, int32_t x) {
    __atomic_store_n(&a->v, x, __ATOMIC_SEQ_CST);
}

static inline int32_t atomic_add(atomic_t *a, int32_t x) {     // returns the new value
    return __atomic_add_fetch(&a->v, x, __ATOMIC_SEQ_CST);
}

static inline int32_t atomic_inc(atomic_t *a) {
    return atomic_add(a, 1);
}

static inline int32_t atomic_dec(atomic_t *a) {
    return atomic_add(a, -1);
}

static inline int atomic_dec_and_test(atomic_t *a) {
    return atomic_add(a, -1) == 0;
}

static inline int32_t atomic_xchg(atomic_t *a, int32_t x) {    // returns the old value
    return __atomic_exchange_n(&a->v, x, __ATOMIC_SEQ_CST);
}

// If *a == expected: *a = x, returns 1. Otherwise 0
static inline int atomic_cmpxchg(atomic_t *a, int32_t expected, int32_t x) {
    return __atomic_compare_exchange_n(&a->v, &expected, x, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

// 64 bit versions on plain variables
static inline uint64_t atomic_add64(volatile uint64_t *p, uint64_t x) {
    return __atomic_add_fetch(p, x, __ATOMIC_SEQ_CST);
}

static inline int cmpxchg64(volatile uint64_t *p, uint64_t expected, uint64_t x) {
    return __atomic_compare_exchange_n(p, &expected, x, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

// Publishing data to one other CPU without a lock (a ring with one writer and
// one reader): write the data, then store_release the index; the reader does
// load_acquire of the index, then reads the data. On x86 these are plain movs
// that the compiler may not move other memory accesses across
static inline uint32_t load_acquire32(uint32_t *p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline void store_release32(uint32_t *p, uint32_t x) {
    __atomic_store_n(p, x, __ATOMIC_RELEASE);
}

// Barriers: full, and the compiler only
static inline void smp_mb() {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static inline void barrier() {
    asm volatile("" : : : "memory");
}

static inline void cpu_relax() {
    asm volatile("pause" : : : "memory");
}

#endif
