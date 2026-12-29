#include "amd_internal.h"
#include "psp_regs.h"
#include "core/timeout.h"
#include <drivers/dma_mem.h>

/* Single boot-thread command in flight. No generic MMIO command interface
 * and no user-supplied command buffers. A failed fence pins every resource. */
enum amd_hw_status amd_psp_submit(amd_gpu_t *g,uint32_t command) {
    if(!g || g->hw_unsafe || !g->gart_active || !g->gart.frozen ||
       !g->psp_hw.ring_active || !g->psp_queue.ready || !g->psp_queue.cpu)
        return AMD_HW_UNAVAILABLE;
    amd_psp_queue_t *q=&g->psp_queue;
    if(q->inflight || q->sequence==0xffffffffU)return AMD_HW_BUSY;
    if(command==AMD_PSP_CMD_SETUP_TMR) {
        if(!g->tmr_owner_verified || !g->tmr.reserved || !g->tmr.setup_attempted || g->tmr.active ||
           !q->completed || q->last_command!=AMD_PSP_CMD_QUERY_ATTESTATION || q->last_status)
            return AMD_HW_UNAVAILABLE;
    } else if(command==AMD_PSP_CMD_LOAD_IP_FW) {
        if(!g->tmr.active || g->sdma_fw_loaded || !g->psp.cpu ||
           g->sdma_fw_state!=AMD_FW_VALID || !q->fw_offset ||
           q->fw_span<g->psp.size || !g->psp.size)return AMD_HW_UNAVAILABLE;
    } else if(command!=AMD_PSP_CMD_QUERY_ATTESTATION) return AMD_HW_UNAVAILABLE;
    uint8_t *ring=q->cpu,*cmd=ring+4096;
    volatile uint32_t *fence=(volatile uint32_t *)(ring+8192);
    if(amd_le32(cmd)!=AMD_PSP_CMD_BYTES || amd_le32(cmd+4)!=1 ||
       amd_le32(cmd+8)!=command)return AMD_HW_UNAVAILABLE;
    uint32_t p,slot,next;
    if(amd_soc15_read(g,AMD_PSP_MP0_SEG,AMD_PSP_MSG_WPTR,&p)<0 ||
       p!=q->next_wptr || amd_psp_frame_slot(p,&slot,&next)<0)
        return AMD_HW_BUSY;
    uint64_t va=g->gart_plan.start+q->offset;
    uint32_t seq=q->sequence+1;
    if(amd_psp_encode_frame(ring+slot,AMD_PSP_FRAME_BYTES,va+4096,va+8192,seq)<0)
        return AMD_HW_UNAVAILABLE;
    /* Require fresh status, not a zero-filled buffer masquerading as ACK. */
    for(unsigned i=0;i<4;i++)cmd[AMD_PSP_RESPONSE_OFFSET+i]=0xff;
    *fence=0;
    q->sequence=seq;q->last_command=command;q->last_status=0xffffffffU;
    q->completed=0;q->inflight=1;q->submitted=1;
    dma_wmb();
    if(amd_soc15_write(g,AMD_PSP_MP0_SEG,AMD_PSP_MSG_WPTR,next)<0)goto uncertain;
    q->next_wptr=next;
    amd_timeout_t wait=amd_timeout_start(2000000000ULL,20000000U);
    while(amd_timeout_next(&wait)){
        uint32_t v=*fence;
        if(v==seq){
            dma_rmb();
            int r=amd_psp_decode_response(cmd,AMD_PSP_CMD_BYTES,&g->psp_response);
            q->last_status=g->psp_response.status;
            q->inflight=0;q->completed=1;
            if(amd_le32(cmd)!=AMD_PSP_CMD_BYTES || amd_le32(cmd+4)!=1 ||
               amd_le32(cmd+8)!=command || q->last_status==0xffffffffU)goto uncertain;
            return r==0?AMD_HW_READY:AMD_HW_REJECTED;
        }
        if(v)goto uncertain;
        asm volatile("pause");
    }
    amd_quarantine(g);return AMD_HW_TIMEOUT;
uncertain:
    amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
}
enum amd_hw_status amd_psp_query(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || !g->psp_hw.ring_active || !g->psp_queue.cpu ||
       g->psp_queue.inflight)return AMD_HW_UNAVAILABLE;
    if(amd_psp_encode_query((uint8_t*)g->psp_queue.cpu+4096,AMD_PSP_CMD_BYTES)<0)
        return AMD_HW_UNAVAILABLE;
    /* Only record the response; never dereference the returned GPU address. */
    return amd_psp_submit(g,AMD_PSP_CMD_QUERY_ATTESTATION);
}
