#ifndef AMD_SMU_H
#define AMD_SMU_H
#include <types.h>
#include "amd_hw.h"
/* Renoir/Lucienne MP1 segment zero uses the corrected IP_BASE table.
 * The legacy MP1_BASE__INST0_SEG0 macro is stale (0x16200). */
#define AMD_SMU_SEG 0x16000U
#define AMD_SMU_MSG 0x282U
#define AMD_SMU_PARAM 0x292U
#define AMD_SMU_RESP 0x29aU
typedef struct {
    uint32_t response, fw_version, if_version;
    uint32_t last_message, previous_message, previous_response;
    unsigned sent;
    int valid, fw_valid, if_valid, attempted, blocked;
    uint32_t gfx_mhz, fabric_mhz, min_gfx_mhz, max_gfx_mhz, gfxoff_status;
    int clocks_valid, forced_awake;
    enum amd_hw_status result;
} amd_smu_t;
#endif
