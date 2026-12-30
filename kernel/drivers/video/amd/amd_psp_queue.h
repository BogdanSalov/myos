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
    int submitted; /* publication attempted, even if MMIO fails */
    int inflight, completed;
    uint32_t last_command, last_status;
} amd_psp_queue_t;
int amd_psp_encode_load(uint8_t *cmd, uint32_t size, uint64_t fw_va,
                         uint32_t fw_size, unsigned engine);
int amd_psp_encode_ip_fw(uint8_t *cmd,uint32_t size,uint64_t fw_va,
                         uint32_t fw_size,uint32_t type);
int amd_psp_encode_frame(uint8_t *frame, uint32_t size, uint64_t cmd_va,
                          uint64_t fence_va, uint32_t fence);
typedef struct {
    uint32_t status;
    uint64_t fw_addr;
    uint32_t tmr_size;
    uint64_t attestation_va;
} amd_psp_response_t;
int amd_psp_encode_tmr(uint8_t *cmd,uint32_t size,uint64_t va,uint64_t pa,uint32_t bytes);
int amd_psp_decode_response(const uint8_t *cmd,uint32_t size,amd_psp_response_t *out);
typedef struct {
    uint64_t offset, va, pa;
    uint32_t bytes;
    int reserved, setup_attempted, active;
} amd_tmr_t;
#define AMD_PSP_CMD_SETUP_TMR 5U
#define AMD_PSP_CMD_LOAD_IP_FW 6U
#define AMD_PSP_CMD_DESTROY_TMR 7U
int amd_psp_encode_destroy_tmr(uint8_t *cmd,uint32_t size);
#define AMD_PSP_CMD_QUERY_ATTESTATION 15U
int amd_psp_encode_query(uint8_t *cmd,uint32_t size);
int amd_psp_frame_slot(uint32_t wptr,uint32_t *offset,uint32_t *next);
#endif
