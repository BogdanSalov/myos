#include "amd_internal.h"
#include "psp_regs.h"
#include "core/timeout.h"
#include <drivers/dma_mem.h>

/* Single boot-thread command in flight. No generic MMIO command interface
 * and no user-supplied command buffers. A failed fence pins every resource. */
enum amd_hw_status amd_psp_submit(amd_gpu_t *g,uint32_t command) {
    if(!g || g->hw_unsafe || !amd_dma_healthy(&g->gart.allocator) || !g->gart_active || !g->gart.frozen ||
       !g->psp_hw.ring_active || !g->psp_queue.ready || !g->psp_queue.cpu)
        return AMD_HW_UNAVAILABLE;
    amd_psp_queue_t *q=&g->psp_queue;
    if(q->inflight || q->sequence==0xffffffffU)return AMD_HW_BUSY;
    if(command==AMD_PSP_CMD_SETUP_TMR) {
        if(!g->tmr_owner_verified || !g->tmr.reserved || !g->tmr.setup_attempted || g->tmr.active ||
           (q->submitted && (!q->completed || (q->last_command!=AMD_PSP_CMD_QUERY_ATTESTATION &&
              (q->last_command!=AMD_PSP_CMD_DESTROY_TMR || q->last_status)))))
            return AMD_HW_UNAVAILABLE;
    } else if(command==AMD_PSP_CMD_DESTROY_TMR) {
        /* No firmware consumer may retain an address into this TMR. */
        if(!g->tmr.active || !g->tmr.reserved || g->gfx_firmware.attempted ||
           g->sdma_fw_loaded || g->sdma_test.attempted || g->mec_queue.attempted ||
           g->client_vm.ctx)return AMD_HW_BUSY;
    } else if(command==AMD_PSP_CMD_LOAD_IP_FW) {
        if(!g->tmr.active)return AMD_HW_UNAVAILABLE;
        if(g->gfx_firmware.pending) {
            unsigned i=g->gfx_firmware.pending-1;
            if(!g->gfx_firmware.ready || !g->gfx_firmware.attempted ||
               i>=g->gfx_firmware.count || i>=AMD_GFX_FW_COMPONENTS ||
               g->gfx_firmware.item[i].loaded)return AMD_HW_UNAVAILABLE;
        } else if(g->sdma_fw_loaded || !g->psp.cpu ||
           g->sdma_fw_state!=AMD_FW_VALID || !q->fw_offset ||
           q->fw_span<g->psp.size || !g->psp.size)return AMD_HW_UNAVAILABLE;
    } else if(command!=AMD_PSP_CMD_QUERY_ATTESTATION) return AMD_HW_UNAVAILABLE;
    uint8_t *ring=q->cpu,*cmd=ring+4096;
    volatile uint32_t *fence=(volatile uint32_t *)(ring+8192);
    if(amd_le32(cmd)!=AMD_PSP_CMD_BYTES || amd_le32(cmd+4)!=1 ||
       amd_le32(cmd+8)!=command)return AMD_HW_UNAVAILABLE;
    if(command==AMD_PSP_CMD_SETUP_TMR) {
        uint64_t va=(uint64_t)amd_le32(cmd+28)|((uint64_t)amd_le32(cmd+32)<<32);
        uint64_t pa=(uint64_t)amd_le32(cmd+44)|((uint64_t)amd_le32(cmd+48)<<32);
        if(va!=g->tmr.va || pa!=g->tmr.pa || amd_le32(cmd+36)!=g->tmr.bytes ||
           amd_le32(cmd+40)!=2)return AMD_HW_UNAVAILABLE;
    }
    if(command==AMD_PSP_CMD_LOAD_IP_FW) {
        uint64_t addr=(uint64_t)amd_le32(cmd+28)|((uint64_t)amd_le32(cmd+32)<<32);
        uint32_t bytes=amd_le32(cmd+36),type=amd_le32(cmd+40);
        if(g->gfx_firmware.pending){
            const amd_gfx_fw_component_t *c=&g->gfx_firmware.item[g->gfx_firmware.pending-1];
            if(addr!=c->gpu_va || bytes!=c->bytes || type!=c->type)return AMD_HW_UNAVAILABLE;
        } else if(addr!=g->gart_plan.start+q->fw_offset || bytes!=g->psp.size || type!=9)
            return AMD_HW_UNAVAILABLE;
    }
    uint32_t p,slot,next;
    if(amd_soc15_read(g,AMD_PSP_MP0_SEG,AMD_PSP_MSG_WPTR,&p)<0 ||
       p!=q->next_wptr || amd_psp_frame_slot(p,&slot,&next)<0)
        return AMD_HW_BUSY;
    /* Firmware RPTR is optional on PSP12. If it was readable during
     * ring acquisition, never overwrite a slot still owned by PSP. */
    if((g->psp_hw.read_mask&~g->psp_hw.invalid_mask)&AMD_PSP_REG_BIT(AMD_PSP_REG_RPTR)){
        uint32_t r;
        if(amd_soc15_read(g,AMD_PSP_MP0_SEG,AMD_PSP_MSG_RPTR,&r)<0 || r!=p)
            return AMD_HW_BUSY;
    }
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
    unsigned poll=0;
    while(amd_timeout_next(&wait)){
        if(!(poll++&1023U) && !amd_dma_healthy(&g->gart.allocator))goto uncertain;
        uint32_t v=*fence;
        if(v==seq){
            dma_rmb();
            if(!amd_dma_healthy(&g->gart.allocator))goto uncertain;
            int r=amd_psp_decode_response(cmd,AMD_PSP_CMD_BYTES,&g->psp_response);
            q->last_status=g->psp_response.status;
            if(amd_le32(cmd)!=AMD_PSP_CMD_BYTES || amd_le32(cmd+4)!=1 ||
               amd_le32(cmd+8)!=command || q->last_status==0xffffffffU)goto uncertain;
            q->inflight=0;q->completed=1;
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
