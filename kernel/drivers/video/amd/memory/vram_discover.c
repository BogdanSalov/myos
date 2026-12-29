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
}
