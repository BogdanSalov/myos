#include "memory/context.h"
#include <drivers/dma_mem.h>

#define VA_END (1ULL<<47)
int amd_context_create(amd_gpu_context_t *c,uint64_t start,uint64_t bytes) {
    if(!c || c->ready || c->poisoned || c->count || c->vm.tables || c->vm.frozen ||
       !start || !bytes || ((start|bytes)&(AMD_GPU_PAGE-1)) ||
       start>=VA_END || bytes>VA_END-start)return -1;
    if(amd_range_init(&c->va,start,bytes)<0 || amd_gpuvm_init(&c->vm)<0)return -1;
    c->next_handle=1;c->ready=1;return 0;
}
const amd_context_bo_t *amd_context_get(const amd_gpu_context_t *c,uint32_t handle) {
    if(!c || !c->ready || c->poisoned || !handle)return NULL;
    for(unsigned i=0;i<AMD_CONTEXT_BUFFERS;i++)
        if(c->bo[i].handle==handle)return &c->bo[i];
    return NULL;
}
int amd_context_alloc(amd_gpu_context_t *c,uint64_t bytes,uint64_t align,
                      unsigned flags,uint32_t *handle) {
    if(!c || !c->ready || c->poisoned || c->vm.frozen || c->published ||
       !handle || !bytes || bytes>AMD_CONTEXT_BO_LIMIT ||
       align<AMD_GPU_PAGE || (align&(align-1)) ||
       !(flags&AMD_GPUVM_READ) || (flags&~7U) ||
       ((flags&(AMD_GPUVM_WRITE|AMD_GPUVM_EXEC))==(AMD_GPUVM_WRITE|AMD_GPUVM_EXEC)) ||
       !c->next_handle || c->next_handle==0xffffffffU)return -1;
    unsigned i=0;
    while(i<AMD_CONTEXT_BUFFERS && c->bo[i].handle)i++;
    if(i==AMD_CONTEXT_BUFFERS)return -1;
    amd_context_bo_t b={.size=(bytes+AMD_GPU_PAGE-1)&~(AMD_GPU_PAGE-1),.flags=flags};
    if(amd_range_alloc(&c->va,b.size,align,&b.va)<0)return -1;
    b.cpu=amd_dma_alloc(&c->vm.allocator,b.size,AMD_GFX9_DMA_MASK,&b.dma);
    if(!b.cpu)goto rollback;
    if(amd_gpuvm_map(&c->vm,b.va,b.dma,(unsigned)(b.size/AMD_GPU_PAGE),flags)<0){
        if(c->vm.frozen || amd_dma_free(&c->vm.allocator,b.cpu,b.size,b.dma)<0){b.handle=c->next_handle++;c->bo[i]=b;c->count++;c->poisoned=1;return -1;}
        goto rollback;
    }
    b.handle=c->next_handle++;
    c->bo[i]=b;c->count++;*handle=b.handle;return 0;
rollback:
    if(amd_range_free(&c->va,b.va,b.size)<0)c->poisoned=1;
    return -1;
}
/* Validate both allocator ownership and all PTEs before consuming an
 * object, not only before freeing it. Valid while a context is frozen. */
int amd_context_validate_bo(const amd_gpu_context_t *c,const amd_context_bo_t *b){
    if(!c || !b || !c->ready || c->poisoned || !b->handle ||
       amd_context_get(c,b->handle)!=b || !b->cpu || !b->size ||
       b->size>AMD_CONTEXT_BO_LIMIT || ((b->va|b->dma|b->size)&(AMD_GPU_PAGE-1)))
        return -1;
    int reserved=0;
    for(unsigned j=0;j<AMD_RANGE_SLOTS;j++)
        if(c->va.used[j].start==b->va && c->va.used[j].size==b->size)reserved=1;
    if(!reserved)return -1;
    for(uint64_t off=0;off<b->size;off+=AMD_GPU_PAGE){
        uint64_t dma;unsigned flags;
        if(amd_gpuvm_lookup(&c->vm,b->va+off,&dma,&flags)<0 ||
           dma!=b->dma+off || flags!=b->flags)return -1;
    }
    return 0;
}
int amd_context_free(amd_gpu_context_t *c,uint32_t handle) {
    if(!c || !c->ready || c->poisoned || c->vm.frozen || c->published || !handle)return -1;
    unsigned i=0;
    while(i<AMD_CONTEXT_BUFFERS && c->bo[i].handle!=handle)i++;
    if(i==AMD_CONTEXT_BUFFERS)return -1;
    amd_context_bo_t *b=&c->bo[i];
    if(amd_context_validate_bo(c,b)<0)goto corrupt;
    if(amd_gpuvm_unmap(&c->vm,b->va,(unsigned)(b->size/AMD_GPU_PAGE))<0 ||
       amd_range_free(&c->va,b->va,b->size)<0)goto corrupt;
    if(amd_dma_free(&c->vm.allocator,b->cpu,b->size,b->dma)<0)goto corrupt;
    *b=(amd_context_bo_t){0};c->count--;return 0;
corrupt:
    c->poisoned=1;return -1;
}
int amd_context_destroy(amd_gpu_context_t *c) {
    if(!c || !c->ready || c->poisoned || c->vm.frozen || c->published)return -1;
    for(unsigned i=0;i<AMD_CONTEXT_BUFFERS;i++)
        if(c->bo[i].handle && amd_context_free(c,c->bo[i].handle)<0)return -1;
    if(c->vm.mapped || c->count || amd_gpuvm_fini(&c->vm)<0){c->poisoned=1;return -1;}
    *c=(amd_gpu_context_t){0};return 0;
}
