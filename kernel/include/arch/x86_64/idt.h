/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */


#ifndef IDT_H
#define IDT_H

#include <types.h>

#define MAX_INTERRUPTS 256

// Gate types (P = 1, 64 bit interrupt gate), DPL 0 or 3
#define IDT_GATE_KERNEL 0x8E
#define IDT_GATE_USER   0xEE

// 64 bit interrupt gate
struct idt_info {
    uint16_t base_low;
    uint16_t sel;
    uint8_t ist;
    uint8_t flags;
    uint16_t base_mid;
    uint32_t base_high;
    uint32_t reserved;
} __attribute__((__packed__));

struct idt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((__packed__));

/*
 * Registers saved on interrupt entry (kernel/arch/x86_64/isr.asm), lowest address first
 */
struct regs {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t int_no;    // vector number
    uint64_t error;     // error code (0 if the CPU doesn't push one)
    // pushed by the CPU, always (also without a privilege change) in 64 bit mode
    uint64_t rip, cs, rflags, rsp, ss;
};

typedef void (*isr_handler_t)(struct regs *r);

void idt_init(uint16_t code);
void idt_enable_ist();   // after the boot CPU's TSS (install_tss)
void idt_load();          // this CPU (APs: the table made by idt_init)
/**
 * Sets the C handler of an interrupt vector
 * flags: IDT_GATE_KERNEL, or IDT_GATE_USER for vectors user programs can call (int n)
 */
void install_ir(uint32_t i, uint16_t flags, uint16_t sel, isr_handler_t handler);
uint64_t isr_dispatch(struct regs *r);

int idt_has_handler(uint32_t vector);

#endif
