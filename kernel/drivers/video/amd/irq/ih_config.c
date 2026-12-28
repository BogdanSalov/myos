#include "ih_regs.h"

int amd_ih_config(uint64_t dma, uint64_t wb, uint32_t bytes,
                  uint32_t *control) {
    if(!control || !dma || !wb || (dma & 255U) || (wb & 3U) ||
       bytes < 64 || bytes > (1U<<18) || (bytes & (bytes-1)) ||
       dma >= (1ULL<<44) || bytes-1 > ((1ULL<<44)-1)-dma ||
       wb > (1ULL<<44)-4)
        return -1;
    unsigned order=0;
    for(uint32_t dwords=bytes/4; dwords>1; dwords>>=1) order++;
    /* GPA/bus space, coherent snoop, WB, overflow detection, MSI rearm.
     * Disabled until the ISR and PCI MSI route are installed. */
    *control=(order<<1)|0x100U|0x10000U|0x100000U|0x200000U|0x10000000U;
    return 0;
}

int amd_ih_producer(uint32_t raw, uint32_t bytes, uint32_t *offset) {
    if(!offset || !bytes || (bytes & (bytes-1)) ||
       (raw & AMD_IH_OVERFLOW) || (raw & ~(AMD_IH_WPTR_OFFSET|0xc0000U)))
        return -1;
    uint32_t p=raw & AMD_IH_WPTR_OFFSET;
    if(p>=bytes || (p&31U)) return -1;
    *offset=p;
    return 0;
}
