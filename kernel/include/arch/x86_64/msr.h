#ifndef MSR_H
#define MSR_H

#include <types.h>

/*
 * Model specific registers, and the CPUID check for a hypervisor
 */
#define MSR_APIC_BASE       0x1B
#define MSR_PAT             0x277
#define MSR_EFER            0xC0000080
#define MSR_FS_BASE         0xC0000100      // the base of %fs: the thread pointer of programs (TLS)
#define MSR_GS_BASE         0xC0000101      // of %gs: cpu_t of this CPU

static inline uint64_t msr_read(uint32_t msr) {
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a" (lo), "=d" (hi) : "c" (msr));
    return ((uint64_t) hi << 32) | lo;
}

static inline void msr_write(uint32_t msr, uint64_t v) {
    asm volatile("wrmsr" : : "c" (msr), "a" ((uint32_t) v), "d" ((uint32_t) (v >> 32)));
}

// Running in a virtual machine: CPUID leaf 1, ECX bit 31 (set by every hypervisor)
static inline int cpu_hypervisor(void) {
    uint32_t a, b, c, d;
    asm volatile("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (1), "c" (0));
    return (c >> 31) & 1;
}

#endif
