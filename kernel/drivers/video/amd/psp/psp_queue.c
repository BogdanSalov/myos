#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* Build a host-owned, OFFLINE PSP GPCOM ring, command and fence. The GPU VA
 * values are hypothetical until the GART is enabled. Never send a mailbox
 * command, advance a hardware pointer or authenticate firmware here. */
int amd_psp_queue_prepare(amd_gpu_t *g) {
    if(g->hw_unsafe || g->gart.frozen || !g->gart_plan.valid || !g->psp.cpu || !g->psp.size || g->psp_queue.cpu)
        return -1;
    amd_psp_queue_t q = {0};
    q.fw_span = ((uint64_t)g->psp.size + AMD_GPU_PAGE - 1) & ~(AMD_GPU_PAGE - 1);
    if(amd_vm_alloc(&g->vm, q.fw_span, AMD_GPU_PAGE, &q.fw_offset) < 0)
        return -1;
    if(amd_gart_bind(&g->gart, q.fw_offset, g->psp.dma,
                     (uint32_t)(q.fw_span / AMD_GPU_PAGE), 0) < 0)
        goto free_fw;
    if(amd_vm_alloc(&g->vm, AMD_PSP_QUEUE_BYTES, AMD_GPU_PAGE, &q.offset) < 0)
        goto unbind_fw;
    q.cpu = dma_alloc_coherent(AMD_PSP_QUEUE_BYTES, AMD_GFX9_DMA_MASK, &q.dma);
    if(!q.cpu)
        goto free_queue;
    if(amd_gart_bind(&g->gart, q.offset, q.dma, 3, 1) < 0)
        goto free_dma;
    uint64_t va = g->gart_plan.start + q.offset;
    uint8_t *ring = q.cpu;
    if(amd_psp_encode_load(ring + 4096, AMD_PSP_CMD_BYTES,
                           g->gart_plan.start + q.fw_offset, g->psp.size, 0) < 0 ||
       amd_psp_encode_frame(ring, AMD_PSP_FRAME_BYTES,
                            va + 4096, va + 8192, 1) < 0)
        goto unbind_queue;
    q.sequence=1;
    q.next_wptr=AMD_PSP_FRAME_BYTES/4;
    q.ready = 1;
    g->psp_queue = q;
    return 0;
unbind_queue:
    amd_gart_unbind(&g->gart, q.offset, 3);
free_dma:
    dma_free_coherent(q.cpu, AMD_PSP_QUEUE_BYTES);
free_queue:
    amd_vm_free(&g->vm, q.offset, AMD_PSP_QUEUE_BYTES);
unbind_fw:
    amd_gart_unbind(&g->gart, q.fw_offset, (uint32_t)(q.fw_span / AMD_GPU_PAGE));
free_fw:
    amd_vm_free(&g->vm, q.fw_offset, q.fw_span);
    return -1;
}
void amd_psp_queue_release(amd_gpu_t *g) {
    amd_psp_queue_t *q = &g->psp_queue;
    if(!q->ready || g->hw_unsafe || g->gart.frozen || q->submitted)
        return;
    amd_gart_unbind(&g->gart, q->offset, 3);
    amd_gart_unbind(&g->gart, q->fw_offset, (uint32_t)(q->fw_span / AMD_GPU_PAGE));
    amd_vm_free(&g->vm, q->offset, AMD_PSP_QUEUE_BYTES);
    amd_vm_free(&g->vm, q->fw_offset, q->fw_span);
    dma_free_coherent(q->cpu, AMD_PSP_QUEUE_BYTES);
    *q = (amd_psp_queue_t){0};
}
