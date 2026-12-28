#include "amd_hw.h"

/* GC 9.0 register definitions, SOC15 segment 0, DWORD units. */
const amd_hub_regs_t amd_gfxhub_v1 = {
    .name = "GFXHUB", .base = 0x2000, .context0 = 0x0880,
    .pt_base0 = 0x08eb, .pt_start0 = 0x090b, .pt_end0 = 0x092b,
    .agp_top = 0x0982, .agp_bot = 0x0983, .sys_low = 0x0985,
    .sys_high = 0x0986, .l1 = 0x0987, .l2 = 0x0840,
    .sem17 = 0x08a2, .req17 = 0x08b4, .ack17 = 0x08c6, .range17 = 0x08e9,
};
