#include "amd_internal.h"
#include <drivers/dma_mem.h>

/* IH v4 vectors are 8 little-endian DWORDs. Ring is never armed here. */
int amd_ih_decode(const uint8_t *bytes, uint32_t len, amd_ih_vector_t *out) {
    if(!bytes || !out || len < 32)
        return -1;
    uint32_t a = amd_le32(bytes), b = amd_le32(bytes + 4),
             c = amd_le32(bytes + 8), d = amd_le32(bytes + 12);
    *out = (amd_ih_vector_t) { .client = a & 255U, .source = (a >> 8) & 255U,
        .ring = (a >> 16) & 255U, .vmid = (a >> 24) & 15U, .vmid_src = a >> 31,
        .timestamp = b | ((uint64_t) (c & 0xffffU) << 32),
        .timestamp_src = c >> 31, .pasid = d & 0xffffU, .node = (d >> 16) & 255U };
    for(unsigned i = 0; i < 4; i++)
        out->data[i] = amd_le32(bytes + 16 + i * 4);
    return 0;
}

int amd_ih_init(amd_ih_t *ih) {
    if(!ih || ih->cpu)
        return -1;
    uint64_t dma;
    void *cpu = amd_dma_alloc(&ih->allocator,AMD_IH_BYTES + 8U, AMD_GFX9_DMA_MASK, &dma);
    if(!cpu)
        return -1;
    *ih = (amd_ih_t) { .allocator = ih->allocator, .cpu = cpu, .dma = dma, .bytes = AMD_IH_BYTES,
        .wptr_dma = dma + AMD_IH_BYTES, .rptr_dma = dma + AMD_IH_BYTES + 4,
        .wptr_cpu = (volatile uint32_t *) ((uint8_t *) cpu + AMD_IH_BYTES),
        .rptr_cpu = (volatile uint32_t *) ((uint8_t *) cpu + AMD_IH_BYTES + 4) };
    return 0;
}

void amd_ih_fini(amd_ih_t *ih) {
    if(!ih)
        return;
    if(ih->cpu && amd_dma_free(&ih->allocator,ih->cpu,ih->bytes+8U,ih->dma)<0)return;
    *ih = (amd_ih_t) {0};
}
