#include "amd_internal.h"
/* GFX9 GC segment 0, read-only command processor snapshot. */
#define GC_SEG 0x2000U
static int rd(amd_gpu_t *g,uint32_t r,uint32_t *v) {
    return amd_soc15_read(g,GC_SEG,r,v)<0 || *v==0xffffffffU?-1:0;
}
void amd_gfx_inspect(amd_gpu_t *g) {
    if(!g)return;
    g->gfx_hw=(amd_gfx_hw_t){0};
    if(!g->asic || g->asic->device!=AMD_DEVICE_LUCIENNE || g->hw_unsafe)return;
    amd_gfx_hw_t s={0};
    if(rd(g,0x4,&s.grbm)<0 || rd(g,2,&s.grbm2)<0 ||
       rd(g,0x1a0,&s.cp)<0 || rd(g,0x1b6,&s.me)<0 ||
       rd(g,0x8d,&s.mec)<0 || rd(g,0x1041,&s.rb_control)<0 ||
       rd(g,0x1c0,&s.rptr)<0)return;
    uint32_t hi,lo,hi2;
    for(unsigned i=0;i<4;i++){
        if(rd(g,0x1055,&hi)<0 || rd(g,0x1054,&lo)<0 ||
           rd(g,0x1055,&hi2)<0)return;
        if(hi==hi2){
            s.wptr=((uint64_t)hi<<32)|lo;s.valid=1;g->gfx_hw=s;return;
        }
    }
}
