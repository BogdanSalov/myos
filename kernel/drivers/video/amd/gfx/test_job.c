#include "amd_internal.h"

/* Build a private address space and a two-page PM4 job. Nothing is
 * published to a hardware VMID or CP register. The VM owns only tables,
 * while the BO owns the backing memory and its separate offline GART map. */
int amd_gfx_prepare(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || g->gart.frozen || g->prepare_state!=1 ||
       g->gfx_test.prepared || g->gfx_test.bo.cpu || g->gfx_test.vm.tables)return -1;
    amd_gfx_test_t *t=&g->gfx_test;
    if(amd_bo_alloc(g,&t->bo,2*AMD_GPU_PAGE,AMD_GPU_PAGE,1)<0)return -1;
    t->vm.allocator=g->gart.allocator;
    if(amd_gpuvm_init(&t->vm)<0 ||
       amd_gpuvm_map(&t->vm,AMD_GFX_TEST_VA,t->bo.dma,1,AMD_GPUVM_READ)<0 ||
       amd_gpuvm_map(&t->vm,AMD_GFX_TEST_VA+AMD_GPU_PAGE,t->bo.dma+AMD_GPU_PAGE,1,
                     AMD_GPUVM_READ|AMD_GPUVM_WRITE)<0 ||
       amd_gpuvm_root(&t->vm,&t->root)<0)goto fail;
    t->data_va=AMD_GFX_TEST_VA+AMD_GPU_PAGE;
    if(amd_pm4_init(&t->pm4,t->bo.cpu,AMD_GPU_PAGE/4)<0 ||
       amd_pm4_write32(&t->pm4,t->data_va,AMD_GFX_TEST_WORD)<0 ||
       amd_pm4_pad(&t->pm4,8)<0)goto fail;
    t->prepared=1;return 0;
fail:
    amd_gfx_release(g);return -1;
}
void amd_gfx_release(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || g->gart.frozen || g->gfx_test.vm.frozen)return;
    amd_gfx_test_t *t=&g->gfx_test;
    if(amd_gpuvm_fini(&t->vm)<0 || amd_bo_release(g,&t->bo)<0){
        amd_quarantine(g);return;
    }
    *t=(amd_gfx_test_t){0};
}
