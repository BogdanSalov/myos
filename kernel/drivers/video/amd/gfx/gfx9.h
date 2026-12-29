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
#endif
