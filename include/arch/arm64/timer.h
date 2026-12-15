#ifndef ARCH_ARM64_TIMER_H
#define ARCH_ARM64_TIMER_H

#include <stdint.h>

/* ARM Generic Physical Timer at EL1. */
int arm64_timer_init(uint32_t frequency_hz);
void arm64_timer_handle_irq(void);
uint64_t arm64_timer_frequency(void);
uint64_t arm64_timer_ticks(void);
uint64_t arm64_timer_uptime_ns(void);

#endif
