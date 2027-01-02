#include "sdma.h"
#include "amd_memory.h"

/* SDMA v4 GFX ring, VMID0, privileged kernel ring, little endian,
 * read-pointer writeback. RB_ENABLE stays clear. The address fields
 * are GPU virtual addresses, not the CPU DMA addresses. */
int amd_sdma_ring_config(uint64_t va,uint64_t wb,uint32_t bytes,uint64_t write_dw,
                         amd_sdma_ring_config_t *out) {
    if(!out)return -1;
    *out=(amd_sdma_ring_config_t){0};
    if(!va || !wb || (va&255U) || (wb&7U) || bytes<256 ||
       bytes>AMD_SDMA_QUEUE_RING || (bytes&(bytes-1)) ||
       va>AMD_GFX9_MC_MASK || bytes-1>AMD_GFX9_MC_MASK-va ||
       wb>AMD_GFX9_MC_MASK-7 || !write_dw || write_dw>=bytes/4 ||
       (write_dw&63U) || (wb<va+bytes && va<wb+8))return -1;
    unsigned order=0;
    for(uint32_t n=bytes/4;n>1;n>>=1)order++;
    uint64_t w=write_dw*4;
    *out=(amd_sdma_ring_config_t){.rb_control=(order<<1)|0x1000U|0x00800000U,
        .base_lo=(uint32_t)(va>>8),.base_hi=(uint32_t)(va>>40),
        .rptr_addr_lo=(uint32_t)wb,.rptr_addr_hi=(uint32_t)(wb>>32),
        .wptr_lo=(uint32_t)w,.wptr_hi=(uint32_t)(w>>32),.valid=1};
    return 0;
}
