#include <arch/x86_64/cpu.h>

void arch_cpu_halt(void) {
    __asm__ volatile("hlt" ::: "memory");
}

void arch_irq_enable(void) {
    __asm__ volatile("sti" ::: "memory");
}

void arch_irq_disable(void) {
    __asm__ volatile("cli" ::: "memory");
}

uint64_t arch_irq_save(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

void arch_irq_restore(uint64_t state) {
    if(state & (1ULL << 9))
        arch_irq_enable();
    else
        arch_irq_disable();
}

void halt(void) { arch_cpu_halt(); }
void enable_int(void) { arch_irq_enable(); }
void disable_int(void) { arch_irq_disable(); }
