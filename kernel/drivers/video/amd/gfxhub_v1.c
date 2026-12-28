#include "amd_hw.h"

/* GC 9.0 register definitions, SOC15 segment 0, DWORD units. */
const amd_hub_regs_t amd_gfxhub_v1 = {
    .name = "GFXHUB", .base = 0x2000, .context0 = 0x0880,
    .pt_base0 = 0x08eb, .pt_start0 = 0x090b, .pt_end0 = 0x092b,
    .sem17 = 0x08a2, .req17 = 0x08b4, .ack17 = 0x08c6, .range17 = 0x08e9,
};
