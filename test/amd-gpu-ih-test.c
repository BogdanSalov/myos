#include "../kernel/drivers/video/amd/amd_internal.h"
#include <drivers/dma_mem.h>
#define CHECK(x) do { if(!(x)) return __LINE__; } while(0)
static uint32_t ih_regs[0x200], nbio_regs[0x200];
static uint8_t ring[AMD_IH_BYTES];
static uint32_t wb,rb;
static uint8_t dummy[4096];
static unsigned writes,fail_at,attach_fail,attach_count;
static uint16_t command;
static amd_asic_t asic={.device=AMD_DEVICE_LUCIENNE};
static pci_dev_t dev;
static uint32_t *reg_ptr(uint32_t base,uint32_t reg) {
    if(reg>=0x200)return NULL;
    if(base==AMD_IH_SEG)return &ih_regs[reg];
    if(base==AMD_NBIO_SEG2)return &nbio_regs[reg];
    return NULL;
}
int amd_soc15_read(const amd_gpu_t *g,uint32_t base,uint32_t reg,uint32_t *out) {
    (void)g; uint32_t *p=reg_ptr(base,reg); if(!p)return -1;
    *out=*p;return 0;
}
int amd_soc15_write(const amd_gpu_t *g,uint32_t base,uint32_t reg,uint32_t v) {
    (void)g; uint32_t *p=reg_ptr(base,reg); if(!p)return -1;
    *p=v;return ++writes==fail_at?-1:0;
}
int amd_pci_accessible(pci_dev_t *d){return d==&dev;}
uint16_t pci_config_read16(uint16_t seg,uint8_t bus,uint8_t d,uint8_t func,uint16_t off){
    (void)seg;(void)bus;(void)d;(void)func;return off==4?command:0xffffU;
}
void *dma_alloc_coherent(size_t size,dma_addr_t mask,dma_addr_t *dma){
    if(size!=4096 || mask<0x300fff)return NULL;
    *dma=0x300000;return dummy;
}
void dma_free_coherent(void *cpu,size_t size){(void)cpu;(void)size;}
int amd_ih_msi_attach(amd_gpu_t *g){
    attach_count++;g->ih_hw.vector=0x50;return attach_fail?-1:0;
}
static void reset(amd_gpu_t *g){
    *g=(amd_gpu_t){.asic=&asic,.dev=&dev,.prepare_state=1,.nbio={.valid=1},
        .ih={.cpu=ring,.dma=0x100000,.bytes=sizeof(ring),
             .wptr_dma=0x200000,.wptr_cpu=&wb,.rptr_cpu=&rb}};
    for(unsigned i=0;i<0x200;i++)ih_regs[i]=nbio_regs[i]=0;
    ih_regs[AMD_IH_STATUS]=AMD_IH_IDLE_MASK;
    writes=fail_at=attach_fail=attach_count=wb=rb=0;command=6;
}
int main(void){
    uint32_t c,p;
    CHECK(amd_ih_config(0x100000,0x200000,16384,&c)==0 && (c&0x3eU)==24);
    CHECK(!(c&(AMD_IH_ENABLE|AMD_IH_INTR)));
    CHECK(amd_ih_config(0x100001,0x200000,16384,&c)<0);
    CHECK(amd_ih_config(0x100000,0x200000,12288,&c)<0);
    CHECK(amd_ih_config(1ULL<<44,0x200000,16384,&c)<0);
    CHECK(amd_ih_producer(0x40020,16384,&p)==0 && p==32);
    CHECK(amd_ih_producer(33,16384,&p)<0);
    CHECK(amd_ih_producer(16384,16384,&p)<0);
    CHECK(amd_ih_producer(4,16384,&p)<0);
    amd_gpu_t g;
    reset(&g); command=2;
    CHECK(amd_ih_start(&g)<0 && !writes && !attach_count);
    reset(&g);ih_regs[AMD_IH_RING2]=1;
    CHECK(amd_ih_start(&g)<0 && !writes);
    reset(&g);fail_at=5;
    CHECK(amd_ih_start(&g)==-2 && !g.ih_hw.running && !attach_count);
    CHECK(!ih_regs[AMD_IH_BASE_LO] && !nbio_regs[AMD_IH_NBIO_DUMMY]);
    reset(&g);attach_fail=1;
    CHECK(amd_ih_start(&g)==-2 && !g.ih_hw.running && attach_count==1);
    CHECK(!(ih_regs[AMD_IH_CONTROL]&AMD_IH_ENABLE));
    reset(&g);
    CHECK(amd_ih_start(&g)==0 && g.ih_hw.running && attach_count==1);
    CHECK((ih_regs[AMD_IH_CONTROL]&(AMD_IH_ENABLE|AMD_IH_INTR))==(AMD_IH_ENABLE|AMD_IH_INTR));
    ring[0]=0x12;ring[1]=0x34;wb=32;
    amd_ih_handle(&g);
    CHECK(g.ih_hw.interrupts==1 && g.ih_hw.vectors==1 && g.ih_hw.last_source==0x1234);
    CHECK(ih_regs[AMD_IH_RPTR]==32);
    wb=33;amd_ih_handle(&g);
    CHECK(g.ih_hw.fault && !g.ih_hw.running && g.ih_hw.stop_confirmed);
    CHECK(!(ih_regs[AMD_IH_CONTROL]&(AMD_IH_ENABLE|AMD_IH_INTR)));
    CHECK(amd_ih_start(&g)<0);
    return 0;
}
