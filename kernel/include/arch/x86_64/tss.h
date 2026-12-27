/*
 * Task state segment (kernel/arch/x86_64/tss.c)
 */

#ifndef TSS_H
#define TSS_H

#include <types.h>

// 64 bit Task State Segment: only the stack pointers are used
typedef struct tss {
    uint32_t reserved0;
    uint64_t rsp0;          // kernel stack used when an interrupt comes from user mode
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap;
} __attribute__((__packed__)) tss_t;

void install_tss();
void install_tss_cpu(void *df_stack);
void set_rsp0(uint64_t rsp);

#endif
