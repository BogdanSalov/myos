#include "amd_hw.h"

/* MMHUB 1.0 register definitions, SOC15 segment 0, DWORD units. */
const amd_hub_regs_t amd_mmhub_v1 = {
    .name = "MMHUB", .base = 0x1a000, .context0 = 0x06c0,
    .pt_base0 = 0x072b, .pt_start0 = 0x074b, .pt_end0 = 0x076b,
    .agp_top = 0x082e, .agp_bot = 0x082f, .sys_low = 0x0831,
    .sys_high = 0x0832, .l1 = 0x0833, .l2 = 0x0680,
    .sem17 = 0x06e2, .req17 = 0x06f4, .ack17 = 0x0706, .range17 = 0x0729,
    .semaphore = 1,
};
