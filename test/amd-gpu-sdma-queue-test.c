#include "../kernel/drivers/video/amd/amd_internal.h"
#include "sdma/sdma_regs.h"
#include <proc/mutex.h>
/* A small SDMA engine: it runs the ring when somebody waits, so a copy that
 * was only started stays under way until then. */
#define CHECK(x) do {if(!(x))return __LINE__;}while(0)
#define RING 0x100000000ULL
#define MEMORY 0x1000U
static uint32_t regs[0x200],ram[(AMD_SDMA_QUEUE_RING+4096)/4];
static uint8_t memory[65536];
static int hang,bad;
static uint64_t now,packets;
static pci_dev_t dev;
uint64_t amd_now_ns(void){return now+=1000;}
int amd_pci_accessible(pci_dev_t *d){return d==&dev;}
void mutex_lock(mutex_t *m){(void)m;}
void mutex_unlock(mutex_t *m){(void)m;}
int amd_bo_alloc(amd_gpu_t *g,amd_bo_t *b,uint64_t n,uint64_t a,int w){
    (void)g;(void)a;*b=(amd_bo_t){.cpu=ram,.size=n,.writable=w};return n==sizeof(ram)?0:-1;
}
int amd_bo_release(amd_gpu_t *g,amd_bo_t *b){(void)g;*b=(amd_bo_t){0};return 0;}
int amd_bo_gpu_address(const amd_gpu_t *g,const amd_bo_t *b,uint64_t o,uint64_t n,uint64_t *va){
    (void)g;(void)b;(void)n;*va=RING+o;return 0;
}
int amd_soc15_read(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t *v){
    (void)g;(void)base;*v=regs[r];return 0;
}
int amd_soc15_write(const amd_gpu_t *g,uint32_t base,uint32_t r,uint32_t v){
    (void)g;(void)base;regs[r]=v;return 0;
}
static uint64_t pointer(unsigned r){return regs[r]|(uint64_t)regs[r+1]<<32;}
static uint32_t word(uint64_t at){return ram[(at/4)&(AMD_SDMA_QUEUE_RING/4-1)];}
void amd_wait_relax(unsigned n){
    (void)n;
    if(hang || (regs[AMD_SDMA_F32]&1U) || !(regs[AMD_SDMA_RB_CNTL]&1U) || regs[AMD_SDMA_MINOR_PTR])return;
    uint64_t r=pointer(AMD_SDMA_RPTR),w=pointer(AMD_SDMA_WPTR);
    if(w-r>=AMD_SDMA_QUEUE_RING)bad=1;
    while(r<w && !bad){
        uint64_t to=word(r+4)|(uint64_t)word(r+8)<<32;
        switch(word(r)){
        case 0:r+=4;break;
        case 1:{
            uint32_t n=word(r+4)+1,from=word(r+12)-MEMORY;to=word(r+20)-MEMORY;
            for(uint32_t i=0;i<n && from<sizeof(memory);i++)memory[to+i]=memory[from+i];
            packets++;r+=28;break;
        }
        case 5:
            if(to!=RING+AMD_SDMA_QUEUE_RING)bad=1;
            ram[AMD_SDMA_QUEUE_RING/4]=word(r+12);r+=16;break;
        default:bad=1;
        }
    }
    regs[AMD_SDMA_RPTR]=(uint32_t)r;regs[AMD_SDMA_RPTR_HI]=(uint32_t)(r>>32);
}
static void reset(amd_gpu_t *g){
    *g=(amd_gpu_t){.dev=&dev,.gart_active=1,.tmr={.active=1},.sdma_fw_loaded=1,
        .sdma_run_result=AMD_HW_READY,.sdma_test={.restored=1}};
    for(unsigned i=0;i<0x200;i++)regs[i]=0;
    regs[AMD_SDMA_F32]=1;regs[AMD_SDMA_STATUS]=1;
    regs[AMD_SDMA_RB_CNTL]=0x40000;regs[AMD_SDMA_DOORBELL]=0x10000000;
    hang=bad=0;now=packets=0;
}
int main(void){
    amd_gpu_t g;
    uint32_t seq=0,first;
    reset(&g);
    CHECK(amd_sdma_queue_prepare(&g)==0);
    g.gart.frozen=1;
    g.sdma_run_result=AMD_HW_TIMEOUT; /* not without the boot test */
    CHECK(amd_sdma_queue_start(&g)==AMD_HW_UNAVAILABLE && regs[AMD_SDMA_F32]==1);
    g.sdma_run_result=AMD_HW_READY;
    CHECK(amd_sdma_queue_copy(&g,MEMORY,MEMORY+4096,16,&seq)==AMD_HW_UNAVAILABLE);
    CHECK(amd_sdma_queue_start(&g)==AMD_HW_READY && !(regs[AMD_SDMA_F32]&1U) &&
          (regs[AMD_SDMA_RB_CNTL]&1U) && !(regs[AMD_SDMA_DOORBELL]&0x10000000U));
    /* Only started: nothing moved yet */
    memory[0]=7;
    CHECK(amd_sdma_queue_copy(&g,MEMORY,MEMORY+4096,16,&first)==AMD_HW_READY && !memory[4096]);
    CHECK(amd_sdma_queue_wait(&g,first)==AMD_HW_READY && memory[4096]==7);
    /* More jobs than the ring holds, each one in its turn. The sequence wraps
     * past zero and the write pointer past 32 bits on the way. */
    g.sdma_queue.sequence=g.sdma_queue.done=ram[AMD_SDMA_QUEUE_RING/4]=0xffffffe0U;
    g.sdma_queue.ring.write=g.sdma_queue.ring.read=0x3ffff000ULL;
    regs[AMD_SDMA_RPTR]=regs[AMD_SDMA_WPTR]=0xffffc000U;
    for(unsigned i=0;i<100;i++){
        memory[i*8]=(uint8_t)(i+1);
        CHECK(amd_sdma_queue_copy(&g,MEMORY+i*8,MEMORY+8192+i*8,8,&seq)==AMD_HW_READY && seq);
    }
    CHECK(amd_sdma_queue_wait(&g,seq)==AMD_HW_READY && !bad && packets==101 && regs[AMD_SDMA_WPTR_HI]==1);
    for(unsigned i=0;i<100;i++)CHECK(memory[8192+i*8]==i+1);
    /* One that is large: packets of 4 MiB */
    CHECK(amd_sdma_queue_copy(&g,1ULL<<33,1ULL<<34,AMD_SDMA_COPY_MAX*2ULL+4,&seq)==AMD_HW_READY);
    CHECK(amd_sdma_queue_wait(&g,seq)==AMD_HW_READY && packets==104);
    CHECK(amd_sdma_queue_stop(&g)==AMD_HW_READY && !g.sdma_queue.active && !g.hw_unsafe &&
          regs[AMD_SDMA_F32]==1 && regs[AMD_SDMA_RB_CNTL]==0x40000 && !regs[AMD_SDMA_WPTR] &&
          !regs[AMD_SDMA_WPTR_HI] && !regs[AMD_SDMA_RB_BASE] && regs[AMD_SDMA_DOORBELL]==0x10000000);
    /* An engine that stops answering is halted and never used again */
    CHECK(amd_sdma_queue_start(&g)==AMD_HW_READY);
    hang=1;
    CHECK(amd_sdma_queue_copy(&g,MEMORY,MEMORY+4096,16,&seq)==AMD_HW_READY);
    CHECK(amd_sdma_queue_wait(&g,seq)==AMD_HW_TIMEOUT && g.hw_unsafe && regs[AMD_SDMA_F32]==1 &&
          !(regs[AMD_SDMA_RB_CNTL]&1U));
    CHECK(amd_sdma_queue_copy(&g,MEMORY,MEMORY+4096,16,&seq)==AMD_HW_UNAVAILABLE);
    return 0;
}
