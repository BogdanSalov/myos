#include "amd_internal.h"
#include <drivers/video.h>
/* GOP physical address is interpreted only within this device's BAR0;
 * never subtract the GPU MC base from a CPU physical address. */
void amd_vram_discover(amd_gpu_t *g) {
    if(!g || !g->dev || g->vram.available)return;
    const pci_bar_t *bar=&g->dev->bar[AMD_VRAM_BAR];
    if(amd_contains_boot_fb(bar))
        amd_vram_scanout(&g->vram,bar->addr,bar->size,screen.phys,screen.buffer_size);
    if(g->bios_state==AMD_BIOS_VALID)
        amd_atom_vram_usage(&g->atom,&g->vram);
    if(g->asic->device==AMD_DEVICE_LUCIENNE) {
        uint64_t top=0;
        /* Unsupported/missing firmwareinfo falls back to conservative
         * fixed exclusions; malformed known tables never grant ownership. */
        if(g->bios_state!=AMD_BIOS_VALID || amd_atom_fw_top(&g->atom,&top)>=0)
            amd_vram_platform_exclusions(&g->vram,top);
    }
}
