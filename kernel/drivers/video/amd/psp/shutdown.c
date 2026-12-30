#include "amd_internal.h"

/* Reverse the successful boot transaction, retaining resources on any
 * uncertain acknowledgement. Only the no-firmware path is supported. */
enum amd_hw_status amd_psp_shutdown(amd_gpu_t *g){
    if(!g || g->hw_unsafe || !g->psp_hw.ring_active ||
       g->gfx_firmware.attempted || g->sdma_fw_loaded || g->sdma_test.attempted ||
       g->client_vm.ctx || g->mec_queue.attempted || g->ih_hw.start_attempted)
        return AMD_HW_BUSY;
    enum amd_hw_status s;
    if(g->tmr.active){
        s=amd_tmr_destroy(g);
        if(s!=AMD_HW_READY)return s;
    }
    s=amd_psp_ring_stop(g);
    if(s!=AMD_HW_READY)return s;
    s=amd_gart_deactivate(g);
    if(s!=AMD_HW_READY){amd_quarantine(g);return AMD_HW_RESTORE_FAILED;}
    amd_release_resources(g);
    if(g->hw_unsafe || g->prepare_state)return AMD_HW_RESTORE_FAILED;
    /* The local grant is returned only after all mappings are gone. */
    g->vram.pool=(amd_range_pool_t){0};g->vram.available=0;
    g->vram.firmware_reserved=g->vram.capacity;
    g->tmr_owner_verified=0;g->tmr_owner_status=AMD_TMR_OWNER_UNCHECKED;
    return AMD_HW_READY;
}
