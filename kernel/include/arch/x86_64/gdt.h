/*
 * Segment selectors and the global descriptor table (kernel/arch/x86_64/gdt.c)
 */

#ifndef GDT_H
#define GDT_H

#include <types.h>

// Segment selectors
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_CODE   0x18    // used with RPL 3: 0x1B
#define GDT_USER_DATA   0x20    // used with RPL 3: 0x23
#define GDT_TSS         0x28    // 16-byte descriptor in this CPU's GDT

struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((__packed__));

void gdt_init();
void gdt_set_tss(uint64_t base, uint32_t limit);

#endif
