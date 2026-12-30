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

/* HDP maintenance is for CPU access through the VRAM aperture, not a
 * substitute for GPU cache packets or IOMMU invalidation. NBIO 7.0 has
 * a dedicated direct coherency flush register (segment 2). */
int amd_hdp_flush(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->hdp.valid || !g->hdp.matches_gmc ||
       !g->nbio.valid || !g->gart_active)return -1;
    uint32_t v;
    asm volatile("sfence" ::: "memory");
    if(amd_soc15_write(g,AMD_NBIO_SEG2,0xf7U,0)<0 ||
       amd_soc15_read(g,AMD_NBIO_SEG2,0xf7U,&v)<0 || v==0xffffffffU)return -1;
    g->hdp.flushes++;return 0;
}
int amd_hdp_invalidate(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->hdp.valid || !g->hdp.matches_gmc ||
       !g->gart_active)return -1;
    uint32_t v;
    if(amd_soc15_write(g,HDP_SEG,0xd1U,1)<0 ||
       rd(g,0xd3U,&v)<0)return -1;
    asm volatile("lfence" ::: "memory");
    g->hdp.invalidations++;return 0;
}
