#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* Private GFX9 VMID1, four levels, 512-entry leaves. Other VMIDs,
 * VMID0 GART, global caches and display registers are never written. */
static void regs(const amd_hub_regs_t *h,uint32_t r[7]){
    unsigned n=2*AMD_CLIENT_VMID;
    r[0]=h->pt_base0+n;r[1]=r[0]+1;
    r[2]=h->pt_start0+n;r[3]=r[2]+1;
    r[4]=h->pt_end0+n;r[5]=r[4]+1;
    r[6]=h->context0+AMD_CLIENT_VMID;
}
static int rd(amd_gpu_t *g,const amd_hub_regs_t *h,uint32_t r,uint32_t *v){
    return amd_soc15_read(g,h->base,r,v);
}
static int put(amd_gpu_t *g,const amd_hub_regs_t *h,uint32_t r,uint32_t v){
    uint32_t actual;
    return amd_soc15_write(g,h->base,r,v)<0 || rd(g,h,r,&actual)<0 ||
           actual!=v ? -1:0;
}
static enum amd_hw_status unsafe(amd_gpu_t *g){
    amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
}
static enum amd_hw_status restore(amd_gpu_t *g){
    amd_gpuvm_binding_t *b=&g->client_vm;
    for(unsigned j=AMD_HUB_COUNT;j;j--){
        unsigned i=j-1;amd_gart_hub_t *s=&b->hub[i];
        if(!s->touched)continue;
        const amd_hub_regs_t *h=amd_hubs[i];uint32_t r[7];regs(h,r);
        if(put(g,h,r[6],s->saved[6])<0)return unsafe(g);
        s->enabled=0;
    }
    for(unsigned j=AMD_HUB_COUNT;j;j--){
        unsigned i=j-1;amd_gart_hub_t *s=&b->hub[i];
        if(!s->touched)continue;
        const amd_hub_regs_t *h=amd_hubs[i];uint32_t r[7];regs(h,r);
        while(s->touched){
            unsigned k=--s->touched;
            if(k<6 && put(g,h,r[k],s->saved[k])<0)return unsafe(g);
        }
        if(amd_tlb_invalidate_client(g,h)!=AMD_HW_READY)return unsafe(g);
    }
    b->ctx->vm.frozen=0;*b=(amd_gpuvm_binding_t){0};return AMD_HW_READY;
}
enum amd_hw_status amd_context_bind(amd_gpu_t *g,amd_gpu_context_t *c){
    if(!g || !c || !g->asic || g->asic->device!=AMD_DEVICE_LUCIENNE ||
       g->hw_unsafe || !amd_dma_healthy(&g->gart.allocator) || !g->gart_active || !g->gart.frozen ||
       g->client_vm.ctx || !c->ready || c->poisoned || c->published ||
       c->vm.frozen || !c->vm.mapped || !amd_pci_accessible(g->dev) ||
       c->vm.allocator.owner!=g->gart.allocator.owner ||
       c->vm.allocator.alloc!=g->gart.allocator.alloc ||
       !g->gfx_firmware.ready || !g->gfx_firmware.count ||
       g->gfx_firmware.loaded!=g->gfx_firmware.count)return AMD_HW_UNAVAILABLE;
    /* All GPUVM mappings must belong to known context BOs before bind. */
    uint64_t pages=0;unsigned count=0;
    for(unsigned i=0;i<AMD_CONTEXT_BUFFERS;i++){
        const amd_context_bo_t *bo=&c->bo[i];
        if(!bo->handle)continue;
        if(amd_context_validate_bo(c,bo)<0)return AMD_HW_UNAVAILABLE;
        pages+=bo->size/AMD_GPU_PAGE;count++;
    }
    if(count!=c->count || pages!=c->vm.mapped)return AMD_HW_UNAVAILABLE;
    uint64_t root;
    if(amd_gpuvm_root(&c->vm,&root)<0 || !c->va.region.start ||
       !c->va.region.size || c->va.region.start>=(1ULL<<47) ||
       c->va.region.size>(1ULL<<47)-c->va.region.start ||
       ((c->va.region.start|c->va.region.size)&(AMD_GPU_PAGE-1)))
        return AMD_HW_UNAVAILABLE;
    amd_gpuvm_binding_t *b=&g->client_vm;
    *b=(amd_gpuvm_binding_t){0};
    for(unsigned i=0;i<AMD_HUB_COUNT;i++){
        const amd_hub_regs_t *h=amd_hubs[i];uint32_t r[7],v,l1,l2;regs(h,r);
        /* Require VMID0 active and every other context disabled, including
         * the reserved diagnostic context. Do not steal a firmware VMID. */
        for(unsigned k=0;k<16;k++){
            if(rd(g,h,h->context0+k,&v)<0 || v==0xffffffffU)return AMD_HW_UNAVAILABLE;
            if(!!(v&1U)!=(k==0))return AMD_HW_BUSY;
        }
        if(rd(g,h,h->l1,&l1)<0 || rd(g,h,h->l2,&l2)<0 ||
           l1==0xffffffffU || l2==0xffffffffU || !(l1&l2&1U))return AMD_HW_UNAVAILABLE;
        for(unsigned k=0;k<7;k++){
            if(rd(g,h,r[k],&b->hub[i].saved[k])<0 ||
               ((k&1U || k==6) && b->hub[i].saved[k]==0xffffffffU))
                return AMD_HW_UNAVAILABLE;
        }
        if(b->hub[i].saved[6]&1U)return AMD_HW_BUSY;
    }
    uint64_t start=c->va.region.start>>12,end=(c->va.region.start+c->va.region.size-1)>>12;
    uint32_t values[]={(uint32_t)root,(uint32_t)(root>>32),(uint32_t)start,
                       (uint32_t)(start>>32),(uint32_t)end,(uint32_t)(end>>32)};
    b->ctx=c;b->vmid=AMD_CLIENT_VMID;c->vm.frozen=1;dma_wmb();
    enum amd_hw_status result=AMD_HW_UNAVAILABLE;
    for(unsigned i=0;i<AMD_HUB_COUNT;i++){
        const amd_hub_regs_t *h=amd_hubs[i];amd_gart_hub_t *s=&b->hub[i];uint32_t r[7],v;regs(h,r);
        if(rd(g,h,r[6],&v)<0 || v!=s->saved[6])return unsafe(g);
        for(unsigned k=0;k<6;k++){
            s->touched=k+1;
            if(put(g,h,r[k],values[k])<0)goto fail;
        }
        result=amd_tlb_invalidate_client(g,h);
        if(result!=AMD_HW_READY)goto fail;
        if(rd(g,h,r[6],&v)<0 || v!=s->saved[6])return unsafe(g);
        /* Depth=3, hardware block field=0 (512 PTEs), no retry or
         * fault-to-default-page redirect. This is a trusted-only VM;
         * fault IRQ handling and recovery are not implemented yet. */
        uint32_t ctrl=(s->saved[6]&~0x007fffffU)|7U;
        result=AMD_HW_UNAVAILABLE;s->touched=7;
        if(put(g,h,r[6],ctrl)<0)goto fail;
        s->enabled=1;
        result=amd_tlb_invalidate_client(g,h);
        if(result!=AMD_HW_READY)goto fail;
        result=AMD_HW_UNAVAILABLE;
    }
    b->active=1;return AMD_HW_READY;
fail:
    if(result==AMD_HW_RESTORE_FAILED || result==AMD_HW_TIMEOUT)return unsafe(g);
    return restore(g)==AMD_HW_READY?result:AMD_HW_RESTORE_FAILED;
}
enum amd_hw_status amd_context_unbind(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->client_vm.ctx || !g->client_vm.active ||
       g->client_vm.ctx->published || g->mec_queue.active || g->mec_queue.inflight)return AMD_HW_UNAVAILABLE;
    /* Once CP consumes commands, a future scheduler must prove quiescence
     * before unbind. Until that exists, published contexts are pinned. */
    return restore(g);
}

/* Updates are deliberately performed at a queue-idle boundary. Disable
 * both VMID contexts and flush before freeing any leaf or backing page.
 * A caller can then allocate/free multiple BOs as one update batch.
 * Failure to rebind leaves a valid offline context, not a live stale root. */
enum amd_hw_status amd_context_update_begin(amd_gpu_t *g,amd_gpu_context_t *c){
    if(!g || !c || g->hw_unsafe || g->client_vm.ctx!=c ||
       !g->client_vm.active || c->published || g->mec_queue.inflight ||
       g->mec_queue.active)return AMD_HW_BUSY;
    return amd_context_unbind(g);
}
enum amd_hw_status amd_context_update_end(amd_gpu_t *g,amd_gpu_context_t *c){
    if(!g || !c || g->hw_unsafe || g->client_vm.ctx ||
       c->published || c->vm.frozen || g->mec_queue.active ||
       g->mec_queue.inflight)return AMD_HW_BUSY;
    return amd_context_bind(g,c);
}
