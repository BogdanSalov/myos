#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* VMID0 depth-zero system domain, with preposted global cache/aperture
 * configuration. Do not reset the GPU or overwrite a firmware context.
 * Boot-only transaction; the live table is immutable until reboot. */
static void registers(const amd_hub_regs_t *h,uint32_t r[7]) {
    r[0]=h->pt_base0;r[1]=h->pt_base0+1;
    r[2]=h->pt_start0;r[3]=h->pt_start0+1;
    r[4]=h->pt_end0;r[5]=h->pt_end0+1;r[6]=h->context0;
}
static int rd(amd_gpu_t *g,const amd_hub_regs_t *h,uint32_t r,uint32_t *v) {
    return amd_soc15_read(g,h->base,r,v);
}
static int set(amd_gpu_t *g,const amd_hub_regs_t *h,uint32_t r,uint32_t v) {
    uint32_t actual;
    return amd_soc15_write(g,h->base,r,v)<0 ||
        rd(g,h,r,&actual)<0 || actual!=v ? -1:0;
}
static int contexts_idle(amd_gpu_t *g,const amd_hub_regs_t *h) {
    for(unsigned i=0;i<16;i++){
        uint32_t v;
        if(rd(g,h,h->context0+i,&v)<0 || v==0xffffffffU || (v&1U))return 0;
    }
    return 1;
}
static int ih_idle(amd_gpu_t *g) {
    const uint32_t regs[]={AMD_IH_CONTROL,AMD_IH_RING1,AMD_IH_RING2};
    for(unsigned i=0;i<3;i++){
        uint32_t v;
        if(amd_soc15_read(g,AMD_IH_SEG,regs[i],&v)<0 || v==0xffffffffU ||
           (v&(AMD_IH_ENABLE|AMD_IH_INTR)))return 0;
    }
    return 1;
}
static enum amd_hw_status restore(amd_gpu_t *g) {
    /* Disable both owned contexts before restoring either root. If any
     * disable fails, retain all pages and avoid further writes. */
    for(unsigned j=AMD_HUB_COUNT;j>0;j--){
        unsigned i=j-1;
        amd_gart_hub_t *s=&g->gart_hubs[i];
        if(!s->touched)continue;
        const amd_hub_regs_t *h=amd_hubs[i];
        if(set(g,h,h->context0,s->saved[6])<0)goto failed;
        s->enabled=0;
    }
    for(unsigned j=AMD_HUB_COUNT;j>0;j--){
        unsigned i=j-1;
        amd_gart_hub_t *s=&g->gart_hubs[i];
        if(!s->touched)continue;
        const amd_hub_regs_t *h=amd_hubs[i];
        uint32_t r[7];registers(h,r);
        while(s->touched){
            unsigned k=--s->touched;
            if(set(g,h,r[k],s->saved[k])<0)goto failed;
        }
        if(amd_tlb_invalidate_owned(g,h)!=AMD_HW_READY)goto failed;
    }
    g->gart_active=0;g->gart.frozen=0;return AMD_HW_READY;
failed:
    g->gart_active=0;
    amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
}
enum amd_hw_status amd_gart_deactivate(amd_gpu_t *g) {
    /* Only callable before any engine can consume our mappings. */
    if(!g || g->hw_unsafe || !g->gart_active || g->ih_hw.start_attempted || g->psp_hw.ring_attempted || g->sdma_test.attempted)
        return AMD_HW_UNAVAILABLE;
    return restore(g);
}
enum amd_hw_status amd_gart_activate(amd_gpu_t *g) {
    if(!g || !g->asic || !g->dev || g->hw_unsafe || g->gart.frozen || g->gart_active ||
       g->asic->device!=AMD_DEVICE_LUCIENNE || g->prepare_state!=1 ||
       !g->gmc.valid || !g->nbio.valid || !g->nbio.fb_read ||
       !g->gart_plan.valid || !g->gart.entries || !g->gart.bound ||
       !g->sdma_test.prepared || g->ih_hw.start_attempted ||
       !amd_pci_accessible(g->dev))return AMD_HW_UNAVAILABLE;
    pci_dev_t *d=g->dev;
    uint16_t cmd=pci_config_read16(d->segment,d->bus,d->dev,d->func,4);
    if(cmd==0xffffU || !(cmd&4U) || !ih_idle(g))return AMD_HW_BUSY;
    amd_sdma_inspect(g);
    if(!g->sdma_hw.valid || !(g->sdma_hw.status&1U) ||
       ((g->sdma_hw.rb_control|g->sdma_hw.ib_control)&1U) ||
       g->sdma_hw.rptr!=g->sdma_hw.wptr)return AMD_HW_BUSY;
    for(unsigned i=0;i<AMD_HUB_COUNT;i++){
        const amd_hub_regs_t *h=amd_hubs[i];
        amd_hub_state_t *s=&g->hubs[i];
        amd_hub_snapshot(g,h,s);amd_hub_apertures(g,h,s);
        if(s->state!=AMD_HW_READY || s->enabled_mask || !contexts_idle(g,h))
            return AMD_HW_BUSY;
        if(!(s->l1&s->l2&1U) || !amd_gart_plan_avoids_apertures(&g->gart_plan,s))
            return AMD_HW_UNAVAILABLE;
        amd_gart_hub_t *save=&g->gart_hubs[i];
        *save=(amd_gart_hub_t){0};
        uint32_t r[7];registers(h,r);
        for(unsigned k=0;k<7;k++)
            if(rd(g,h,r[k],&save->saved[k])<0 ||
               ((k==1 || k==3 || k==5 || k==6) && save->saved[k]==0xffffffffU))
                return AMD_HW_UNAVAILABLE;
        if(save->saved[6]&1U)return AMD_HW_BUSY;
    }
    g->gart.frozen=1;
    const amd_gart_plan_t *p=&g->gart_plan;
    uint32_t v[6]={(uint32_t)p->root,(uint32_t)(p->root>>32),
        (uint32_t)(p->start>>12),(uint32_t)(p->start>>44),
        (uint32_t)(p->end>>12),(uint32_t)(p->end>>44)};
    enum amd_hw_status status=AMD_HW_UNAVAILABLE;
    dma_wmb();
    for(unsigned i=0;i<AMD_HUB_COUNT;i++){
        status=AMD_HW_UNAVAILABLE;
        const amd_hub_regs_t *h=amd_hubs[i];
        amd_gart_hub_t *s=&g->gart_hubs[i];
        uint32_t r[7],actual;registers(h,r);
        if(!contexts_idle(g,h))goto rollback;
        for(unsigned k=0;k<6;k++){
            s->touched=k+1;
            if(set(g,h,r[k],v[k])<0)goto rollback;
        }
        if(rd(g,h,r[6],&actual)<0 || actual!=s->saved[6]){
            amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
        }
        status=amd_tlb_invalidate_owned(g,h);
        if(status!=AMD_HW_READY)goto rollback;
        status=AMD_HW_UNAVAILABLE;
        if(set(g,h,r[6],(s->saved[6]&~0xffU)|1U)<0)goto rollback;
        s->enabled=1;
        status=amd_tlb_invalidate_owned(g,h);
        if(status!=AMD_HW_READY)goto rollback;
    }
    g->gart_active=1;
    return AMD_HW_READY;
rollback:
    if(status==AMD_HW_RESTORE_FAILED){
        amd_quarantine(g);return status;
    }
    return restore(g)==AMD_HW_READY?status:AMD_HW_RESTORE_FAILED;
}
