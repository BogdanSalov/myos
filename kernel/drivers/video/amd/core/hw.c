#include "amd_internal.h"
#include <kmsg.h>

const char *amd_hw_status_name(enum amd_hw_status state) {
    switch(state) {
        case AMD_HW_READY: return "ready";
        case AMD_HW_BUSY: return "busy";
        case AMD_HW_UNAVAILABLE: return "unavailable";
        case AMD_HW_TIMEOUT: return "timeout";
        case AMD_HW_RESTORE_FAILED: return "restore/release failed";
        case AMD_HW_SKIPPED: return "skipped";
        case AMD_HW_REJECTED: return "firmware rejected";
        case AMD_HW_VERIFY_FAILED: return "output verification failed";
        default: return "not checked";
    }
}

const amd_hub_regs_t *const amd_hubs[AMD_HUB_COUNT] = { &amd_gfxhub_v1, &amd_mmhub_v1 };

void amd_hardware_inspect(amd_gpu_t *gpu, enum amd_hw_mode mode) {
    if(gpu->hw_unsafe || gpu->asic->device != AMD_DEVICE_LUCIENNE || !amd_pci_accessible(gpu->dev))
        return;
    amd_nbio_discover(gpu);
    gpu->gart_plan = (amd_gart_plan_t) {0};
    for(unsigned i = 0; i < AMD_HUB_COUNT; i++) {
        amd_hub_snapshot(gpu, amd_hubs[i], &gpu->hubs[i]);
        amd_hub_apertures(gpu, amd_hubs[i], &gpu->hubs[i]);
        if(mode == AMD_HW_TEST_ROOT || mode == AMD_HW_TEST_TLB)
            gpu->hubs[i].test = AMD_HW_SKIPPED;
        if(mode == AMD_HW_TEST_ROOT) gpu->hubs[i].root_test = AMD_HW_SKIPPED;
        if(mode == AMD_HW_TEST_CONTEXT) gpu->hubs[i].context_test = AMD_HW_SKIPPED;
    }
    if(gpu->prepare_state == 1 && gpu->gmc.valid &&
       amd_gart_plan(gpu->gart.dma, gpu->gart.aperture, gpu->gmc.fb_base,
                     gpu->gmc.fb_size, &gpu->gart_plan)==0) {
        /* Search only before BO addresses are assigned. Avoid both posted
         * hubs' apertures without modifying firmware/display registers. */
        amd_gart_plan_t *p=&gpu->gart_plan;
        if(!amd_gart_plan_avoids_apertures(p,&gpu->hubs[0]) ||
           !amd_gart_plan_avoids_apertures(p,&gpu->hubs[1])) {
            uint64_t fb=gpu->gmc.fb_base, end=fb+gpu->gmc.fb_size;
            uint64_t span=gpu->gart.aperture;
            p->valid=0;
            for(uint64_t va=0;va<(1ULL<<40);va+=(1ULL<<32)) {
                if(va<end && fb<va+span)continue;
                amd_gart_plan_t candidate={.root=p->root,.start=va,
                    .end=va+span-1,.valid=1};
                if(amd_gart_plan_avoids_apertures(&candidate,&gpu->hubs[0]) &&
                   amd_gart_plan_avoids_apertures(&candidate,&gpu->hubs[1])) {
                    *p=candidate;break;
                }
            }
        }
        if(p->valid)
            printk(KERN_INFO "amdgpu: low GART MC range 0x%lx-0x%lx root=0x%lx\n",
                   p->start,p->end,p->root);
        else
            printk(KERN_INFO "amdgpu: no safe low GART MC range\n");
    }
    amd_ih_hw_inspect(gpu);
    amd_psp_hw_inspect(gpu);
    /* Extra explicit opt-in, and only after the offline resource tests passed.
     * Refuse if either hub has an enabled client context. Firmware context 0
     * can remain enabled; it is never altered or invalidated by this test. */
    if(mode != AMD_HW_SNAPSHOT && gpu->prepare_state == 1 && gpu->gmc.valid &&
       !((gpu->hubs[0].enabled_mask | gpu->hubs[1].enabled_mask) & 0xfffeU) &&
       gpu->hubs[0].state == AMD_HW_READY && gpu->hubs[1].state == AMD_HW_READY) {
        for(unsigned i = 0; i < AMD_HUB_COUNT; i++) {
            if(mode == AMD_HW_TEST_CONTEXT) {
                /* Stronger gate than the read/write test: no enabled context,
                 * no existing GART mappings, posted caches and valid NBIO. */
                if(!gpu->nbio.valid || !gpu->nbio.fb_read ||
                   gpu->hubs[0].enabled_mask || gpu->hubs[1].enabled_mask ||
                   gpu->gart.bound || !amd_gart_plan_avoids_apertures(&gpu->gart_plan, &gpu->hubs[0]) ||
                   !amd_gart_plan_avoids_apertures(&gpu->gart_plan, &gpu->hubs[1]) ||
                   !(gpu->hubs[0].l1 & gpu->hubs[0].l2 & 1U) ||
                   !(gpu->hubs[1].l1 & gpu->hubs[1].l2 & 1U)) {
                    gpu->hubs[i].context_test = AMD_HW_BUSY;
                    break;
                }
                gpu->hubs[i].context_test = amd_hub_context_test(gpu, amd_hubs[i]);
                if(gpu->hubs[i].context_test == AMD_HW_RESTORE_FAILED)
                    amd_quarantine(gpu);
                if(gpu->hubs[i].context_test != AMD_HW_READY)
                    break;
                continue;
            }
            if(mode == AMD_HW_TEST_ROOT) {
                if(!amd_gart_plan_avoids_apertures(&gpu->gart_plan, &gpu->hubs[0]) ||
                   !amd_gart_plan_avoids_apertures(&gpu->gart_plan, &gpu->hubs[1])) {
                    gpu->hubs[i].root_test = AMD_HW_UNAVAILABLE;
                    break;
                }
                gpu->hubs[i].root_test = amd_hub_root_test(gpu, amd_hubs[i]);
                if(gpu->hubs[i].root_test == AMD_HW_RESTORE_FAILED)
                    amd_quarantine(gpu);
                if(gpu->hubs[i].root_test != AMD_HW_READY)
                    break;
            }
            gpu->hubs[i].test = amd_hub_test(gpu, amd_hubs[i], &gpu->hubs[i]);
            if(gpu->hubs[i].test == AMD_HW_RESTORE_FAILED)
                amd_quarantine(gpu);
            if(gpu->hubs[i].test != AMD_HW_READY)
                break;
        }
    }
    for(unsigned i = 0; i < AMD_HUB_COUNT; i++)
        printk(KERN_INFO "amdgpu: %s %s enabled VMIDs=0x%x, TLB test=%s\n",
               amd_hubs[i]->name, amd_hw_status_name(gpu->hubs[i].state),
               gpu->hubs[i].enabled_mask, amd_hw_status_name(gpu->hubs[i].test));
    printk(KERN_INFO "amdgpu: IH ring=%s, PSP mailbox=%s\n",
           amd_hw_status_name(gpu->ih_hw.state), amd_hw_status_name(gpu->psp_hw.state));
    const amd_psp_hw_t *p=&gpu->psp_hw;
    printk(KERN_INFO "amdgpu: PSP read=0x%x all-ones=0x%x stable=%d MMIO=%lu bytes\n",
           p->read_mask,p->invalid_mask,p->stable,gpu->dev->bar[AMD_REG_BAR].size);
    printk(KERN_INFO "amdgpu: PSP boot=%08x cmd=%08x sol=%08x rptr=%08x wptr=%08x\n",
           p->bootloader,p->mailbox,p->sign_of_life,p->rptr,p->wptr);
    printk(KERN_INFO "amdgpu: PSP ring base=%08x:%08x size=%08x empty=%d\n",
           p->ring_hi,p->ring_lo,p->ring_size,p->ring_empty);
}
