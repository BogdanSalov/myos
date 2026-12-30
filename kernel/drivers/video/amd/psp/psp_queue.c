#include "amd_internal.h"

/* An informational query needs only its own ring/command/fence BO.
 * Map a firmware payload only when one has been separately staged.
 * No mailbox or WPTR is touched here. */
static int release_fw(amd_gpu_t *g,amd_psp_queue_t *q) {
    if(!q->fw_span)return 0;
    amd_bo_t fw={.cpu=g->psp.cpu,.dma=g->psp.dma,.offset=q->fw_offset,
                 .size=q->fw_span,.writable=0};
    uint64_t va;
    if(amd_bo_gpu_address(g,&fw,0,q->fw_span,&va)<0 ||
       amd_gart_unbind(&g->gart,q->fw_offset,(uint32_t)(q->fw_span/AMD_GPU_PAGE))<0 ||
       amd_vm_free(&g->vm,q->fw_offset,q->fw_span)<0){
        amd_quarantine(g);return -1;
    }
    q->fw_span=q->fw_offset=0;return 0;
}
int amd_psp_queue_prepare(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || g->gart.frozen || !g->gart_plan.valid ||
       g->psp_queue.cpu || (!!g->psp.cpu!=!!g->psp.size))return -1;
    amd_psp_queue_t q={0};
    if(g->psp.cpu){
        q.fw_span=((uint64_t)g->psp.size+AMD_GPU_PAGE-1)&~(AMD_GPU_PAGE-1);
        if(amd_vm_alloc(&g->vm,q.fw_span,AMD_GPU_PAGE,&q.fw_offset)<0)return -1;
        if(amd_gart_bind(&g->gart,q.fw_offset,g->psp.dma,
                         (uint32_t)(q.fw_span/AMD_GPU_PAGE),0)<0){
            if(amd_vm_free(&g->vm,q.fw_offset,q.fw_span)<0)amd_quarantine(g);
            return -1;
        }
    }
    amd_bo_t bo={0};
    if(amd_bo_alloc(g,&bo,AMD_PSP_QUEUE_BYTES,AMD_GPU_PAGE,1)<0)goto fail;
    q.cpu=bo.cpu;q.dma=bo.dma;q.offset=bo.offset;
    uint64_t va;
    if(amd_bo_gpu_address(g,&bo,0,AMD_PSP_QUEUE_BYTES,&va)<0)goto fail;
    uint8_t *cmd=(uint8_t*)q.cpu+4096;
    int r=q.fw_span?amd_psp_encode_load(cmd,AMD_PSP_CMD_BYTES,
                            g->gart_plan.start+q.fw_offset,g->psp.size,0):
                     amd_psp_encode_query(cmd,AMD_PSP_CMD_BYTES);
    if(r<0)goto fail;
    /* Ring starts empty. Actual frame is built only by amd_psp_submit. */
    q.ready=1;g->psp_queue=q;return 0;
fail:
    if(bo.cpu && amd_bo_release(g,&bo)<0){g->psp_queue=q;return -1;}
    q.cpu=NULL;q.dma=q.offset=0;
    if(g->hw_unsafe || release_fw(g,&q)<0){g->psp_queue=q;return -1;}
    return -1;
}
void amd_psp_queue_release(amd_gpu_t *g) {
    amd_psp_queue_t *q=&g->psp_queue;
    if(!q->ready || g->hw_unsafe || g->gart.frozen || q->submitted ||
       g->psp_hw.ring_attempted)return;
    amd_bo_t bo={.cpu=q->cpu,.dma=q->dma,.offset=q->offset,
                  .size=AMD_PSP_QUEUE_BYTES,.writable=1};
    if(release_fw(g,q)<0 || amd_bo_release(g,&bo)<0)return;
    *q=(amd_psp_queue_t){0};
}
