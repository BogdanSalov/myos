#ifndef AMD_GFX9_H
#define AMD_GFX9_H
#include "amd_memory.h"
#include "memory/gpuvm.h"
#define AMD_GFX_TEST_WORD 0x9a17c0deU
#define AMD_GFX_TEST_VA 0x400000000ULL
typedef struct {
    uint32_t *words;
    unsigned capacity, used;
} amd_pm4_t;
typedef struct {
    uint32_t grbm, grbm2, cp, me, mec, rb_control, rptr;
    uint64_t wptr;
    int valid;
} amd_gfx_hw_t;
typedef struct {
    amd_bo_t bo;
    amd_gpuvm_t vm;
    amd_pm4_t pm4;
    uint64_t root, data_va;
    int prepared;
} amd_gfx_test_t;
int amd_pm4_init(amd_pm4_t *p,uint32_t *words,unsigned capacity);
int amd_pm4_write32(amd_pm4_t *p,uint64_t va,uint32_t value);
int amd_pm4_pad(amd_pm4_t *p,unsigned alignment);
int amd_pm4_release64(amd_pm4_t *p,uint64_t va,uint64_t sequence);
int amd_pm4_wait32(amd_pm4_t *p,uint64_t va,uint32_t value);
int amd_pm4_ib(amd_pm4_t *p,uint64_t va,unsigned dwords,unsigned vmid);

/* Trusted compiler/driver metadata for the initial GFX9 wave64 compute
 * path. Scratch/traps, indirect dispatch and wave32 are not supported. */
typedef struct {
    uint64_t code_va, code_bytes;
    unsigned vgprs, sgprs, lds_bytes;
    unsigned local[3], groups[3];
    unsigned user_count;
    uint32_t user_data[16];
    uint64_t fence_va, fence_value;
} amd_compute_dispatch_t;
int amd_pm4_compute(amd_pm4_t *p,const amd_gpuvm_t *vm,
                    const amd_compute_dispatch_t *dispatch);
/* First graphics client: fixed single-sample 64x64 RGBA8 render target. */
#define AMD_TRIANGLE_WIDTH 64U
#define AMD_TRIANGLE_BYTES (AMD_TRIANGLE_WIDTH*AMD_TRIANGLE_WIDTH*4U)
typedef struct {
    amd_bo_t ring;
    uint64_t ring_va;
    uint32_t saved[13], saved_me;
    unsigned wptr, touched, stage, red_pixels, unexpected_pixels;
    unsigned blocker; /* 1 prereq, 2 firmware, 3 CP state, 4 ring ownership, 5 MMIO, 6 BO */
    uint32_t blocker_reg, blocker_value;
    int ready, attempted, active, verified;
} amd_graphics_boot_t;
int amd_pm4_triangle(amd_pm4_t *p,const amd_gpuvm_t *vm,uint64_t vs,uint64_t ps,
                     uint64_t color,uint64_t fence);
int amd_triangle_verify(const volatile uint32_t *pixels,unsigned *red,unsigned *bad);
#endif
