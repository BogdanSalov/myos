#include "amd_internal.h"

/* First real compute dispatch: one wave of a minimal GFX9 s_endpgm
 * shader. Completion is produced by RELEASE_MEM in the same IB.
 * This is the initial boot client of the reusable MEC submission path. */
enum amd_hw_status amd_compute_boot(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->mec_queue.ready || g->compute_context.ready)
        return AMD_HW_UNAVAILABLE;
    g->rlc.result=amd_rlc_start(g);
    if(g->rlc.result!=AMD_HW_READY)return g->rlc.result;
    amd_gpu_context_t *c=&g->compute_context;
    c->vm.allocator=g->gart.allocator;
    uint32_t code,ib,fence;
    enum amd_hw_status s=AMD_HW_UNAVAILABLE;
    if(amd_context_create(c,AMD_GFX_TEST_VA,16ULL<<20)<0 ||
       amd_context_alloc(c,AMD_GPU_PAGE,AMD_GPU_PAGE,AMD_GPUVM_READ|AMD_GPUVM_EXEC,&code)<0 ||
       amd_context_alloc(c,AMD_GPU_PAGE,AMD_GPU_PAGE,AMD_GPUVM_READ,&ib)<0 ||
       amd_context_alloc(c,AMD_GPU_PAGE,AMD_GPU_PAGE,AMD_GPUVM_READ|AMD_GPUVM_WRITE,&fence)<0)
        goto release;
    const amd_context_bo_t *shader=amd_context_get(c,code),*f=amd_context_get(c,fence);
    if(!shader || !f)goto release;
    ((uint32_t*)shader->cpu)[0]=0xbf810000U;
    s=amd_context_bind(g,c);
    if(s!=AMD_HW_READY)goto release;
    s=g->mec_queue.start_result=amd_mec_start(g);
    if(s!=AMD_HW_READY)goto release;
    amd_compute_dispatch_t d={.code_va=shader->va,.code_bytes=4,.vgprs=4,.sgprs=8,
        .local={1,1,1},.groups={1,1,1},.fence_va=f->va,.fence_value=g->mec_queue.last_fence+1};
    s=amd_mec_dispatch(g,c,ib,fence,&d);
    if(s!=AMD_HW_READY)goto release;
    s=amd_mec_stop(g);
    if(s!=AMD_HW_READY)return s;
    s=amd_context_unbind(g);
    if(s!=AMD_HW_READY)return s;
    if(amd_context_destroy(c)<0){amd_quarantine(g);return AMD_HW_RESTORE_FAILED;}
    return AMD_HW_READY;
release:
    /* A refusal before publishing work may still leave a bound VM or
     * an empty active HQD. Tear down in dependency order. Never free
     * memory after a timeout/uncertain state. */
    if(g->hw_unsafe || c->published || g->mec_queue.inflight)return s;
    if(g->mec_queue.active && amd_mec_stop(g)!=AMD_HW_READY)return AMD_HW_RESTORE_FAILED;
    if(g->client_vm.ctx==c && amd_context_unbind(g)!=AMD_HW_READY)return AMD_HW_RESTORE_FAILED;
    if(c->ready && amd_context_destroy(c)<0){amd_quarantine(g);return AMD_HW_RESTORE_FAILED;}
    return s;
}
