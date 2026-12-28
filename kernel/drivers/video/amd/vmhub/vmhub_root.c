#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* Verify register programming on a DISABLED client VMID. This does not
 * activate GART. Never write the enable bit, global aperture/cache controls
 * or VMID0. Restore all six original values even after a failed write/read. */
enum amd_hw_status amd_hub_root_test(amd_gpu_t *gpu, const amd_hub_regs_t *h) {
    const amd_gart_plan_t *p = &gpu->gart_plan;
    if(!p->valid || gpu->hw_unsafe)
        return AMD_HW_UNAVAILABLE;
    uint32_t ctrl;
    if(amd_soc15_read(gpu, h->base, h->context0 + AMD_TEST_VMID, &ctrl) < 0 ||
       ctrl == 0xffffffffU)
        return AMD_HW_UNAVAILABLE;
    if(ctrl & AMD_VM_CONTEXT_ENABLE)
        return AMD_HW_BUSY;
    unsigned n = AMD_TEST_VMID * 2U;
    uint32_t reg[] = { h->pt_base0+n, h->pt_base0+n+1, h->pt_start0+n,
        h->pt_start0+n+1, h->pt_end0+n, h->pt_end0+n+1 };
    uint32_t saved[6], value[] = { (uint32_t)p->root, (uint32_t)(p->root >> 32),
        (uint32_t)(p->start >> 12), (uint32_t)(p->start >> 44),
        (uint32_t)(p->end >> 12), (uint32_t)(p->end >> 44) };
    for(unsigned i = 0; i < 6; i++)
        if(amd_soc15_read(gpu, h->base, reg[i], &saved[i]) < 0 ||
           ((i & 1U) && saved[i] == 0xffffffffU))
            return AMD_HW_UNAVAILABLE;
    if(amd_soc15_read(gpu, h->base, h->context0 + AMD_TEST_VMID, &ctrl) < 0 ||
       ctrl == 0xffffffffU)
        return AMD_HW_UNAVAILABLE;
    if(ctrl & AMD_VM_CONTEXT_ENABLE)
        return AMD_HW_BUSY;
    unsigned attempted = 0;
    enum amd_hw_status result = AMD_HW_READY;
    dma_wmb();
    for(unsigned i = 0; i < 6; i++) {
        attempted = i + 1;
        if(amd_soc15_write(gpu, h->base, reg[i], value[i]) < 0) {
            result = AMD_HW_UNAVAILABLE;
            break;
        }
    }
    if(result == AMD_HW_READY) {
        for(unsigned i = 0; i < 6; i++) {
            uint32_t actual;
            if(amd_soc15_read(gpu, h->base, reg[i], &actual) < 0 || actual != value[i]) {
                result = AMD_HW_UNAVAILABLE;
                break;
            }
        }
    }
    /* Context remains disabled; restore in reverse order and verify. */
    while(attempted) {
        unsigned i = --attempted;
        uint32_t actual;
        if(amd_soc15_write(gpu, h->base, reg[i], saved[i]) < 0 ||
           amd_soc15_read(gpu, h->base, reg[i], &actual) < 0 || actual != saved[i])
            result = AMD_HW_RESTORE_FAILED;
    }
    return result;
}
