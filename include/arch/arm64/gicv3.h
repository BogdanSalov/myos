#ifndef ARCH_ARM64_GICV3_H
#define ARCH_ARM64_GICV3_H

#include <stdint.h>

/* QEMU virt, GICv3, single-CPU bootstrap mapping (MMU is disabled). */
#define ARM64_GICD_BASE 0x08000000UL
#define ARM64_GICR_BASE 0x080A0000UL

int arm64_gicv3_init(void);
void arm64_gicv3_handle_irq(void);
void arm64_gicv3_send_sgi(uint8_t intid);
uint64_t arm64_gicv3_test_count(void);

#endif
