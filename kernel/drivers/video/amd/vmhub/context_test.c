#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* Experimental single-hub, empty-table enable/disable round trip.
 * No engine is submitted, no VMID0, no shared aperture/cache changes.
 * Failure to disable means the table must remain allocated. */
enum amd_hw_status amd_hub_context_test(amd_gpu_t *g, const amd_hub_regs_t *h) {
    if(!g || g->hw_unsafe || !g->gart_plan.valid || !g->gart.entries || g->gart.bound)
        return AMD_HW_UNAVAILABLE;
    uint32_t ctrl, reg = h->context0 + AMD_TEST_VMID;
    for(unsigned i = 0; i < 16; i++) {
        uint32_t v;
        if(amd_soc15_read(g, h->base, h->context0+i, &v) < 0 || v == 0xffffffffU)
            return AMD_HW_UNAVAILABLE;
        if(v & AMD_VM_CONTEXT_ENABLE) return AMD_HW_BUSY;
    }
    if(amd_soc15_read(g, h->base, reg, &ctrl) < 0 || ctrl == 0xffffffffU)
        return AMD_HW_UNAVAILABLE;
    if(ctrl & 1U) return AMD_HW_BUSY;
    /* Verify the disabled-context invalidation handshake before changing it. */
    enum amd_hw_status result = amd_tlb_invalidate_test(g, h);
    if(result != AMD_HW_READY) return result;
    unsigned n = AMD_TEST_VMID * 2;
    uint32_t regs[] = {h->pt_base0+n,h->pt_base0+n+1,h->pt_start0+n,
                      h->pt_start0+n+1,h->pt_end0+n,h->pt_end0+n+1};
    const amd_gart_plan_t *p = &g->gart_plan;
    uint32_t val[] = {(uint32_t)p->root,(uint32_t)(p->root>>32),
        (uint32_t)(p->start>>12),(uint32_t)(p->start>>44),
        (uint32_t)(p->end>>12),(uint32_t)(p->end>>44)};
    uint32_t saved[6], actual;
    for(unsigned i=0;i<6;i++)
        if(amd_soc15_read(g,h->base,regs[i],&saved[i])<0 ||
           ((i&1U) && saved[i]==0xffffffffU)) return AMD_HW_UNAVAILABLE;
    unsigned attempted=0;
    dma_wmb();
    for(unsigned i=0;i<6;i++) {
        attempted=i+1;
        if(amd_soc15_write(g,h->base,regs[i],val[i])<0 ||
           amd_soc15_read(g,h->base,regs[i],&actual)<0 || actual!=val[i]) {
            result=AMD_HW_UNAVAILABLE;
            goto restore;
        }
    }
    if(amd_soc15_read(g,h->base,reg,&actual)<0 || actual!=ctrl) {
        /* External change of ownership: do not overwrite a live root. */
        return AMD_HW_RESTORE_FAILED;
    }
    /* depth/block size/retry zero; preserve other posted fields. */
    if(amd_soc15_write(g,h->base,reg,(ctrl & ~0xffU)|1U)<0 ||
       amd_soc15_read(g,h->base,reg,&actual)<0 || (actual & 0xffU)!=1U)
        result=AMD_HW_UNAVAILABLE;
    /* Always disable and verify BEFORE restoring any table pointer. */
    if(amd_soc15_write(g,h->base,reg,ctrl)<0 ||
       amd_soc15_read(g,h->base,reg,&actual)<0 || actual!=ctrl)
        return AMD_HW_RESTORE_FAILED;
restore:
    while(attempted) {
        unsigned i=--attempted;
        if(amd_soc15_write(g,h->base,regs[i],saved[i])<0 ||
           amd_soc15_read(g,h->base,regs[i],&actual)<0 || actual!=saved[i])
            result=AMD_HW_RESTORE_FAILED;
    }
    if(result!=AMD_HW_RESTORE_FAILED) {
        enum amd_hw_status tlb=amd_tlb_invalidate_test(g,h);
        if(tlb!=AMD_HW_READY) result=AMD_HW_RESTORE_FAILED;
    }
    return result;
}
