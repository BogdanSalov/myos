#include "amd_internal.h"

/* Native PSP12 initialization, only reached through explicit hardware
 * modes. The posted GPU's dedicated UMA carveout is managed by this
 * driver, not ordinary CPU RAM. Reserve only one TMR candidate, never
 * expose the rest of VRAM. PSP SETUP_TMR is the separate acceptance step.
 * No arbitrary command-line address, no takeover of a live ring. */
static int reject(amd_gpu_t *g,enum amd_tmr_owner_status s){
    g->tmr_owner_status=s;return -1;
}
int amd_tmr_claim_native(amd_gpu_t *g,const boot_info_t *boot){
    if(!g)return -1;
    if(!g->asic || !g->dev || g->asic->device!=AMD_DEVICE_LUCIENNE ||
       !g->asic->integrated || !amd_pci_accessible(g->dev) ||
       !amd_contains_boot_fb(&g->dev->bar[AMD_VRAM_BAR]))
        return reject(g,AMD_TMR_OWNER_DEVICE);
    if(g->hw_unsafe || g->gart.frozen || g->gart_active || g->tmr.reserved ||
       g->tmr_owner_verified || g->vram.available || g->psp_hw.ring_attempted ||
       g->psp_hw.state!=AMD_HW_READY || !g->psp_hw.ring_empty)
        return reject(g,AMD_TMR_OWNER_BUSY);
    const uint64_t size=AMD_PSP_TMR_BYTES;
    const uint64_t capacity=g->vram.capacity,pa=g->gmc.fb_offset,va=g->gmc.fb_base;
    if(!g->gmc.valid || !g->vram.scanout_known || !g->vram.platform_exclusions_valid ||
       !capacity || capacity!=g->vram_size || capacity>g->gmc.fb_size ||
       capacity<size || !pa || pa>AMD_GFX9_MC_MASK || va>AMD_GFX9_MC_MASK ||
       capacity-1>AMD_GFX9_MC_MASK-pa || capacity-1>AMD_GFX9_MC_MASK-va ||
       ((pa|va)&(size-1)))return reject(g,AMD_TMR_OWNER_LAYOUT);
    /* Require the complete dedicated UMA range to lie outside memory
     * handed to the PMM, rather than selecting an arbitrary RAM hole. */
    if(!boot || !boot->ram_count || boot->ram_count>BOOT_RAM_MAX)
        return reject(g,AMD_TMR_OWNER_RAM);
    for(unsigned i=0;i<boot->ram_count;i++){
        const ram_range_t *r=&boot->ram[i];
        if(!r->size || r->size>~(uint64_t)0-r->base ||
           (pa<r->base+r->size && r->base<pa+capacity))
            return reject(g,AMD_TMR_OWNER_RAM);
    }
    /* On this posted APU preserve GOP, legacy/stolen and firmware top
     * allocations; honor all available ATOM reservations as well.
     * A malformed known ATOM table must not be mistaken for an absent one. */
    if(g->bios_state==AMD_BIOS_INVALID)return reject(g,AMD_TMR_OWNER_EXCLUSION);
    if(g->bios_state==AMD_BIOS_VALID){
        const uint8_t *p;uint16_t n;
        if(amd_atom_data_table(&g->atom,11,&p,&n)==0 &&
           !g->vram.atom_usage_valid)return reject(g,AMD_TMR_OWNER_EXCLUSION);
    }
    /* Allocate toward the top, below the protected tail. Keep the low
     * pre-OS allocations untouched even when scanout uses only a few MiB. */
    uint64_t off=(capacity-size)&~(size-1);
    while(off>=8ULL*1024*1024){
        if(!amd_vram_contains_observation(&g->vram,off,size)){
            if(amd_range_init(&g->vram.pool,off,size)<0)break;
            g->vram.available=1;g->vram.firmware_reserved=capacity-size;
            g->tmr_owner_verified=1;g->tmr_owner_status=AMD_TMR_OWNER_NATIVE;
            return 0;
        }
        off-=size;
    }
    return reject(g,AMD_TMR_OWNER_EXCLUSION);
}
