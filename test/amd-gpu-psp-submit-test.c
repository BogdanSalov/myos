#include "../kernel/drivers/video/amd/amd_internal.h"
#include "psp/psp_regs.h"
#define CHECK(x) do {if(!(x))return __LINE__;}while(0)
static uint32_t buf[AMD_PSP_QUEUE_BYTES/4];
static uint32_t wptr, writes, response, bad_fence, no_fence;
static uint64_t now;
uint64_t amd_now_ns(void){now+=10000000ULL;return now;}
int amd_soc15_read(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t *out){
    (void)g;
    if(base!=AMD_PSP_MP0_SEG || r!=AMD_PSP_MSG_WPTR)return -1;
    *out=wptr;return 0;
}
int amd_soc15_write(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t v){
    if(base!=AMD_PSP_MP0_SEG || r!=AMD_PSP_MSG_WPTR)return -1;
    uint32_t old=wptr;wptr=v;writes++;
    uint32_t *frame=buf+old;
    if(frame[5]!=g->psp_queue.sequence || frame[2]!=AMD_PSP_CMD_BYTES)return -1;
    if(!no_fence){
        uint32_t *p=buf+1024+AMD_PSP_RESPONSE_OFFSET/4;
        p[0]=response;
        if(buf[1024+2]==AMD_PSP_CMD_LOAD_IP_FW){
            p[2]=(uint32_t)g->tmr.va;p[3]=(uint32_t)(g->tmr.va>>32);
        }
        p[16]=0x12340000;p[17]=1;
        buf[2048]=g->psp_queue.sequence+(bad_fence?1U:0U);
    }
    return 0;
}
static void reset(amd_gpu_t *g){
    *g=(amd_gpu_t){.gart_active=1,.gart={.frozen=1,.aperture=AMD_GART_BYTES},
        .gart_plan={.start=0x100000000ULL,.end=0x103ffffffULL,.valid=1},
        .psp_hw={.ring_active=1},.psp_queue={.cpu=buf,.ready=1,.offset=4096,.fw_offset=16384,.sequence=1},
        .vram={.capacity=64U*1024U*1024U},
        .gmc={.valid=1,.fb_base=0x80000000ULL,.fb_offset=0x400000000ULL,.fb_size=64U*1024U*1024U}};
    for(unsigned i=0;i<sizeof(buf)/4;i++)buf[i]=0;
    now=wptr=writes=response=bad_fence=no_fence=0;
}
int main(void){
    amd_gpu_t g;
    reset(&g);g.gart_active=0;
    CHECK(amd_psp_query(&g)==AMD_HW_UNAVAILABLE && !writes);
    reset(&g);
    CHECK(amd_psp_query(&g)==AMD_HW_READY && writes==1 && wptr==16);
    CHECK(g.psp_queue.completed && !g.psp_queue.inflight &&
          g.psp_queue.last_command==AMD_PSP_CMD_QUERY_ATTESTATION);
    CHECK(g.psp_response.attestation_va==0x112340000ULL);
    response=0x100;
    CHECK(amd_psp_query(&g)==AMD_HW_REJECTED && g.psp_queue.completed && !g.hw_unsafe);
    reset(&g);wptr=16;
    CHECK(amd_psp_query(&g)==AMD_HW_BUSY && !writes);
    reset(&g);no_fence=1;
    CHECK(amd_psp_query(&g)==AMD_HW_TIMEOUT && g.hw_unsafe && g.psp_queue.inflight);
    CHECK(amd_psp_query(&g)==AMD_HW_UNAVAILABLE && writes==1);
    reset(&g);bad_fence=1;
    CHECK(amd_psp_query(&g)==AMD_HW_RESTORE_FAILED && g.hw_unsafe);
    reset(&g);g.gart.frozen=0;
    CHECK(amd_tmr_reserve(&g)<0 && !g.tmr.reserved);
    g.vram.available=1;g.tmr_owner_verified=1;
    CHECK(amd_range_init(&g.vram.pool,AMD_PSP_TMR_BYTES,2U*AMD_PSP_TMR_BYTES)==0);
    CHECK(amd_tmr_reserve(&g)==0 && g.tmr.offset==AMD_PSP_TMR_BYTES);
    CHECK(g.tmr.va==0x80400000ULL && g.tmr.pa==0x400400000ULL);
    amd_tmr_release(&g);CHECK(!g.tmr.reserved);
    CHECK(amd_tmr_reserve(&g)==0);
    g.gart.frozen=1;g.tmr_owner_verified=0;g.psp_command_result=amd_psp_query(&g);
    CHECK(g.psp_command_result==AMD_HW_READY);
    CHECK(amd_tmr_setup(&g)==AMD_HW_UNAVAILABLE && writes==1 && !g.tmr.setup_attempted);
    /* Only the synthetic ownership fixture may take this branch. */
    g.tmr_owner_verified=1;
    CHECK(amd_tmr_setup(&g)==AMD_HW_READY && g.tmr.active && writes==2);
    g.psp.cpu=buf;g.psp.size=4096;g.psp_queue.fw_span=4096;g.sdma_fw_state=AMD_FW_VALID;
    CHECK(amd_psp_load_sdma(&g)==AMD_HW_READY && g.sdma_fw_loaded && writes==3);
    CHECK(amd_psp_load_sdma(&g)==AMD_HW_UNAVAILABLE && writes==3);
    return 0;
}
