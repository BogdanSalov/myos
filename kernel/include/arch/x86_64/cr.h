#ifndef CR_H
#define CR_H

#include <types.h>

/*
 * Control registers of the memory management and the TLB of this CPU
 */

// The address that caused the last page fault
static inline uint64_t read_cr2(void) {
    uint64_t v;
    asm volatile("mov %%cr2, %0" : "=r" (v));
    return v;
}

// The physical address of the PML4. Writing it (the same one too) flushes the TLB
static inline uint64_t read_cr3(void) {
    uint64_t v;
    asm volatile("mov %%cr3, %0" : "=r" (v));
    return v;
}

static inline void write_cr3(uint64_t pml4) {
    asm volatile("mov %0, %%cr3" : : "r" (pml4) : "memory");
}

static inline void tlb_flush_page(uint64_t virt) {
    asm volatile("invlpg (%0)" : : "r" (virt) : "memory");
}

#endif
