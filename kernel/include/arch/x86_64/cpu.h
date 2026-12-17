#ifndef ARCH_CPU_H
#define ARCH_CPU_H

#include <types.h>

/*
 * Architecture-independent CPU control primitives.
 *
 * Keep instruction selection and interrupt-state representation inside
 * arch/<architecture>. Shared kernel code must not issue HLT/WFI, STI/CLI,
 * or manipulate DAIF directly.
 */
void arch_cpu_halt(void);
void arch_irq_enable(void);
void arch_irq_disable(void);
uint64_t arch_irq_save(void);
void arch_irq_restore(uint64_t state);

/* Compatibility entry points used by older drivers and HAL code. */
void halt(void);
void enable_int(void);
void disable_int(void);

#endif
