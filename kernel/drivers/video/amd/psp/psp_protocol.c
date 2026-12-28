#include "amd_psp_queue.h"
#include "amd_memory.h"

static void put32(uint8_t *p, uint32_t v) {
    for(unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (i * 8));
}
static int address(uint64_t va, uint64_t size, uint64_t align) {
    return va && size && !(va & (align - 1)) && va <= AMD_GFX9_MC_MASK &&
           size - 1 <= AMD_GFX9_MC_MASK - va;
}
/* PSP GPCOM wire format. No pointer casts or implicit struct padding. */
int amd_psp_encode_load(uint8_t *cmd, uint32_t size, uint64_t fw_va,
                         uint32_t fw_size, unsigned engine) {
    if(!cmd || size < AMD_PSP_CMD_BYTES || engine > 1 ||
       !address(fw_va, fw_size, AMD_GPU_PAGE) || (fw_size & 3U))
        return -1;
    for(unsigned i = 0; i < AMD_PSP_CMD_BYTES; i++) cmd[i] = 0;
    put32(cmd, AMD_PSP_CMD_BYTES);
    put32(cmd + 4, 1); /* buffer version */
    put32(cmd + 8, 6); /* LOAD_IP_FW */
    put32(cmd + 28, (uint32_t)fw_va);
    put32(cmd + 32, (uint32_t)(fw_va >> 32));
    put32(cmd + 36, fw_size);
    put32(cmd + 40, 9U + engine); /* SDMA0/1 */
    return 0;
}
int amd_psp_encode_frame(uint8_t *frame, uint32_t size, uint64_t cmd_va,
                          uint64_t fence_va, uint32_t fence) {
    if(!frame || size < AMD_PSP_FRAME_BYTES || !fence ||
       !address(cmd_va, AMD_PSP_CMD_BYTES, AMD_GPU_PAGE) ||
       !address(fence_va, 4, 4))
        return -1;
    for(unsigned i = 0; i < AMD_PSP_FRAME_BYTES; i++) frame[i] = 0;
    put32(frame, (uint32_t)cmd_va);
    put32(frame + 4, (uint32_t)(cmd_va >> 32));
    put32(frame + 8, AMD_PSP_CMD_BYTES);
    put32(frame + 12, (uint32_t)fence_va);
    put32(frame + 16, (uint32_t)(fence_va >> 32));
    put32(frame + 20, fence);
    /* VMID 0, ordinary kernel frame, all reserved bytes zero. */
    return 0;
}
