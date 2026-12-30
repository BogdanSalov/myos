#ifndef AMD_GPU_CONTEXT_H
#define AMD_GPU_CONTEXT_H
#include "amd_memory.h"
#include "amd_hw.h"
#include "memory/gpuvm.h"
#define AMD_CLIENT_VMID 1U
#define AMD_CONTEXT_BUFFERS 32U
#define AMD_CONTEXT_BO_LIMIT (64ULL<<20)
/* Internal handles are scoped to this context, not kernel object handles.
 * Generation never wraps or reuses within a context. All operations are
 * serialized by the kernel caller. DMA backing lives outside GART. */
typedef struct {
    void *cpu;
    uint64_t dma,va,size;
    uint32_t handle;
    unsigned flags;
} amd_context_bo_t;
typedef struct {
    amd_gpuvm_t vm;
    amd_range_pool_t va;
    amd_context_bo_t bo[AMD_CONTEXT_BUFFERS];
    uint32_t next_handle;
    unsigned count;
    int ready,poisoned,published;
} amd_gpu_context_t;
typedef struct {
    amd_gpu_context_t *ctx;
    amd_gart_hub_t hub[AMD_HUB_COUNT];
    unsigned vmid;
    int active;
} amd_gpuvm_binding_t;
int amd_context_create(amd_gpu_context_t *ctx,uint64_t start,uint64_t bytes);
int amd_context_alloc(amd_gpu_context_t *ctx,uint64_t bytes,uint64_t align,
                      unsigned flags,uint32_t *handle);
const amd_context_bo_t *amd_context_get(const amd_gpu_context_t *ctx,uint32_t handle);
int amd_context_validate_bo(const amd_gpu_context_t *ctx,const amd_context_bo_t *bo);
int amd_context_free(amd_gpu_context_t *ctx,uint32_t handle);
int amd_context_destroy(amd_gpu_context_t *ctx);
#endif
