#include "amd_internal.h"

static int read_reg(amd_gpu_t *gpu, const amd_hub_regs_t *hub, uint32_t reg, uint32_t *out) {
    return amd_soc15_read(gpu, hub->base, reg, out) < 0 || *out == 0xffffffffU ? -1 : 0;
}

void amd_hub_snapshot(amd_gpu_t *gpu, const amd_hub_regs_t *hub, amd_hub_state_t *s) {
    *s = (amd_hub_state_t) { .state = AMD_HW_UNAVAILABLE };
    for(unsigned i = 0; i < 16; i++) {
        if(read_reg(gpu, hub, hub->context0 + i, &s->control[i]) < 0)
            return;
        if(s->control[i] & AMD_VM_CONTEXT_ENABLE)
            s->enabled_mask |= 1U << i;
    }
    unsigned n = AMD_TEST_VMID * 2U;
    /* Low halves may legitimately equal all ones. High halves and context
     * control are checked separately to distinguish an absent MMIO block. */
    if(amd_soc15_read(gpu, hub->base, hub->pt_base0 + n, &s->base_lo) < 0 ||
       read_reg(gpu, hub, hub->pt_base0 + n + 1, &s->base_hi) < 0 ||
       amd_soc15_read(gpu, hub->base, hub->pt_start0 + n, &s->start_lo) < 0 ||
       read_reg(gpu, hub, hub->pt_start0 + n + 1, &s->start_hi) < 0 ||
       amd_soc15_read(gpu, hub->base, hub->pt_end0 + n, &s->end_lo) < 0 ||
       read_reg(gpu, hub, hub->pt_end0 + n + 1, &s->end_hi) < 0)
        return;
    s->state = s->enabled_mask & (1U << AMD_TEST_VMID) ? AMD_HW_BUSY : AMD_HW_READY;
}

/* No context enable, no page-table pointer write, no VMID0 modification.
 * Test only invalidation engine 17 for a disabled context. Require all
 * address range registers already configured by firmware; otherwise skip.
 */
enum amd_hw_status amd_hub_test(amd_gpu_t *gpu, const amd_hub_regs_t *hub,
                                const amd_hub_state_t *s) {
    uint32_t ctrl;
    if(s->state != AMD_HW_READY)
        return s->state;
    if(read_reg(gpu, hub, hub->context0 + AMD_TEST_VMID, &ctrl) < 0)
        return AMD_HW_UNAVAILABLE;
    if(ctrl & AMD_VM_CONTEXT_ENABLE)
        return AMD_HW_BUSY;
    /* Test is intentionally limited to TLB command/ACK, not a memory access.
     * It does not enable a context or make a CPU DMA buffer reachable. */
    return amd_tlb_invalidate_test(gpu, hub);
}
