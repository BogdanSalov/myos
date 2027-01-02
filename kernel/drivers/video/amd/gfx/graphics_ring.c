#include "amd_internal.h"
#include "core/timeout.h"
#include <drivers/dma_mem.h>

/* GFX9 GC0 register offsets, distinct from the compute HQD. Boot-only
 * acquisition of an empty, halted legacy graphics ring. No GPU reset. */
#define GC 0x2000U
#define ME 0x1b6U
#define HALT 0x15000000U
#define BUSY 0xf7ffc000U
#define RPTR 0x1c0U
#define WPTR 0x1054U
#define WPTR_HI 0x1055U
#define RING_DW 1024U
static const uint16_t regs[]={0x1c1,0x1051,0x1041,0x1043,0x1044,
    0x1046,0x1047,0x1040,0x10b1,0x1059,0x10ae,0x104b,0x1c2};
static int rd(amd_gpu_t *g,unsigned r,uint32_t *v){
    return amd_soc15_read(g,GC,r,v)<0 || *v==0xffffffffU?-1:0;
}
static int put(amd_gpu_t *g,unsigned r,uint32_t v){
    uint32_t x;return amd_soc15_write(g,GC,r,v)<0 || rd(g,r,&x)<0 || x!=v?-1:0;
}
static enum amd_hw_status uncertain(amd_gpu_t *g){
    amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
}
int amd_graphics_prepare(amd_gpu_t *g){
    if(!g || !g->asic || g->asic->device!=AMD_DEVICE_LUCIENNE || g->hw_unsafe ||
       g->gart.frozen || g->graphics.ring.cpu)return -1;
    amd_graphics_boot_t *q=&g->graphics;
    if(amd_bo_alloc(g,&q->ring,2*AMD_GPU_PAGE,AMD_GPU_PAGE,1)<0)return -1;
    if(amd_bo_gpu_address(g,&q->ring,0,2*AMD_GPU_PAGE,&q->ring_va)<0){
        (void)amd_bo_release(g,&q->ring);return -1;
    }
    q->ready=1;q->stage=1;return 0;
}
void amd_graphics_release(amd_gpu_t *g){
    if(!g || g->hw_unsafe || g->gart.frozen || g->graphics.attempted)return;
    if(amd_bo_release(g,&g->graphics.ring)==0)g->graphics=(amd_graphics_boot_t){0};
}
enum amd_hw_status amd_graphics_start(amd_gpu_t *g){
    if(!g)return AMD_HW_UNAVAILABLE;
    g->graphics.blocker=1;
    if(!g->asic || g->asic->device!=AMD_DEVICE_LUCIENNE || g->hw_unsafe || !amd_dma_healthy(&g->gart.allocator) ||
       !g->gart_active || !g->gart.frozen || !g->tmr.active ||
       !g->client_vm.active || g->client_vm.ctx!=&g->graphics_context ||
       g->mec_queue.active || !g->graphics.ready || g->graphics.attempted ||
       !g->gfx_firmware.ready || g->gfx_firmware.loaded!=g->gfx_firmware.count ||
       !g->smu.forced_awake || g->smu.gfxoff_status!=2)return AMD_HW_UNAVAILABLE;
    amd_graphics_boot_t *q=&g->graphics;
    uint32_t status,me,v,authenticated=0;
    for(unsigned i=0;i<g->gfx_firmware.count;i++){
        const amd_gfx_fw_component_t *c=&g->gfx_firmware.item[i];
        if(c->loaded && c->type>=1 && c->type<=3)authenticated|=1U<<c->type;
    }
    q->blocker=2;
    if(authenticated!=14)return AMD_HW_UNAVAILABLE;
    /* Never replace firmware-owned rings, even if their pointers match. */
    const uint16_t empty[]={0x1040,0x10b1,0x1060,0x10b2,0x1065,
        0x1be,0x1bf,RPTR,WPTR,WPTR_HI,0x1056,0x1057,0x1058};
    q->blocker=3;q->blocker_reg=4;status=0xffffffffU;
    if(rd(g,4,&status)<0 || (status&BUSY)){q->blocker_value=status;return AMD_HW_BUSY;}
    q->blocker_reg=ME;me=0xffffffffU;
    if(rd(g,ME,&me)<0 || (me&HALT)!=HALT || (me&0x003f0000U)){
        q->blocker_value=me;return AMD_HW_BUSY;
    }
    q->blocker=4;
    for(unsigned i=0;i<sizeof(empty)/sizeof(empty[0]);i++){
        q->blocker_reg=empty[i];v=0xffffffffU;
        if(rd(g,empty[i],&v)<0 || v){q->blocker_value=v;return AMD_HW_BUSY;}
    }
    q->blocker=5;
    for(unsigned i=0;i<sizeof(regs)/sizeof(regs[0]);i++){
        q->blocker_reg=regs[i];
        if(rd(g,regs[i],&q->saved[i])<0)return AMD_HW_UNAVAILABLE;
    }
    q->blocker=6;
    uint64_t va;
    if(amd_bo_gpu_address(g,&q->ring,0,2*AMD_GPU_PAGE,&va)<0 || va!=q->ring_va)return AMD_HW_UNAVAILABLE;
    uint64_t wb=va+AMD_GPU_PAGE;
    const uint32_t values[]={0,0,9U|(7U<<8),(uint32_t)wb,(uint32_t)(wb>>32),
        (uint32_t)(wb+8),(uint32_t)((wb+8)>>32),(uint32_t)(va>>8),
        (uint32_t)(va>>40),q->saved[9]&~(1U<<30),7,1,
        q->saved[12]}; /* polling period and idle count stay at their defaults */
    q->blocker=5;
    q->saved_me=me;q->attempted=1;dma_wmb();
    for(unsigned i=0;i<sizeof(regs)/sizeof(regs[0]);i++){
        q->touched=i+1;q->blocker_reg=regs[i];q->blocker_value=values[i];
        if(put(g,regs[i],values[i])<0)goto rollback;
    }
    q->blocker_reg=ME;q->blocker_value=me&~HALT;
    if(put(g,ME,me&~HALT)<0)return uncertain(g);
    q->blocker=q->blocker_reg=q->blocker_value=0;
    q->active=1;return AMD_HW_READY;
rollback:
    while(q->touched){unsigned i=--q->touched;if(put(g,regs[i],q->saved[i])<0)return uncertain(g);}
    q->attempted=0;return AMD_HW_UNAVAILABLE;
}
enum amd_hw_status amd_graphics_submit(amd_gpu_t *g,const uint32_t *words,
                                     unsigned count,volatile uint64_t *fence,uint64_t seq){
    if(!g || g->hw_unsafe || !g->graphics.active || !words || !fence || !seq ||
       !amd_dma_healthy(&g->gart.allocator) || !count || count>=RING_DW ||
       (count&7U) || g->graphics.wptr>=RING_DW-count)return AMD_HW_UNAVAILABLE;
    amd_graphics_boot_t *q=&g->graphics;
    uint32_t r,w,hi;
    if(rd(g,RPTR,&r)<0 || rd(g,WPTR,&w)<0 || rd(g,WPTR_HI,&hi)<0 ||
       r!=q->wptr || w!=q->wptr || hi)return uncertain(g);
    uint32_t *ring=(uint32_t*)q->ring.cpu+q->wptr;
    if(words!=ring)for(unsigned i=0;i<count;i++)ring[i]=words[i];
    *fence=0;q->wptr+=count;
    /* The CP may poll this copy instead of the register. */
    *(volatile uint64_t*)((uint8_t*)q->ring.cpu+AMD_GPU_PAGE+8)=q->wptr;
    dma_wmb();
    if(amd_soc15_write(g,GC,WPTR,q->wptr)<0 ||
       amd_soc15_write(g,GC,WPTR_HI,0)<0)return uncertain(g);
    amd_timeout_t wait=amd_timeout_start(2000000000ULL,20000000U);
    unsigned poll=0;
    while(amd_timeout_next(&wait)){
        if(!(poll++&1023U) && !amd_dma_healthy(&g->gart.allocator))return uncertain(g);
        uint32_t status;
        if(rd(g,RPTR,&r)<0 || rd(g,4,&status)<0)return uncertain(g);
        uint64_t f=*fence;
        if(f==seq && r==q->wptr && !(status&BUSY)){
            dma_rmb();if(!amd_dma_healthy(&g->gart.allocator))return uncertain(g);
            return AMD_HW_READY;
        }
        if(f && f!=seq)return uncertain(g);
        asm volatile("pause");
    }
    amd_quarantine(g);return AMD_HW_TIMEOUT;
}
enum amd_hw_status amd_graphics_stop(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->graphics.active)return AMD_HW_UNAVAILABLE;
    amd_graphics_boot_t *q=&g->graphics;
    uint32_t status,r;
    if(rd(g,4,&status)<0 || (status&BUSY) || rd(g,RPTR,&r)<0 || r!=q->wptr)
        return uncertain(g);
    if(put(g,ME,q->saved_me)<0)return uncertain(g);
    /* Leave the ring descriptor and context pinned, halted, until reset.
     * Resetting RPTR/WPTR or restoring stale global state is not yet safe. */
    q->active=0;return AMD_HW_READY;
}
