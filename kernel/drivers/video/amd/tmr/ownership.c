#include "amd_internal.h"

const char *amd_tmr_owner_name(enum amd_tmr_owner_status s) {
    switch(s){
        case AMD_TMR_OWNER_NO_GRANT:return "no exclusive boot grant";
        case AMD_TMR_OWNER_DEVICE:return "grant device mismatch";
        case AMD_TMR_OWNER_LAYOUT:return "invalid GMC/grant layout";
        case AMD_TMR_OWNER_EXCLUSION:return "overlaps firmware or scanout";
        case AMD_TMR_OWNER_RAM:return "overlaps kernel RAM";
        case AMD_TMR_OWNER_BUSY:return "device or allocator busy";
        case AMD_TMR_OWNER_VERIFIED:return "exclusive TMR grant verified";
        case AMD_TMR_OWNER_NATIVE:return "native UMA TMR reservation";
        default:return "not checked";
    }
}
static int refuse(amd_gpu_t *g,enum amd_tmr_owner_status s) {
    g->tmr_owner_status=s;return -1;
}
/* Only a trusted platform producer can establish exclusivity. Never infer
 * this from an empty ring, RAM holes, ATOM hints, or a boot argument. */
int amd_tmr_claim(amd_gpu_t *g,const boot_info_t *boot) {
    if(!g)return -1;
    if(g->hw_unsafe || g->gart.frozen || g->gart_active || g->tmr.reserved ||
       g->tmr_owner_verified || g->vram.available)
        return refuse(g,AMD_TMR_OWNER_BUSY);
    if(!boot || !boot->gpu_tmr.valid)return refuse(g,AMD_TMR_OWNER_NO_GRANT);
    const boot_gpu_tmr_t *t=&boot->gpu_tmr;
    if(!g->dev || !g->asic || g->asic->device!=AMD_DEVICE_LUCIENNE ||
       t->segment!=g->dev->segment || t->bus!=g->dev->bus ||
       t->devfn!=((g->dev->dev<<3)|g->dev->func))
        return refuse(g,AMD_TMR_OWNER_DEVICE);
    if(!g->gmc.valid || !g->vram.platform_exclusions_valid ||
       !g->vram.scanout_known || t->size!=AMD_PSP_TMR_BYTES ||
       ((t->offset|t->physical)&(AMD_PSP_TMR_BYTES-1)) ||
       !t->physical || t->offset>AMD_GFX9_MC_MASK ||
       t->offset>=g->vram.capacity || t->size>g->vram.capacity-t->offset ||
       t->offset>=g->gmc.fb_size || t->size>g->gmc.fb_size-t->offset ||
       g->gmc.fb_base>AMD_GFX9_MC_MASK-t->offset ||
       g->gmc.fb_offset>AMD_GFX9_MC_MASK-t->offset ||
       t->physical!=g->gmc.fb_offset+t->offset ||
       t->size-1>AMD_GFX9_MC_MASK-t->physical ||
       t->size-1>AMD_GFX9_MC_MASK-(g->gmc.fb_base+t->offset) ||
       ((g->gmc.fb_base+t->offset)&(AMD_PSP_TMR_BYTES-1)))
        return refuse(g,AMD_TMR_OWNER_LAYOUT);
    if(amd_vram_contains_observation(&g->vram,t->offset,t->size))
        return refuse(g,AMD_TMR_OWNER_EXCLUSION);
    if(!boot->ram_count || boot->ram_count>BOOT_RAM_MAX)
        return refuse(g,AMD_TMR_OWNER_RAM);
    for(unsigned i=0;i<boot->ram_count;i++){
        const ram_range_t *r=&boot->ram[i];
        if(!r->size || r->size>~(uint64_t)0-r->base ||
           (t->physical<r->base+r->size && r->base<t->physical+t->size))
            return refuse(g,AMD_TMR_OWNER_RAM);
    }
    /* Exactly the transferred 4 MiB only, not all unexplained VRAM. */
    if(amd_range_init(&g->vram.pool,t->offset,t->size)<0)
        return refuse(g,AMD_TMR_OWNER_LAYOUT);
    g->vram.available=1;g->vram.firmware_reserved=g->vram.capacity-t->size;
    g->tmr_owner_verified=1;g->tmr_owner_status=AMD_TMR_OWNER_VERIFIED;
    return 0;
}
