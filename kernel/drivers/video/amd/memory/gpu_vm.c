#include "amd_memory.h"

/* This is the software allocator for offsets in the future GART aperture,
 * not the final GPUVM page-directory implementation. Reserve offset zero. */
int amd_vm_init(amd_vm_t *vm, uint64_t aperture) {
    if(!vm || aperture <= AMD_GPU_PAGE || (aperture & (AMD_GPU_PAGE - 1)) ||
       aperture - 1 > AMD_GFX9_MC_MASK)
        return -1;
    return amd_range_init(&vm->pool, AMD_GPU_PAGE, aperture - AMD_GPU_PAGE);
}

int amd_vm_alloc(amd_vm_t *vm, uint64_t size, uint64_t align, uint64_t *offset) {
    if(!vm || align < AMD_GPU_PAGE || !size || (size & (AMD_GPU_PAGE - 1)))
        return -1;
    return amd_range_alloc(&vm->pool, size, align, offset);
}

int amd_vm_free(amd_vm_t *vm, uint64_t offset, uint64_t size) {
    return vm ? amd_range_free(&vm->pool, offset, size) : -1;
}
