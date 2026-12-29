#include "amd_internal.h"
/* HDP 4.0 is shared with the firmware framebuffer. Never change its
 * nonsurface mapping merely because PCI probing succeeded. */
#define HDP_SEG 0x0f20U
static int rd(amd_gpu_t *g,uint32_t reg,uint32_t *v) {
    return amd_soc15_read(g,HDP_SEG,reg,v)<0 || *v==0xffffffffU ? -1:0;
}
void amd_hdp_discover(amd_gpu_t *g) {
    if(!g || !g->asic || g->asic->device!=AMD_DEVICE_LUCIENNE || g->hw_unsafe)return;
    g->hdp=(amd_hdp_t){0};
    amd_hdp_t h={0};
    uint32_t lo,hi;
    if(rd(g,0x40,&lo)<0 || rd(g,0x42,&hi)<0 || (hi&~0xffU) ||
       rd(g,0xcc,&h.host_path)<0 || rd(g,0xd3,&h.misc)<0)return;
    h.base=((uint64_t)hi<<40)|((uint64_t)lo<<8);
    h.matches_gmc=g->gmc.valid && h.base==g->gmc.fb_base;
    h.flush_invalidates=!!(h.misc&1U);
    h.valid=1;g->hdp=h;
}
