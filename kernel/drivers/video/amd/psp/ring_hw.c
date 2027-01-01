#include "amd_internal.h"
#include "core/timeout.h"
#include <drivers/dma_mem.h>

#include "psp_regs.h"

static int read(amd_gpu_t *g,uint32_t reg,uint32_t *out) {
    return amd_soc15_read(g,AMD_PSP_MP0_SEG,reg,out)<0 || *out==0xffffffffU ? -1:0;
}
static int write_checked(amd_gpu_t *g,uint32_t reg,uint32_t value) {
    uint32_t actual;
    return amd_soc15_write(g,AMD_PSP_MP0_SEG,reg,value)<0 ||
        read(g,reg,&actual)<0 || actual!=value ? -1:0;
}
/* Boot-only explicit experiment. Require a posted secure OS and an empty
 * ring descriptor. Never issue DESTROY_RINGS, reset, or TMR commands.
 * GART register readback is not proof of a successful PSP memory access.
 * Pin every involved buffer on any uncertain post-command outcome. */
enum amd_hw_status amd_psp_ring_start(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || !amd_dma_healthy(&g->gart.allocator) || !g->gart_active || !g->gart.frozen ||
       !g->psp_queue.ready || !g->psp_queue.cpu || g->psp_hw.ring_attempted ||
       g->asic->device!=AMD_DEVICE_LUCIENNE || !amd_pci_accessible(g->dev))
        return AMD_HW_UNAVAILABLE;
    amd_psp_hw_inspect(g);
    amd_psp_hw_t *s=&g->psp_hw;
    if(!s->snapshot_valid)return AMD_HW_UNAVAILABLE;
    if(s->state!=AMD_HW_READY || !s->ring_empty)return AMD_HW_BUSY;
    uint64_t off=g->psp_queue.offset;
    if(!off || (off&(AMD_GPU_PAGE-1)) || off>=g->gart.aperture ||
       AMD_PSP_QUEUE_BYTES>g->gart.aperture-off)return AMD_HW_UNAVAILABLE;
    uint64_t va=g->gart_plan.start+off;
    uint32_t regs[]={AMD_PSP_MSG_BASE_LO,AMD_PSP_MSG_BASE_HI,AMD_PSP_MSG_SIZE};
    uint32_t vals[]={(uint32_t)va,(uint32_t)(va>>32),AMD_PSP_RING_BYTES};
    uint32_t actual;
    /* Do not initialize the PSP with a previously prepared command in the
     * ring. Only the separate command page remains prepared. */
    uint8_t *ring=g->psp_queue.cpu;
    for(unsigned i=0;i<AMD_PSP_RING_BYTES;i++)ring[i]=0;
    g->psp_queue.next_wptr=0;
    dma_wmb();
    s->ring_attempted=1;
    unsigned attempted=0;
    for(unsigned i=0;i<3;i++){
        attempted=i+1;
        if(write_checked(g,regs[i],vals[i])<0)goto rollback;
    }
    if((((s->read_mask&~s->invalid_mask)&AMD_PSP_REG_BIT(AMD_PSP_REG_RPTR)) &&
        (read(g,AMD_PSP_MSG_RPTR,&actual)<0 || actual)) ||
       read(g,AMD_PSP_MSG_WPTR,&actual)<0 || actual ||
       read(g,AMD_PSP_MSG_CMD,&actual)<0 || (actual&0x8000ffffU)!=0x80000000U)
        goto uncertain;
    if(amd_soc15_write(g,AMD_PSP_MP0_SEG,AMD_PSP_MSG_CMD,AMD_PSP_INIT_GPCOM)<0)goto uncertain;
    /* Firmware requires a 20 ms settling interval. Bound by both time
     * and polling count, with no scheduler dependency. */
    amd_timeout_t delay=amd_timeout_start(20000000ULL,20000000U);
    while(amd_timeout_next(&delay))asm volatile("pause");
    if(amd_now_ns()-delay.start<delay.ns)goto uncertain;
    amd_timeout_t wait=amd_timeout_start(1000000000ULL,1000000U);
    unsigned poll=0;
    while(amd_timeout_next(&wait)){
        if(!(poll++&1023U) && !amd_dma_healthy(&g->gart.allocator))goto uncertain;
        if(read(g,AMD_PSP_MSG_CMD,&actual)<0)goto uncertain;
        s->mailbox=actual;
        if(actual&0x80000000U){
            /* Distinguish an explicit firmware error from failed MMIO or
             * an uncertain restoration. Keep the published memory pinned. */
            if(actual&0xffffU){amd_quarantine(g);return AMD_HW_REJECTED;}
            uint32_t wptr;
            if(read(g,AMD_PSP_MSG_WPTR,&wptr)<0)goto uncertain;
            if(wptr) {asm volatile("pause");continue;}
            /* PSP12 KM exposes WPTR as its architectural producer pointer.
             * RPTR is supplemental and may become inaccessible after init.
             * A readable nonzero consumer must still settle before use. */
            uint32_t bit=AMD_PSP_REG_BIT(AMD_PSP_REG_RPTR);
            if((s->read_mask&~s->invalid_mask)&bit){
                uint32_t rptr;
                if(read(g,AMD_PSP_MSG_RPTR,&rptr)<0)s->invalid_mask|=bit;
                else if(rptr){asm volatile("pause");continue;}
            }
            if(!amd_dma_healthy(&g->gart.allocator))goto uncertain;
            s->ring_active=1;s->ring_empty=0;
            s->ring_lo=vals[0];s->ring_hi=vals[1];s->ring_size=vals[2];
            return AMD_HW_READY;
        }
        asm volatile("pause");
    }
    amd_quarantine(g);return AMD_HW_TIMEOUT;
rollback:
    while(attempted){
        if(write_checked(g,regs[--attempted],0)<0)goto uncertain;
    }
    s->ring_attempted=0;
    return AMD_HW_UNAVAILABLE;
uncertain:
    amd_quarantine(g);
    return AMD_HW_RESTORE_FAILED;
}

/* Destroy only the ring acquired by this driver, after the last command
 * has completed. A rejected/unknown destroy never authorizes DMA free. */
enum amd_hw_status amd_psp_ring_stop(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->gart_active || !g->gart.frozen ||
       !g->psp_hw.ring_active || !g->psp_hw.ring_attempted ||
       g->tmr.active || g->tmr.setup_attempted || g->psp_queue.inflight ||
       (g->psp_queue.submitted && !g->psp_queue.completed))return AMD_HW_BUSY;
    amd_psp_hw_t *s=&g->psp_hw;amd_psp_queue_t *q=&g->psp_queue;
    uint32_t v;
    if(read(g,AMD_PSP_MSG_BASE_LO,&v)<0 || v!=s->ring_lo ||
       read(g,AMD_PSP_MSG_BASE_HI,&v)<0 || v!=s->ring_hi ||
       read(g,AMD_PSP_MSG_SIZE,&v)<0 || v!=s->ring_size ||
       read(g,AMD_PSP_MSG_WPTR,&v)<0 || v!=q->next_wptr ||
       read(g,AMD_PSP_MSG_CMD,&v)<0 || (v&0x8000ffffU)!=0x80000000U)
        return AMD_HW_BUSY;
    if((s->read_mask&~s->invalid_mask)&AMD_PSP_REG_BIT(AMD_PSP_REG_RPTR)){
        if(read(g,AMD_PSP_MSG_RPTR,&v)<0 || v!=q->next_wptr)return AMD_HW_BUSY;
    }
    if(amd_soc15_write(g,AMD_PSP_MP0_SEG,AMD_PSP_MSG_CMD,AMD_PSP_DESTROY_RINGS)<0)
        goto uncertain;
    amd_timeout_t delay=amd_timeout_start(20000000ULL,20000000U);
    while(amd_timeout_next(&delay))asm volatile("pause");
    if(amd_now_ns()-delay.start<delay.ns)goto uncertain;
    amd_timeout_t wait=amd_timeout_start(1000000000ULL,1000000U);
    while(amd_timeout_next(&wait)){
        if(read(g,AMD_PSP_MSG_CMD,&v)<0)goto uncertain;
        if(v&0x80000000U){
            if(v&0xffffU)goto uncertain;
            /* Firmware acknowledged destruction; clear only the descriptor
             * we own, never publish a WPTR to a stopped ring. */
            if(write_checked(g,AMD_PSP_MSG_SIZE,0)<0 ||
               write_checked(g,AMD_PSP_MSG_BASE_LO,0)<0 ||
               write_checked(g,AMD_PSP_MSG_BASE_HI,0)<0)goto uncertain;
            s->ring_active=0;s->ring_attempted=0;
            s->ring_lo=s->ring_hi=s->ring_size=0;
            q->submitted=q->completed=0;q->next_wptr=0;
            return AMD_HW_READY;
        }
        asm volatile("pause");
    }
    amd_quarantine(g);return AMD_HW_TIMEOUT;
uncertain:
    amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
}
