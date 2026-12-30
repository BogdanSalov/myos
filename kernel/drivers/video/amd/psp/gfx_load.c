#include "amd_internal.h"

/* Ordered, single boot-thread PSP firmware upload. No register programming
 * of CP/RLC is implied by a successful authentication response. */
enum amd_hw_status amd_gfx_firmware_load(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || !g->gart_active || !g->gart.frozen ||
       !g->tmr_owner_verified || !g->tmr.active || !g->tmr.reserved ||
       !g->psp_hw.ring_active || !g->psp_queue.ready || !g->psp_queue.cpu ||
       g->psp_queue.inflight)return AMD_HW_UNAVAILABLE;
    amd_gfx_firmware_t *f=&g->gfx_firmware;
    if(!f->ready || f->attempted || !f->count || f->count>AMD_GFX_FW_COMPONENTS)return AMD_HW_UNAVAILABLE;
    for(unsigned i=0;i<f->count;i++){
        amd_gfx_fw_component_t *c=&f->item[i];uint64_t va;
        if(amd_bo_gpu_address(g,&c->bo,0,c->bytes,&va)<0 || va!=c->gpu_va ||
           c->bo.writable || c->loaded)return AMD_HW_UNAVAILABLE;
    }
    uint64_t total=g->sdma_fw_loaded?g->psp.size:0;
    for(unsigned i=0;i<f->count;i++){
        total+=f->item[i].bytes;
        if(total>g->tmr.bytes)return AMD_HW_UNAVAILABLE;
    }
    f->attempted=1;
    for(unsigned i=0;i<f->count;i++){
        amd_gfx_fw_component_t *c=&f->item[i];
        if(amd_psp_encode_ip_fw((uint8_t*)g->psp_queue.cpu+4096,AMD_PSP_CMD_BYTES,
                              c->gpu_va,c->bytes,c->type)<0)return AMD_HW_UNAVAILABLE;
        f->pending=i+1;
        enum amd_hw_status r=amd_psp_submit(g,AMD_PSP_CMD_LOAD_IP_FW);
        f->pending=0;
        if(r!=AMD_HW_READY)return r;
        uint64_t addr=g->psp_response.fw_addr;
        if(addr<g->tmr.va || addr-g->tmr.va>=g->tmr.bytes ||
           c->bytes>g->tmr.bytes-(addr-g->tmr.va)){
            amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
        }
        for(unsigned j=0;j<i;j++){
            const amd_gfx_fw_component_t *prev=&f->item[j];
            if(prev->loaded && addr<prev->tmr_va+prev->bytes && prev->tmr_va<addr+c->bytes){
                amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
            }
        }
        if(g->sdma_fw_loaded && addr<g->sdma_fw_tmr_va+g->psp.size &&
           g->sdma_fw_tmr_va<addr+c->bytes){amd_quarantine(g);return AMD_HW_RESTORE_FAILED;}
        c->tmr_va=addr;c->loaded=1;f->loaded++;
    }
    return AMD_HW_READY;
}
