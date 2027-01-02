#ifndef AMD_SDMA_H
#define AMD_SDMA_H
#include <types.h>
#include "amd_memory.h"
#define AMD_SDMA_RING_BYTES 4096U
#define AMD_SDMA_QUEUE_RING 16384U
#define AMD_SDMA_QUEUE_JOBS 8U /* a power of two; they fit in the ring */
#define AMD_SDMA_QUEUE_REGS 7U
#define AMD_SDMA_TEST_BYTES (4U*4096U)
#define AMD_SDMA_COPY_MAX (4U*1024U*1024U)
#define AMD_SDMA_TEST_WORD 0x5a17c0deU

/* Monotonic software cursors in DWORDs; hardware pointers are in bytes.
 * Leave one DWORD unused to distinguish full and empty. Offline only. */
typedef struct {
    uint32_t *words;
    uint32_t capacity;
    uint64_t read, write;
} amd_sdma_ring_t;
typedef struct {
    uint32_t status, f32, rb_control, ib_control;
    uint64_t rptr, wptr;
    int valid;
} amd_sdma_hw_t;
typedef struct {
    uint32_t rb_control, base_lo, base_hi, rptr_addr_lo, rptr_addr_hi;
    uint32_t wptr_lo, wptr_hi;
    int valid;
} amd_sdma_ring_config_t;
int amd_sdma_ring_config(uint64_t va,uint64_t wb,uint32_t bytes,uint64_t write_dw,
                         amd_sdma_ring_config_t *out);
typedef struct {
    amd_bo_t bo;
    amd_sdma_ring_t ring;
    uint64_t src_va, dst_va, fence_va;
    uint32_t sequence;
    int prepared, attempted, submitted, completed, restored;
    amd_sdma_ring_config_t config;
} amd_sdma_test_t;
/* The runtime queue (queue.c): the ring, then a page with the fence */
typedef struct {
    amd_bo_t bo;
    amd_sdma_ring_t ring;
    amd_sdma_ring_config_t config;
    uint64_t va, jobs, bytes;
    struct { uint32_t sequence; uint64_t end; } job[AMD_SDMA_QUEUE_JOBS];
    unsigned head, tail, touched, failures;
    uint32_t sequence, done, control; /* the last job started and finished */
    uint32_t saved[AMD_SDMA_QUEUE_REGS], saved_f32;
    int active;
} amd_sdma_queue_t;
int amd_sdma_ring_init(amd_sdma_ring_t *r,uint32_t *words,uint32_t capacity);
int amd_sdma_ring_push(amd_sdma_ring_t *r,const uint32_t *words,uint32_t count);
int amd_sdma_ring_retire(amd_sdma_ring_t *r,uint64_t read_bytes);
int amd_sdma_ring_pad(amd_sdma_ring_t *r,uint32_t alignment);
int amd_sdma_write32(amd_sdma_ring_t *r,uint64_t dst,uint32_t value);
int amd_sdma_copy(amd_sdma_ring_t *r,uint64_t src,uint64_t dst,uint32_t bytes);
int amd_sdma_fence(amd_sdma_ring_t *r,uint64_t dst,uint32_t seq);
int amd_sdma_trap(amd_sdma_ring_t *r);
int amd_sdma_test_result(const amd_sdma_test_t *t);
#endif
