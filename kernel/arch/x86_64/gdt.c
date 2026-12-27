/*
 * Global descriptor table of each CPU
 */

#include <arch/x86_64/gdt.h>
#include <shared/string.h>
#include <arch/x86_64/percpu.h>

/*
 * 64 bit GDT: in long mode base and limit of code/data segments are ignored,
 * what matters are the type, the privilege level and the L (64 bit) bit.
 */
static const uint64_t segments[] = {
    0,                          // 0x00 null
    0x00AF9A000000FFFFULL,      // 0x08 kernel code (64 bit, DPL 0)
    0x00CF92000000FFFFULL,      // 0x10 kernel data
    0x00AFFA000000FFFFULL,      // 0x18 user code (64 bit, DPL 3)
    0x00CFF2000000FFFFULL,      // 0x20 user data (DPL 3)
};

/* Every CPU uses the same selectors with its own GDT and TSS descriptor. */
void gdt_init() {
    cpu_t *cpu = this_cpu_raw();
    memcpy(cpu->gdt, segments, sizeof(segments));
    struct gdt_ptr gdtr = { sizeof(cpu->gdt) - 1, (uint64_t) cpu->gdt };
    // Loading GS below clears its base: keep the per-CPU pointer
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a" (lo), "=d" (hi) : "c" (0xC0000101));
    
    asm volatile("lgdt %0" : : "m" (gdtr));
    
    // Reload the data segments and CS (far return to the next instruction)
    asm volatile("mov %0, %%ds\n"
                 "mov %0, %%es\n"
                 "mov %0, %%fs\n"
                 "mov %0, %%gs\n"
                 "mov %0, %%ss\n"
                 "pushq %1\n"
                 "leaq 1f(%%rip), %%rax\n"
                 "pushq %%rax\n"
                 "lretq\n"
                 "1:\n"
                 : : "r" ((uint64_t) GDT_KERNEL_DATA), "i" (GDT_KERNEL_CODE) : "rax", "memory");
    asm volatile("wrmsr" : : "c" (0xC0000101), "a" (lo), "d" (hi));
}

/**
 * Writes the 16 bytes TSS descriptor
 */
void gdt_set_tss(uint64_t base, uint32_t limit) {
    uint64_t low = 0;
    low |= limit & 0xFFFF;
    low |= (base & 0xFFFFFF) << 16;
    low |= (uint64_t) 0x89 << 40;           // present, 64 bit TSS (available)
    low |= (uint64_t) ((limit >> 16) & 0xF) << 48;
    low |= ((base >> 24) & 0xFF) << 56;
    cpu_t *cpu = this_cpu_raw();
    cpu->gdt[5] = low;
    cpu->gdt[6] = base >> 32;
}
