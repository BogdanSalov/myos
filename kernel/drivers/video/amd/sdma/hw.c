#include "amd_internal.h"

/* SOC15 SDMA0 segment 0. Only read the common v4 registers.
 * A snapshot cannot establish engine ownership or firmware validity. */
#include "sdma_regs.h"
static int read_reg(amd_gpu_t *g,uint32_t reg,uint32_t *v) {
    return amd_soc15_read(g,AMD_SDMA0_SEG,reg,v)<0 || *v==0xffffffffU ? -1:0;
}
static int read_ptr(amd_gpu_t *g,uint32_t lo,uint64_t *p) {
    uint32_t h,l,h2;
    for(unsigned i=0;i<4;i++) {
        if(read_reg(g,lo+1,&h)<0 || read_reg(g,lo,&l)<0 ||
           read_reg(g,lo+1,&h2)<0)return -1;
        if(h==h2){*p=((uint64_t)h<<32)|l;return 0;}
    }
    return -1;
}
void amd_sdma_inspect(amd_gpu_t *g) {
    g->sdma_hw=(amd_sdma_hw_t){0};
    if(g->hw_unsafe || g->asic->device!=AMD_DEVICE_LUCIENNE ||
       !amd_pci_accessible(g->dev))return;
    amd_sdma_hw_t s={0};
    if(read_reg(g,0x25,&s.status)<0 || read_reg(g,0x2a,&s.f32)<0 ||
       read_reg(g,0x80,&s.rb_control)<0 || read_reg(g,0x8a,&s.ib_control)<0 ||
       read_ptr(g,0x83,&s.rptr)<0 || read_ptr(g,0x85,&s.wptr)<0)return;
    s.valid=1;g->sdma_hw=s;
}
