#include <arch/cpu.h>

/*
 * AArch64 CPU primitives. These are compiled when the ARM64 kernel backend
 * is enabled; the current ARM64 target still links only the bring-up stub.
 */
void arch_cpu_halt(void) {
    __asm__ volatile("wfi" ::: "memory");
}

void arch_irq_enable(void) {
    __asm__ volatile("msr daifclr, #2" ::: "memory");
}

void arch_irq_disable(void) {
    __asm__ volatile("msr daifset, #2" ::: "memory");
}

uint64_t arch_irq_save(void) {
    uint64_t daif;
    __asm__ volatile("mrs %0, daif; msr daifset, #2"
                     : "=r"(daif) : : "memory");
    return daif;
}

void arch_irq_restore(uint64_t state) {
    if(state & (1ULL << 7))
        arch_irq_disable();
    else
        arch_irq_enable();
}

void halt(void) { arch_cpu_halt(); }
void enable_int(void) { arch_irq_enable(); }
void disable_int(void) { arch_irq_disable(); }
