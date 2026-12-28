#include "amd_internal.h"

/* OSSSYS 4.0 ring 0 snapshot. Do not ACK interrupts or modify pointers. */
void amd_ih_hw_inspect(amd_gpu_t *gpu) {
    amd_ih_hw_t *s = &gpu->ih_hw;
    s->state = AMD_HW_UNAVAILABLE;
    int count = pci_irq_count(gpu->dev);
    s->irq_count = count > 0 ? (unsigned) count : 0;
    if(amd_soc15_read(gpu, AMD_IH_SEG, AMD_IH_CONTROL, &s->control) < 0 ||
       amd_soc15_read(gpu, AMD_IH_SEG, AMD_IH_RPTR, &s->rptr) < 0 ||
       amd_soc15_read(gpu, AMD_IH_SEG, AMD_IH_WPTR, &s->wptr) < 0 ||
       s->control == 0xffffffffU || s->rptr == 0xffffffffU || s->wptr == 0xffffffffU)
        return;
    s->state = s->control & (AMD_IH_INTR | AMD_IH_ENABLE) ? AMD_HW_BUSY : AMD_HW_READY;
}
