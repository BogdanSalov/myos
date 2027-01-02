/* Compute queue start and stop against registers that behave like GFX9:
 * the CP keeps its own status bits, so they never read back as written. */
#include "../kernel/drivers/video/amd/amd_internal.h"
#define CHECK(x) do{if(!(x))return __LINE__;}while(0)
#define GC 0x2000U
static uint32_t gc[0x1300],backing[4096],aperture,doorbells[1024],fail_reg;
uint64_t amd_now_ns(void){static uint64_t now;return now+=1000;}
int amd_soc15_read(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t *v){
    (void)g;
    if(base==AMD_NBIO_SEG2 && r==0xc0){*v=aperture;return 0;}
    if(base==0xa000U){*v=1;return 0;} /* RLC runs */
    if(base!=GC || r>=0x1300 || r==fail_reg)return -1;
    *v=gc[r];
    if(r==0x126d)*v|=0x40000000U; /* RPTR_EQ_CSMD_WPTR */
    if(r==0x1256)*v|=0x8000U;     /* PQ_EMPTY */
    return 0;
}
int amd_soc15_write(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t v){
    (void)g;
    if(base==AMD_NBIO_SEG2 && r==0xc0){aperture=v;return 0;}
    if(base!=GC || r>=0x1300)return -1;
    if(r==0x126d)v&=0x1fffU;      /* fetcher triggers clear themselves */
    if(r==0x1249)v&=~1U;          /* PRELOAD_REQ too */
    if(r==0x125d && v)gc[0x1247]=0;
    gc[r]=v;return 0;
}
int amd_bo_gpu_address(const amd_gpu_t *g,const amd_bo_t *b,uint64_t o,uint64_t n,uint64_t *va){
    (void)b;(void)o;(void)n;*va=g->mec_queue.va;return 0;
}
int amd_pci_accessible(pci_dev_t *d){(void)d;return 1;}
void *vmm_map_mmio(uint64_t pa,size_t n,uint64_t f){(void)pa;(void)n;(void)f;return doorbells;}
static void reset(amd_gpu_t *g,int doorbell){
    *g=(amd_gpu_t){.gart_active=1,.gart={.frozen=1},.tmr={.active=1},
        .gfx_firmware={.ready=1,.count=5,.loaded=5},.client_vm={.active=1},
        .nbio={.valid=1},.doorbell_base=0x10000000,.doorbell_size=4096,
        .mec_queue={.ready=1,.va=0x100000000ULL,.backing={.cpu=backing}}};
    for(unsigned i=0;i<0x1300;i++)gc[i]=0;
    gc[0x8d]=0x50000000U;gc[0x105c]=0x48;gc[0x105d]=0x0ffffffcU;
    gc[0x1249]=0x0be05300U;gc[0x1267]=0x100;aperture=fail_reg=0;
    backing[132]=~0U;             /* stale state left by a dequeue */
    (void)amd_mec_configure(g,0,0,doorbell);
}
int main(void){
    static amd_gpu_t g;
    for(int db=0;db<2;db++){
        reset(&g,db);
        CHECK(amd_mec_start(&g)==AMD_HW_READY && g.mec_queue.active && gc[0x1247]==1);
        CHECK(gc[0x1267]==0x100 && gc[0x1249]==0x0be05300U && (backing[132]&1U));
        /* Doorbells need the global enable and a range with this queue. */
        CHECK(gc[0x10b8]==(db?2U:0U) && aperture==(uint32_t)db);
        if(db)CHECK(gc[0x105c]<=0x80 && gc[0x105d]>=0x80 && gc[0x1254]==0x40000080U);
        CHECK(amd_mec_stop(&g)==AMD_HW_READY && !g.hw_unsafe && !g.mec_queue.attempted);
        CHECK(!gc[0x10b8] && gc[0x105c]==0x48 && gc[0x105d]==0x0ffffffcU && !aperture);
        CHECK(!gc[0x1245] && !gc[0x1254] && gc[0x8d]==0x50000000U);
    }
    /* A register that is not there: everything goes back, no quarantine. */
    reset(&g,1);fail_reg=0x10b8;
    CHECK(amd_mec_start(&g)==AMD_HW_UNAVAILABLE && !g.hw_unsafe && !g.mec_queue.attempted);
    CHECK(!gc[0x1247] && !aperture && gc[0x105c]==0x48 && !g.mec_queue.programmed);
    return 0;
}
