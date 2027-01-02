#include "amd_internal.h"
#include "sdma_regs.h"
#include "core/timeout.h"
#include <drivers/dma_mem.h>

static int rd(amd_gpu_t *g,uint32_t r,uint32_t *v) {
    return amd_soc15_read(g,AMD_SDMA0_SEG,r,v)<0 || *v==0xffffffffU ? -1:0;
}
static int wr(amd_gpu_t *g,uint32_t r,uint32_t v) {
    return amd_soc15_write(g,AMD_SDMA0_SEG,r,v);
}
static int set(amd_gpu_t *g,uint32_t r,uint32_t v) {
    uint32_t a;
    return wr(g,r,v)<0 || rd(g,r,&a)<0 || a!=v ? -1:0;
}
/* Only boot-owned, halted SDMA0 with unused queues and zero pointers.
 * No reset, no doorbells, no IBs, no IRQ dependencies. */
enum amd_hw_status amd_sdma_execute(amd_gpu_t *g,int verify_boot_pattern) {
    if(!g || !g->asic || !g->dev || g->hw_unsafe || !amd_dma_healthy(&g->gart.allocator) ||
       g->asic->device!=AMD_DEVICE_LUCIENNE || !g->gart_active || !g->gart.frozen ||
       !g->tmr_owner_verified || !g->tmr.active || !g->sdma_fw_loaded ||
       g->sdma_load_result!=AMD_HW_READY || g->psp_queue.inflight ||
       !amd_pci_accessible(g->dev))return AMD_HW_UNAVAILABLE;
    amd_sdma_test_t *t=&g->sdma_test;
    if(!t->prepared || !t->bo.cpu || !t->config.valid || t->attempted)return AMD_HW_UNAVAILABLE;
    uint32_t r[]={AMD_SDMA_RB_CNTL,AMD_SDMA_RB_BASE,AMD_SDMA_RB_BASE_HI,
        AMD_SDMA_WB_HI,AMD_SDMA_WB_LO,AMD_SDMA_POLL_CNTL,AMD_SDMA_DOORBELL};
    uint32_t saved[7],f32,status;
    if(rd(g,AMD_SDMA_F32,&f32)<0 || !(f32&1U) ||
       rd(g,AMD_SDMA_STATUS,&status)<0 || !(status&1U))return AMD_HW_BUSY;
    /* SDMA 4.1 has no page queue: its registers read as all ones. */
    uint32_t idle_regs[]={AMD_SDMA_IB_CNTL,AMD_SDMA_RLC0_CNTL,AMD_SDMA_RLC1_CNTL};
    for(unsigned i=0;i<3;i++){
        uint32_t v;
        if(rd(g,idle_regs[i],&v)<0 || (v&1U))return AMD_HW_BUSY;
    }
    for(unsigned i=0;i<7;i++)
        if(rd(g,r[i],&saved[i])<0)return AMD_HW_UNAVAILABLE;
    if(saved[0]&1U)return AMD_HW_BUSY;
    for(unsigned i=AMD_SDMA_RPTR;i<=AMD_SDMA_WPTR_HI;i++){
        uint32_t v;
        if(rd(g,i,&v)<0 || v)return AMD_HW_BUSY;
    }
    uint32_t minor;
    if(rd(g,AMD_SDMA_MINOR_PTR,&minor)<0 || minor)return AMD_HW_BUSY;
    const amd_sdma_ring_config_t *c=&t->config;
    uint32_t values[]={ (saved[0]&~(0x0f80327fU))|c->rb_control,
        c->base_lo,c->base_hi,c->rptr_addr_hi,c->rptr_addr_lo,
        saved[5]&~4U,saved[6]&~0x10000000U };
    volatile uint32_t *p=t->bo.cpu;
    if(verify_boot_pattern)p[1024]=p[2048]=0;
    p[3072]=p[3074]=p[3075]=0;
    t->attempted=1;
    unsigned touched=0;
    enum amd_hw_status result=AMD_HW_UNAVAILABLE;
    dma_wmb();
    for(unsigned i=0;i<7;i++){
        touched=i+1;
        if(set(g,r[i],values[i])<0)goto restore;
    }
    /* Once the ring may be live, any failure pins memory and quarantines.
     * Do not restore old pointers while DMA might still be active. */
    if(set(g,AMD_SDMA_RB_CNTL,values[0]|1U)<0 ||
       set(g,AMD_SDMA_F32,f32&~1U)<0)goto uncertain;
    dma_wmb();
    t->submitted=1;
    if(wr(g,AMD_SDMA_WPTR,c->wptr_lo)<0 || wr(g,AMD_SDMA_WPTR_HI,c->wptr_hi)<0)
        goto uncertain;
    amd_timeout_t wait=amd_timeout_start(1000000000ULL,10000000U);
    unsigned poll=0;
    while(amd_timeout_next(&wait)){
        if(!(poll++&1023U) && !amd_dma_healthy(&g->gart.allocator))goto uncertain;
        uint32_t fence=p[3072];
        int v=verify_boot_pattern?amd_sdma_test_result(t):
            (!fence?0:(fence==t->sequence?1:-1));
        if(v==1)dma_rmb();
        if(v<0)goto uncertain;
        uint32_t lo,hi;
        if(rd(g,AMD_SDMA_STATUS,&status)<0 || rd(g,AMD_SDMA_RPTR,&lo)<0 ||
           rd(g,AMD_SDMA_RPTR_HI,&hi)<0)goto uncertain;
        if(v==1 && (status&1U) && lo==c->wptr_lo && hi==c->wptr_hi){
            if(!amd_dma_healthy(&g->gart.allocator))goto uncertain;
            t->completed=1;
            if(set(g,AMD_SDMA_F32,f32)<0 || set(g,AMD_SDMA_RB_CNTL,values[0])<0)
                goto uncertain;
            /* Pointer reset only after halt, ring disabled, and idle proof. */
            if(set(g,AMD_SDMA_MINOR_PTR,1)<0 ||
               set(g,AMD_SDMA_RPTR,0)<0 || set(g,AMD_SDMA_RPTR_HI,0)<0 ||
               set(g,AMD_SDMA_WPTR,0)<0 || set(g,AMD_SDMA_WPTR_HI,0)<0 ||
               set(g,AMD_SDMA_MINOR_PTR,0)<0)goto uncertain;
            result=AMD_HW_READY;goto restore;
        }
        asm volatile("pause");
    }
    /* A timeout is not proof of idle. Disable/halt best effort, pin pages. */
    (void)wr(g,AMD_SDMA_RB_CNTL,values[0]);(void)wr(g,AMD_SDMA_F32,f32);
    amd_quarantine(g);return AMD_HW_TIMEOUT;
restore:
    while(touched){
        unsigned i=--touched;
        if(set(g,r[i],saved[i])<0)goto uncertain;
    }
    t->restored=1;return result;
uncertain:
    (void)wr(g,AMD_SDMA_RB_CNTL,values[0]);(void)wr(g,AMD_SDMA_F32,f32);
    amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
}

enum amd_hw_status amd_sdma_run_test(amd_gpu_t *g){return amd_sdma_execute(g,1);}
