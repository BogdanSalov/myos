#ifndef DRIVER_RING_H
#define DRIVER_RING_H

#include <stdint.h>
#include <string.h>
#include <libsys.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * How a program talks to a driver in user space. Common part of driver.h (the
 * driver) and driver_client.h (its client); programs use those.
 *
 * Requests and replies are entries of two rings in a VMO of the client, data
 * is in other VMOs of the client that the device reads and writes itself, so
 * nothing is copied but the entries. A ring has one producer and one consumer:
 * each side writes only its own index, on its own cache line.
 *
 * A system call is needed only to wake the other side: before it sleeps
 * the consumer sets waiting and looks once more, and the producer rings (a bit of
 * the client's event) only when it finds waiting set. A side that has work, or
 * polls, is never called.
 *
 * Neither side trusts the other: sizes come from the SETUP message, not from the
 * shared memory, indices are checked, entries are copied out before use.
 */

#define DRV_BELL_REQUEST    MX_SIGNAL_USER(0)   // the event: requests wait for the driver
#define DRV_BELL_REPLY      MX_SIGNAL_USER(1)   // replies wait for the client

#define DRV_MAX_DEPTH       256u
#define DRV_MAX_ENTRY       128u        // bytes, a multiple of 8
#define DRV_CACHE_LINE      64

typedef struct drv_ring_shared {
    __attribute__((aligned(DRV_CACHE_LINE))) uint32_t tail;     // the producer's: entries put
    __attribute__((aligned(DRV_CACHE_LINE))) uint32_t head;     // the consumer's: entries taken
    uint32_t waiting;                           // the consumer's: ring when there is something
} drv_ring_shared_t;

// One side's view
typedef struct drv_ring {
    drv_ring_shared_t *s;
    uint8_t *entries;
    uint32_t depth, entry_size;
    uint32_t pos;               // our index; the producer's may be ahead of s->tail
} drv_ring_t;

// --- The channel beside the rings, for what happens once ---------------------
#define DRV_OP_SETUP        1   // arg: depth, request size, reply size; handles: rings VMO, event
#define DRV_OP_ATTACH       2   // arg: buffer id, DRV_BUFFER_*; handle: VMO
#define DRV_OP_ALLOC        3   // arg: buffer id, size; the reply has a VMO the device can use
#define DRV_OP_DETACH       4   // arg: buffer id

#define DRV_BUFFER_READ     1u  // the device (or the driver) reads it
#define DRV_BUFFER_WRITE    2u  // writes it
#define DRV_MAX_BUFFERS     8u  // per client

typedef struct drv_msg {
    uint32_t op;
    int32_t status;             // in the reply
    uint64_t arg[3];
} drv_msg_t;

// --- The channel between devmgr and a driver (its startup handle 0) ----------
#define DRV_CTL_READY       1   // driver: it works
#define DRV_CTL_CLIENT      2   // devmgr: a client; handle: the channel to it
// devmgr closes the channel: the driver ends

static inline uint64_t drv_rings_size(uint32_t depth, uint32_t request_size, uint32_t reply_size) {
    return 2 * sizeof(drv_ring_shared_t) + (uint64_t) depth * (request_size + reply_size);
}

static inline int drv_rings_valid(uint64_t depth, uint64_t request_size, uint64_t reply_size) {
    return depth >= 1 && depth <= DRV_MAX_DEPTH && (depth & (depth - 1)) == 0 &&
           request_size && request_size <= DRV_MAX_ENTRY && request_size % 8 == 0 &&
           reply_size && reply_size <= DRV_MAX_ENTRY && reply_size % 8 == 0;
}

static inline void drv_rings_init(void *mem, uint32_t depth, uint32_t request_size, uint32_t reply_size,
                                  drv_ring_t *request, drv_ring_t *reply) {
    drv_ring_shared_t *s = (drv_ring_shared_t *) mem;
    uint8_t *entries = (uint8_t *) mem + 2 * sizeof(*s);
    *request = (drv_ring_t) { &s[0], entries, depth, request_size, 0 };
    *reply = (drv_ring_t) { &s[1], entries + (uint64_t) depth * request_size, depth, reply_size, 0 };
}

// --- Producer ----------------------------------------------------------------

// Entries that fit; more than depth: the other side broke the ring
static inline uint32_t drv_ring_room(drv_ring_t *r) {
    return r->depth - (r->pos - __atomic_load_n(&r->s->head, __ATOMIC_ACQUIRE));
}

// There must be room. Seen by the other side after drv_ring_publish
static inline void drv_ring_put(drv_ring_t *r, const void *entry) {
    memcpy(r->entries + (r->pos++ & (r->depth - 1)) * r->entry_size, entry, r->entry_size);
}

// Shows the other side what was put. 1: it sleeps, ring
static inline int drv_ring_publish(drv_ring_t *r) {
    if(__atomic_load_n(&r->s->tail, __ATOMIC_RELAXED) == r->pos)
        return 0;
    __atomic_store_n(&r->s->tail, r->pos, __ATOMIC_RELEASE);
    // The tail must be out before waiting is read (the consumer does the reverse)
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return __atomic_load_n(&r->s->waiting, __ATOMIC_RELAXED) != 0;
}

// --- Consumer ----------------------------------------------------------------

// Entries to take; more than depth: the other side broke the ring
static inline uint32_t drv_ring_count(drv_ring_t *r) {
    return __atomic_load_n(&r->s->tail, __ATOMIC_ACQUIRE) - r->pos;
}

// Copies the next one (there must be one); it stays until drv_ring_advance
static inline void drv_ring_peek(drv_ring_t *r, void *entry) {
    memcpy(entry, r->entries + (r->pos & (r->depth - 1)) * r->entry_size, r->entry_size);
}

static inline void drv_ring_advance(drv_ring_t *r) {
    __atomic_store_n(&r->s->head, ++r->pos, __ATOMIC_RELEASE);
}

// Before sleeping: 1 when there is still nothing, so the other side will ring
static inline int drv_ring_arm(drv_ring_t *r) {
    __atomic_store_n(&r->s->waiting, 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return __atomic_load_n(&r->s->tail, __ATOMIC_RELAXED) == r->pos;
}

static inline void drv_ring_disarm(drv_ring_t *r) {
    if(__atomic_load_n(&r->s->waiting, __ATOMIC_RELAXED))
        __atomic_store_n(&r->s->waiting, 0, __ATOMIC_RELAXED);
}

static inline void drv_cpu_relax(void) {
#if defined(__x86_64__)
    __builtin_ia32_pause();
#else
    __asm__ __volatile__("" ::: "memory");
#endif
}

#ifdef __cplusplus
}
#endif

#endif
