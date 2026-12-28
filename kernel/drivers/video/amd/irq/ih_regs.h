#ifndef AMD_IH_REGS_H
#define AMD_IH_REGS_H
#include <types.h>
#define AMD_IH_SEG 0x10a0U
#define AMD_IH_CONTROL 0x80U
#define AMD_IH_BASE_LO 0x81U
#define AMD_IH_BASE_HI 0x82U
#define AMD_IH_RPTR 0x83U
#define AMD_IH_WPTR 0x84U
#define AMD_IH_WB_HI 0x85U
#define AMD_IH_WB_LO 0x86U
#define AMD_IH_DOORBELL 0x87U
#define AMD_IH_RING1 0x88U
#define AMD_IH_RING2 0x90U
#define AMD_IH_STATUS 0xc2U
#define AMD_IH_CHICKEN 0x18cU
#define AMD_IH_ENABLE 1U
#define AMD_IH_INTR 0x20000U
#define AMD_IH_OVERFLOW 1U
#define AMD_IH_WPTR_OFFSET 0x3fffcU
#define AMD_IH_IDLE_MASK 0x47U
#define AMD_IH_GPA 0x10U
#define AMD_IH_DOORBELL_ENABLE 0x10000000U
#define AMD_IH_NBIO_CNTL 0xf1U
#define AMD_IH_NBIO_DUMMY 0xf2U

/* Wire values, not a promise that a particular DMA mapping is reachable. */
int amd_ih_config(uint64_t dma, uint64_t wb, uint32_t bytes,
                  uint32_t *control);
int amd_ih_producer(uint32_t raw, uint32_t bytes, uint32_t *offset);
#endif
