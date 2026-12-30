#include "amd_internal.h"

/* First real compute dispatch: one wave of a minimal GFX9 s_endpgm
 * shader. Completion is produced by RELEASE_MEM in the same IB.
 * This is the initial boot client of the reusable MEC submission path. */
enum amd_hw_status amd_compute_boot(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->mec_queue.ready || g->compute_context.ready)
        return AMD_HW_UNAVAILABLE;
    amd_gpu_context_t *c=&g->compute_context;
    uint32_t code,ib,fence;
    if(amd_context_create(c,AMD_GFX_TEST_VA,16ULL<<20)<0 ||
       amd_context_alloc(c,AMD_GPU_PAGE,AMD_GPU_PAGE,AMD_GPUVM_READ|AMD_GPUVM_EXEC,&code)<0 ||
       amd_context_alloc(c,AMD_GPU_PAGE,AMD_GPU_PAGE,AMD_GPUVM_READ,&ib)<0 ||
       amd_context_alloc(c,AMD_GPU_PAGE,AMD_GPU_PAGE,AMD_GPUVM_READ|AMD_GPUVM_WRITE,&fence)<0)
        goto release;
    const amd_context_bo_t *shader=amd_context_get(c,code),*f=amd_context_get(c,fence);
    if(!shader || !f)goto release;
    ((uint32_t*)shader->cpu)[0]=0xbf810000U;
    enum amd_hw_status s=amd_context_bind(g,c);
    if(s!=AMD_HW_READY)return s;
    s=g->mec_queue.start_result=amd_mec_start(g);
    if(s!=AMD_HW_READY){
        if(!g->hw_unsafe)amd_context_unbind(g);
        return s;
    }
    amd_compute_dispatch_t d={.code_va=shader->va,.code_bytes=4,.vgprs=4,.sgprs=8,
        .local={1,1,1},.groups={1,1,1},.fence_va=f->va,.fence_value=1};
    s=amd_mec_dispatch(g,c,ib,fence,&d);
    if(s!=AMD_HW_READY)return s;
    s=amd_mec_stop(g);
    if(s!=AMD_HW_READY)return s;
    s=amd_context_unbind(g);
    if(s!=AMD_HW_READY)return s;
    if(amd_context_destroy(c)<0){amd_quarantine(g);return AMD_HW_RESTORE_FAILED;}
    return AMD_HW_READY;
release:
    if(c->ready && amd_context_destroy(c)<0)amd_quarantine(g);
    return AMD_HW_UNAVAILABLE;
}
