#ifndef AMD_GPUVM_H
#define AMD_GPUVM_H
#include "amd_memory.h"
#define AMD_GPUVM_NODES 64U
#define AMD_GPUVM_ENTRIES 512U
#define AMD_GPUVM_READ 1U
#define AMD_GPUVM_WRITE 2U
#define AMD_GPUVM_EXEC 4U
/* Initial implementation: low canonical 47-bit VA, four levels,
 * 4 KiB system pages, no huge pages or translate-further. Offline only. */
typedef struct {
    uint64_t *entries;
    uint64_t dma;
    unsigned used;
} amd_gpuvm_node_t;
typedef struct {
    amd_dma_allocator_t allocator;
    amd_gpuvm_node_t nodes[AMD_GPUVM_NODES];
    unsigned tables, mapped;
    int frozen;
} amd_gpuvm_t;
int amd_gpuvm_init(amd_gpuvm_t *vm);
int amd_gpuvm_fini(amd_gpuvm_t *vm);
int amd_gpuvm_map(amd_gpuvm_t *vm,uint64_t va,uint64_t dma,unsigned pages,unsigned flags);
int amd_gpuvm_unmap(amd_gpuvm_t *vm,uint64_t va,unsigned pages);
int amd_gpuvm_lookup(const amd_gpuvm_t *vm,uint64_t va,uint64_t *dma,unsigned *flags);
int amd_gpuvm_root(const amd_gpuvm_t *vm,uint64_t *root);
int amd_gpuvm_validate_range(const amd_gpuvm_t *vm,uint64_t va,uint64_t bytes,unsigned required);
#endif
