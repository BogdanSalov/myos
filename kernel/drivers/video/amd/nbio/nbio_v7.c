#include "amd_internal.h"

/* Do not change posted framebuffer access, doorbells or interrupt routing.
 * These registers are shared with the display and other GPU engines. */
int amd_nbio_discover(amd_gpu_t *gpu) {
    if(!gpu->regs || !amd_pci_accessible(gpu->dev))
        return -1;
    if(gpu->asic->device != AMD_DEVICE_LUCIENNE)
        return 0; /* legacy PCI/MMIO discovery only */
    amd_nbio_t n = {0};
    uint32_t offsets[] = {0x000f, 0x00ff, 0x00c0, 0x00f1, 0x01d2};
    uint32_t *values[] = {&n.strap, &n.fb_control, &n.doorbell_control,
                         &n.ih_control, &n.ih_range};
    gpu->nbio = (amd_nbio_t){0};
    for(unsigned i = 0; i < sizeof(offsets)/sizeof(offsets[0]); i++)
        if(amd_soc15_read(gpu, AMD_NBIO_SEG2, offsets[i], values[i]) < 0 ||
           *values[i] == 0xffffffffU)
            return -1;
    n.revision = (n.strap >> 24) & 15U;
    n.fb_read = !!(n.fb_control & 1U);
    n.fb_write = !!(n.fb_control & 2U);
    n.doorbell_enabled = !!(n.doorbell_control & 1U);
    n.valid = 1;
    gpu->nbio = n;
    return 0;
}
