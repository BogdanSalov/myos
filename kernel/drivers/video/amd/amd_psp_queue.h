#ifndef AMD_PSP_QUEUE_H
#define AMD_PSP_QUEUE_H
#include <types.h>
#define AMD_PSP_RING_BYTES 4096U
#define AMD_PSP_CMD_BYTES 1024U
#define AMD_PSP_FRAME_BYTES 64U
#define AMD_PSP_QUEUE_BYTES (3U * 4096U)
typedef struct {
    void *cpu;
    uint64_t dma, offset, fw_offset, fw_span;
    int ready;
} amd_psp_queue_t;
int amd_psp_encode_load(uint8_t *cmd, uint32_t size, uint64_t fw_va,
                         uint32_t fw_size, unsigned engine);
int amd_psp_encode_frame(uint8_t *frame, uint32_t size, uint64_t cmd_va,
                          uint64_t fence_va, uint32_t fence);
#endif
