#ifndef AMD_PSP_QUEUE_H
#define AMD_PSP_QUEUE_H
#include <types.h>
#define AMD_PSP_RING_BYTES 4096U
#define AMD_PSP_CMD_BYTES 1024U
#define AMD_PSP_FRAME_BYTES 64U
#define AMD_PSP_RESPONSE_OFFSET 864U
#define AMD_PSP_TMR_BYTES (4U*1024U*1024U)
#define AMD_PSP_TMR_ALIGNMENT (1024U*1024U)
#define AMD_PSP_QUEUE_BYTES (3U * 4096U)
typedef struct {
    void *cpu;
    uint64_t dma, offset, fw_offset, fw_span;
    int ready;
    uint32_t sequence, next_wptr;
    int submitted; /* only set after hardware publication */
} amd_psp_queue_t;
int amd_psp_encode_load(uint8_t *cmd, uint32_t size, uint64_t fw_va,
                         uint32_t fw_size, unsigned engine);
int amd_psp_encode_frame(uint8_t *frame, uint32_t size, uint64_t cmd_va,
                          uint64_t fence_va, uint32_t fence);
typedef struct {
    uint32_t status;
    uint64_t fw_addr;
    uint32_t tmr_size;
} amd_psp_response_t;
int amd_psp_encode_tmr(uint8_t *cmd,uint32_t size,uint64_t va,uint64_t pa,uint32_t bytes);
int amd_psp_decode_response(const uint8_t *cmd,uint32_t size,amd_psp_response_t *out);
int amd_psp_frame_slot(uint32_t wptr,uint32_t *offset,uint32_t *next);
#endif
