#include "amd_internal.h"

/* Reserve only from a verified, initialized VRAM free pool. The pool uses
 * offsets from the GMC framebuffer base. Native or explicit-grant policy
 * has reserved exactly one candidate; PSP acceptance is separate. */
int amd_tmr_reserve(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || g->gart.frozen || g->tmr.reserved ||
       !g->tmr_owner_verified || !g->vram.available || !g->gmc.valid || !g->vram.capacity)
        return -1;
    uint64_t off;
    if(amd_vram_alloc(&g->vram,AMD_PSP_TMR_BYTES,AMD_PSP_TMR_BYTES,&off)<0)
        return -1;
    if(off>AMD_GFX9_MC_MASK || off>=g->vram.capacity || AMD_PSP_TMR_BYTES>g->vram.capacity-off ||
       off>=g->gmc.fb_size || AMD_PSP_TMR_BYTES>g->gmc.fb_size-off ||
       g->gmc.fb_base>AMD_GFX9_MC_MASK-off || g->gmc.fb_offset>AMD_GFX9_MC_MASK-off)
        goto fail;
    uint64_t va=g->gmc.fb_base+off,pa=g->gmc.fb_offset+off;
    if((va|pa)&(AMD_PSP_TMR_BYTES-1) ||
       AMD_PSP_TMR_BYTES-1>AMD_GFX9_MC_MASK-va ||
       AMD_PSP_TMR_BYTES-1>AMD_GFX9_MC_MASK-pa)goto fail;
    g->tmr=(amd_tmr_t){.offset=off,.va=va,.pa=pa,.bytes=AMD_PSP_TMR_BYTES,.reserved=1};
    return 0;
fail:
    amd_vram_free(&g->vram,off,AMD_PSP_TMR_BYTES);
    return -1;
}
void amd_tmr_release(amd_gpu_t *g) {
    if(!g || !g->tmr.reserved || g->tmr.setup_attempted || g->hw_unsafe || g->gart.frozen)
        return;
    if(amd_vram_free(&g->vram,g->tmr.offset,g->tmr.bytes)<0){
        amd_quarantine(g);return;
    }
    g->tmr=(amd_tmr_t){0};
}
enum amd_hw_status amd_tmr_setup(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || !g->tmr.reserved || g->tmr.setup_attempted ||
       !g->psp_hw.ring_active || !g->psp_queue.cpu || g->psp_queue.inflight ||
       !g->tmr_owner_verified)return AMD_HW_UNAVAILABLE;
    amd_tmr_t *t=&g->tmr;
    /* A returned firmware attestation address is not ownership evidence.
     * Never configure a TMR that would cover that database's first page. */
    uint64_t db=g->psp_queue.completed &&
        g->psp_queue.last_command==AMD_PSP_CMD_QUERY_ATTESTATION && !g->psp_queue.last_status ?
        g->psp_response.attestation_va:0;
    if(db && db>=t->va && db-t->va<t->bytes)return AMD_HW_BUSY;
    if(amd_psp_encode_tmr((uint8_t*)g->psp_queue.cpu+4096,AMD_PSP_CMD_BYTES,
                          t->va,t->pa,t->bytes)<0)return AMD_HW_UNAVAILABLE;
    uint32_t before=g->psp_queue.sequence;
    t->setup_attempted=1;
    enum amd_hw_status s=amd_psp_submit(g,AMD_PSP_CMD_SETUP_TMR);
    if(s==AMD_HW_READY)t->active=1;
    else if(g->psp_queue.sequence==before && !g->hw_unsafe)
        t->setup_attempted=0; /* no SETUP_TMR publication */
    return s;
}
enum amd_hw_status amd_psp_load_sdma(amd_gpu_t *g) {
    if(!g || g->hw_unsafe || !g->tmr.active || !g->psp.cpu || !g->psp_queue.cpu ||
       g->psp_queue.inflight || g->sdma_fw_loaded || g->sdma_fw_state!=AMD_FW_VALID ||
       !g->psp_queue.fw_offset || g->psp_queue.fw_span<g->psp.size)
        return AMD_HW_UNAVAILABLE;
    uint64_t va=g->gart_plan.start+g->psp_queue.fw_offset;
    if(amd_psp_encode_load((uint8_t*)g->psp_queue.cpu+4096,AMD_PSP_CMD_BYTES,
                            va,g->psp.size,0)<0)return AMD_HW_UNAVAILABLE;
    enum amd_hw_status s=amd_psp_submit(g,AMD_PSP_CMD_LOAD_IP_FW);
    if(s==AMD_HW_READY){
        /* Firmware reports placement inside the owned TMR; reject anything else. */
        uint64_t addr=g->psp_response.fw_addr;
        if(addr<g->tmr.va || addr-g->tmr.va>=g->tmr.bytes ||
           g->psp.size>g->tmr.bytes-(addr-g->tmr.va)){
            amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
        }
        for(unsigned i=0;i<g->gfx_firmware.count;i++){
            const amd_gfx_fw_component_t *c=&g->gfx_firmware.item[i];
            if(c->loaded && addr<c->tmr_va+c->bytes && c->tmr_va<addr+g->psp.size){
                amd_quarantine(g);return AMD_HW_RESTORE_FAILED;
            }
        }
        g->sdma_fw_tmr_va=addr;g->sdma_fw_loaded=1;
    }
    return s;
}

/* TMR with authenticated firmware cannot yet be torn down: the engine
 * reset/firmware eviction path must prove that no consumer remains. */
enum amd_hw_status amd_tmr_destroy(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->tmr.active || !g->tmr.reserved ||
       !g->psp_queue.cpu || !g->psp_hw.ring_active || g->psp_queue.inflight ||
       g->gfx_firmware.attempted || g->sdma_fw_loaded || g->sdma_test.attempted ||
       g->mec_queue.attempted || g->client_vm.ctx)return AMD_HW_BUSY;
    if(amd_psp_encode_destroy_tmr((uint8_t*)g->psp_queue.cpu+4096,AMD_PSP_CMD_BYTES)<0)
        return AMD_HW_UNAVAILABLE;
    enum amd_hw_status s=amd_psp_submit(g,AMD_PSP_CMD_DESTROY_TMR);
    if(s==AMD_HW_READY){g->tmr.active=0;g->tmr.setup_attempted=0;}
    return s;
}
