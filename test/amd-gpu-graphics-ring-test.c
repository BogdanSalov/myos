#include "../kernel/drivers/video/amd/amd_internal.h"
#define CHECK(x) do{if(!(x))return __LINE__;}while(0)
#define GC 0x2000U
#define ME 0x1b6U
#define RPTR 0x1c0U
#define WPTR 0x1054U
static uint32_t mmio[0x1100],ring[2048];
static volatile uint64_t fence;
static uint64_t now,sequence;
static unsigned writes,fail_at,no_ack;
static const amd_asic_t asic={.device=AMD_DEVICE_LUCIENNE};
uint64_t amd_now_ns(void){return now+=10000000ULL;}
int amd_soc15_read(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t *v){
    (void)g;if(base!=GC || r>=0x1100)return -1;*v=mmio[r];return 0;
}
int amd_soc15_write(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t v){
    (void)g;if(base!=GC || r>=0x1100)return -1;
    mmio[r]=v;
    if(++writes==fail_at)return -1;
    if(r==WPTR && !no_ack){mmio[RPTR]=v;fence=sequence;}
    return 0;
}
int amd_bo_gpu_address(const amd_gpu_t *g,const amd_bo_t *b,uint64_t offset,uint64_t bytes,uint64_t *va){
    if(b!=&g->graphics.ring || offset || bytes!=8192 || b->cpu!=ring)return -1;
    *va=g->graphics.ring_va;return 0;
}
static void reset(amd_gpu_t *g){
    *g=(amd_gpu_t){.asic=&asic,.gart_active=1,.gart={.frozen=1},.tmr={.active=1},
        .graphics={.ready=1,.ring={.cpu=ring,.size=8192},.ring_va=0x100004000ULL},
        .smu={.forced_awake=1,.gfxoff_status=2},.gfx_firmware={.ready=1,.count=3,.loaded=3}};
    g->client_vm.ctx=&g->graphics_context;g->client_vm.active=1;
    for(unsigned i=0;i<3;i++)g->gfx_firmware.item[i]=(amd_gfx_fw_component_t){.type=i+1,.loaded=1};
    for(unsigned i=0;i<0x1100;i++)mmio[i]=0;
    mmio[ME]=0x15000000U;mmio[0x1c2]=0x400100U;writes=fail_at=no_ack=0;now=sequence=fence=0;
}
int main(void){
    static amd_gpu_t g;
    const uint32_t words[8]={0x80000000U};
    reset(&g);mmio[0x1040]=1;
    CHECK(amd_graphics_start(&g)==AMD_HW_BUSY && !writes && g.graphics.blocker==4);
    reset(&g);fail_at=4;
    CHECK(amd_graphics_start(&g)==AMD_HW_UNAVAILABLE && !g.hw_unsafe && !g.graphics.attempted);
    CHECK(!mmio[0x1041] && !mmio[0x1043] && mmio[ME]==0x15000000U);
    reset(&g);
    CHECK(amd_graphics_start(&g)==AMD_HW_READY && g.graphics.active && !mmio[ME]);
    CHECK(mmio[0x1040]==(uint32_t)(g.graphics.ring_va>>8));
    sequence=7;
    CHECK(amd_graphics_submit(&g,words,8,&fence,7)==AMD_HW_READY && g.graphics.wptr==8);
    sequence=9;
    CHECK(amd_graphics_submit(&g,words,8,&fence,9)==AMD_HW_READY && g.graphics.wptr==16);
    /* Polling defaults survive; the polled copy of WPTR follows. */
    CHECK(mmio[0x1c2]==0x400100U && ring[1024+2]==16);
    CHECK(amd_graphics_stop(&g)==AMD_HW_READY && !g.graphics.active && g.graphics.attempted);
    CHECK(mmio[ME]==0x15000000U && g.graphics.ring.cpu==ring);
    reset(&g);
    CHECK(amd_graphics_start(&g)==AMD_HW_READY);no_ack=1;
    CHECK(amd_graphics_submit(&g,words,8,&fence,1)==AMD_HW_TIMEOUT && g.hw_unsafe && g.graphics.ring.cpu==ring);
    return 0;
}
