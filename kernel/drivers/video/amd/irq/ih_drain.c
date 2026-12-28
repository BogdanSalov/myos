#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* IH v4 records are 32 bytes, offsets in bytes. Overflow is handled by the
 * hardware-facing caller; never silently mask malformed pointer values. */
int amd_ih_drain(amd_ih_t *ih, uint32_t producer, unsigned budget,
                 void (*consume)(const amd_ih_vector_t *, void *), void *arg) {
    if(!ih || !ih->cpu || !consume || ih->bytes < 64 ||
       (ih->bytes & (ih->bytes-1)) || producer >= ih->bytes ||
       ih->read_offset >= ih->bytes || ((producer|ih->read_offset)&31U))
        return -1;
    unsigned count=0;
    dma_rmb();
    while(ih->read_offset!=producer && count<budget) {
        amd_ih_vector_t v;
        if(amd_ih_decode((const uint8_t*)ih->cpu+ih->read_offset,32,&v)<0)
            return -1;
        consume(&v,arg);
        ih->read_offset=(ih->read_offset+32)&(ih->bytes-1);
        count++;
    }
    return (int)count;
}
