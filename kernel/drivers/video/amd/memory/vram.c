#include "amd_memory.h"

/* A posted GPU may have scanout, VBIOS, PSP and stolen UMA allocations.
 * No allocation is legal until all reserved ranges have been established.
 * In this stage the entire reported VRAM is therefore unavailable. */
void amd_vram_init(amd_vram_t *vram, uint64_t capacity) {
    *vram = (amd_vram_t) { .capacity = capacity, .firmware_reserved = capacity };
}
