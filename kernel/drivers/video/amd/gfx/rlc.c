#include "amd_internal.h"
#include "core/timeout.h"
#include <drivers/dma_mem.h>
#include "rlc_clearstate.h"

#define GC_RLC 0xa000U
#define RLC_CONTROL 0x4c00U
#define RLC_CG 0x4c49U
#define RLC_SRM 0x4c80U
#define CSIB_LO 0x4ca2U
#define CSIB_HI 0x4ca3U
#define CSIB_LEN 0x4ca4U
#define CSB_WORDS 904U
static uint32_t packet(unsigned op,unsigned count){return 0xc0000000U|(count<<16)|(op<<8);}
static int rd(amd_gpu_t *g,uint32_t r,uint32_t *v){
    return amd_soc15_read(g,GC_RLC,r,v)<0 || *v==0xffffffffU?-1:0;
}
static int put(amd_gpu_t *g,uint32_t r,uint32_t v){
    uint32_t a;
    return amd_soc15_write(g,GC_RLC,r,v)<0 || rd(g,r,&a)<0 || a!=v?-1:0;
}
int amd_rlc_prepare(amd_gpu_t *g){
    if(!g || g->hw_unsafe || g->gart.frozen || g->rlc.ready || g->rlc.csb.cpu)return -1;
    if(amd_bo_alloc(g,&g->rlc.csb,AMD_GPU_PAGE,AMD_GPU_PAGE,0)<0)return -1;
    if(amd_bo_gpu_address(g,&g->rlc.csb,0,CSB_WORDS*4,&g->rlc.va)<0)goto fail;
    uint32_t *p=g->rlc.csb.cpu;unsigned n=0;
    p[n++]=packet(0x4a,0);p[n++]=2U<<28;
    p[n++]=packet(0x28,1);p[n++]=0x80000000U;p[n++]=0x80000000U;
    for(unsigned i=0;i<sizeof(rlc_extents)/sizeof(rlc_extents[0]);i++){
        uint32_t r=rlc_extents[i].reg,c=rlc_extents[i].count;
        if(!c || r<0xa000 || r>=0xa400 || c>0xa400-r ||
           n>CSB_WORDS-6 || c>CSB_WORDS-n-6)goto fail;
        p[n++]=packet(0x69,c);p[n++]=r-0xa000;
        for(unsigned j=0;j<c;j++)p[n++]=rlc_extents[i].words[j];
    }
    p[n++]=packet(0x4a,0);p[n++]=3U<<28;
    p[n++]=packet(0x12,0);p[n++]=0;
    if(n!=CSB_WORDS)goto fail;
    g->rlc.dwords=n;g->rlc.ready=1;return 0;
fail:
    amd_rlc_release(g);return -1;
}
void amd_rlc_release(amd_gpu_t *g){
    if(!g || g->hw_unsafe || g->gart.frozen || g->rlc.attempted)return;
    if(amd_bo_release(g,&g->rlc.csb)<0)return;
    g->rlc.ready=0;g->rlc.va=0;g->rlc.dwords=0;
}
/* A posted RLC may own clear-state and power-gating state; never replace
 * it. For a stopped RLC use our own CSIB, authenticated RLC microcode,
 * and explicitly awake policy. Full SRM/power-gating initialization is
 * intentionally disabled for this compute-only startup. */
enum amd_hw_status amd_rlc_start(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->gart_active || !g->gart.frozen ||
       !g->tmr.active || !g->rlc.ready || !g->gfx_firmware.ready ||
       !g->gfx_firmware.count || g->gfx_firmware.loaded!=g->gfx_firmware.count ||
       g->mec_queue.active || g->client_vm.ctx)return AMD_HW_UNAVAILABLE;
    uint32_t ctrl,status;
    if(rd(g,RLC_CONTROL,&ctrl)<0)return AMD_HW_UNAVAILABLE;
    if(ctrl&1U)return AMD_HW_READY;
    if(g->rlc.attempted || !g->smu.forced_awake || g->smu.blocked ||
       g->smu.gfxoff_status!=2 ||
       amd_soc15_read(g,0x2000U,4,&status)<0 || status==0xffffffffU ||
       (status&0xe0000000U))return AMD_HW_BUSY;
    int authenticated=0;
    for(unsigned i=0;i<g->gfx_firmware.count;i++)
        if(g->gfx_firmware.item[i].type==8 && g->gfx_firmware.item[i].loaded)authenticated=1;
    uint64_t va;
    if(!authenticated || amd_bo_gpu_address(g,&g->rlc.csb,0,g->rlc.dwords*4,&va)<0 ||
       va!=g->rlc.va || g->rlc.dwords!=CSB_WORDS)return AMD_HW_UNAVAILABLE;
    const uint32_t regs[]={RLC_CG,RLC_SRM,CSIB_HI,CSIB_LO,CSIB_LEN};
    uint32_t saved[5];
    for(unsigned i=0;i<5;i++)if(rd(g,regs[i],&saved[i])<0)return AMD_HW_UNAVAILABLE;
    const uint32_t values[]={0,saved[1]&~1U,(uint32_t)(va>>32),(uint32_t)va,g->rlc.dwords};
    g->rlc.attempted=1;
    unsigned touched=0;dma_wmb();
    for(unsigned i=0;i<5;i++){
        touched=i+1;
        if(put(g,regs[i],values[i])<0)goto rollback;
    }
    /* From the first enable write onwards the CSB may be consumed.
     * Keep it pinned even if readback or settling fails. */
    if(put(g,RLC_CONTROL,ctrl|1U)<0)goto uncertain;
    amd_timeout_t delay=amd_timeout_start(50000ULL,1000000U);
    while(amd_timeout_next(&delay))asm volatile("pause");
    if(amd_now_ns()-delay.start<delay.ns || rd(g,RLC_CONTROL,&ctrl)<0 || !(ctrl&1U))goto uncertain;
    g->rlc.owned=1;return AMD_HW_READY;
rollback:
    while(touched){
        unsigned i=--touched;
        if(put(g,regs[i],saved[i])<0)goto uncertain;
    }
    g->rlc.attempted=0;return AMD_HW_UNAVAILABLE;
uncertain:
    amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
}
