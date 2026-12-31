#include "amd_internal.h"
#include <drivers/dma_mem.h>

static int owns_range(const amd_vm_t *vm,const amd_bo_t *bo) {
    for(unsigned i=0;i<AMD_RANGE_SLOTS;i++)
        if(vm->pool.used[i].start==bo->offset &&
           vm->pool.used[i].size==bo->size)return 1;
    return 0;
}
static int owns_mapping(const amd_gpu_t *g,const amd_bo_t *bo) {
    if(!bo->cpu || !bo->size || (bo->size&(AMD_GPU_PAGE-1)) ||
       !bo->offset || (bo->offset&(AMD_GPU_PAGE-1)) ||
       !g->gart.entries || bo->offset>=g->gart.aperture ||
       bo->size>g->gart.aperture-bo->offset || !owns_range(&g->vm,bo))
        return 0;
    uint64_t first=bo->offset/AMD_GPU_PAGE,n=bo->size/AMD_GPU_PAGE,pte;
    if(first>=g->gart.pages || n>g->gart.pages-first || n>g->gart.bound ||
       amd_gfx9_pte(bo->dma,bo->writable,&pte)<0 ||
       bo->size-1>AMD_GFX9_DMA_MASK-bo->dma)return 0;
    for(uint64_t i=0;i<n;i++)
        if(g->gart.entries[first+i]!=pte+i*AMD_GPU_PAGE)return 0;
    return 1;
}
int amd_bo_alloc(amd_gpu_t *g,amd_bo_t *bo,uint64_t bytes,uint64_t align,int writable) {
    if(!g || !bo || bo->cpu || bo->size || g->hw_unsafe || g->gart.frozen ||
       !g->gart.entries || !bytes || bytes>g->gart.aperture ||
       bytes>~(uint64_t)0-(AMD_GPU_PAGE-1))return -1;
    uint64_t size=(bytes+AMD_GPU_PAGE-1)&~(AMD_GPU_PAGE-1);
    amd_bo_t b={.size=size,.writable=!!writable};
    if(amd_vm_alloc(&g->vm,size,align,&b.offset)<0)return -1;
    b.cpu=amd_dma_alloc(&g->gart.allocator,size,AMD_GFX9_DMA_MASK,&b.dma);
    if(!b.cpu)goto free_range;
    if(amd_gart_bind(&g->gart,b.offset,b.dma,(uint32_t)(size/AMD_GPU_PAGE),b.writable)<0){
        if(amd_dma_free(&g->gart.allocator,b.cpu,size,b.dma)<0){*bo=b;amd_quarantine(g);return -1;}
        goto free_range;
    }
    *bo=b;
    return 0;
free_range:
    if(amd_vm_free(&g->vm,b.offset,size)<0)amd_quarantine(g);
    return -1;
}
int amd_bo_release(amd_gpu_t *g,amd_bo_t *bo) {
    if(!g || !bo || g->hw_unsafe || g->gart.frozen)return -1;
    if(!bo->cpu && !bo->size)return 0;
    if(!owns_mapping(g,bo) ||
       amd_gart_unbind(&g->gart,bo->offset,(uint32_t)(bo->size/AMD_GPU_PAGE))<0 ||
       amd_vm_free(&g->vm,bo->offset,bo->size)<0){
        amd_quarantine(g);
        return -1;
    }
    if(amd_dma_free(&g->gart.allocator,bo->cpu,bo->size,bo->dma)<0){amd_quarantine(g);return -1;}
    *bo=(amd_bo_t){0};return 0;
}
int amd_bo_gpu_address(const amd_gpu_t *g,const amd_bo_t *bo,uint64_t off,uint64_t bytes,uint64_t *va) {
    if(!g || !bo || !va || !bytes || g->hw_unsafe || !g->gart_plan.valid ||
       !owns_mapping(g,bo) || off>=bo->size || bytes>bo->size-off ||
       g->gart_plan.start>g->gart_plan.end ||
       bo->offset>g->gart_plan.end-g->gart_plan.start ||
       bo->size-1>g->gart_plan.end-g->gart_plan.start-bo->offset)return -1;
    *va=g->gart_plan.start+bo->offset+off;
    return 0;
}
