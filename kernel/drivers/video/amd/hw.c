#include "amd_internal.h"
#include <kmsg.h>

const char *amd_hw_status_name(enum amd_hw_status state) {
    switch(state) {
        case AMD_HW_READY: return "ready";
        case AMD_HW_BUSY: return "busy";
        case AMD_HW_UNAVAILABLE: return "unavailable";
        case AMD_HW_TIMEOUT: return "timeout";
        case AMD_HW_RESTORE_FAILED: return "release failed";
        default: return "not checked";
    }
}

void amd_hardware_inspect(amd_gpu_t *gpu, int test) {
    if(gpu->asic->device != 0x164c || !amd_pci_accessible(gpu->dev))
        return;
    const amd_hub_regs_t *const hubs[] = { &amd_gfxhub_v1, &amd_mmhub_v1 };
    for(unsigned i = 0; i < AMD_HUB_COUNT; i++) {
        amd_hub_snapshot(gpu, hubs[i], &gpu->hubs[i]);
        amd_hub_apertures(gpu, hubs[i], &gpu->hubs[i]);
    }
    if(gpu->prepare_state == 1 && gpu->gmc.valid)
        amd_gart_plan(gpu->gart.dma, gpu->gart.aperture, gpu->gmc.fb_base,
                      gpu->gmc.fb_size, &gpu->gart_plan);
    amd_ih_hw_inspect(gpu);
    amd_psp_hw_inspect(gpu);
    /* Extra explicit opt-in, and only after the offline resource tests passed.
     * Refuse if either hub has an enabled client context. Firmware context 0
     * can remain enabled; it is never altered or invalidated by this test. */
    if(test && gpu->prepare_state == 1 && gpu->gmc.valid &&
       !((gpu->hubs[0].enabled_mask | gpu->hubs[1].enabled_mask) & 0xfffeU) &&
       gpu->hubs[0].state == AMD_HW_READY && gpu->hubs[1].state == AMD_HW_READY) {
        for(unsigned i = 0; i < AMD_HUB_COUNT; i++) {
            if(test == 2) {
                if(!amd_gart_plan_avoids_apertures(&gpu->gart_plan, &gpu->hubs[0]) ||
                   !amd_gart_plan_avoids_apertures(&gpu->gart_plan, &gpu->hubs[1])) {
                    gpu->hubs[i].root_test = AMD_HW_UNAVAILABLE;
                    break;
                }
                gpu->hubs[i].root_test = amd_hub_root_test(gpu, hubs[i]);
                if(gpu->hubs[i].root_test != AMD_HW_READY)
                    break;
            }
            gpu->hubs[i].test = amd_hub_test(gpu, hubs[i], &gpu->hubs[i]);
            if(gpu->hubs[i].test != AMD_HW_READY)
                break;
        }
    }
    for(unsigned i = 0; i < AMD_HUB_COUNT; i++)
        printk(KERN_INFO "amdgpu: %s %s enabled VMIDs=0x%x, TLB test=%s\n",
               hubs[i]->name, amd_hw_status_name(gpu->hubs[i].state),
               gpu->hubs[i].enabled_mask, amd_hw_status_name(gpu->hubs[i].test));
    printk(KERN_INFO "amdgpu: IH ring=%s, PSP mailbox=%s\n",
           amd_hw_status_name(gpu->ih_hw.state), amd_hw_status_name(gpu->psp_hw.state));
}
