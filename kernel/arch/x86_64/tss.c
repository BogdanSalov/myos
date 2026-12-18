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


#include <arch/x86_64/gdt.h>
#include <arch/x86_64/tss.h>
#include <arch/x86_64/idt.h>
#include <shared/string.h>
#include <arch/x86_64/percpu.h>
#include <mm/kstack.h>
#include <panic.h>

// Stack of the double fault handler (IST1) of the boot CPU: a kernel stack
// overflow can't use its own stack. The other CPUs get one when they start
static uint8_t df_stack0[16384] __attribute__((aligned(16)));

/**
 * The TSS of this CPU (df_stack: top of its double fault stack, NULL: the boot CPU's)
 */
void install_tss_cpu(void *df_stack) {
    cpu_t *c = this_cpu();
    tss_t *t = &c->tss;
    memset(t, 0, sizeof(tss_t));
    t->iomap = sizeof(tss_t);       // no I/O permission bitmap
    t->ist[0] = df_stack ? (uint64_t) df_stack : (uint64_t) df_stack0 + sizeof(df_stack0);
    // NMI (IST2) and machine check (IST3) on their own stacks too: they can come
    // right after a syscall instruction, in ring 0 but still on the user stack
    // (kernel/arch/x86_64/isr.asm syscall_entry switches it a few instructions later)
    for(int i = 0; i < 2; i++) {
        if(!c->ist_stacks[i])
            c->ist_stacks[i] = kstack_alloc();
        if(!c->ist_stacks[i])
            panic("CPU %d: no memory for the NMI/#MC stacks", c->id);
        t->ist[1 + i] = (uint64_t) c->ist_stacks[i] + KSTACK_PAGES * 4096ULL;
    }
    c->df_stack = (void *) t->ist[0];
    gdt_set_tss((uint64_t) t, sizeof(tss_t) - 1);
    asm volatile("ltr %0" : : "r" ((uint16_t) GDT_TSS));
}

void install_tss() {
    install_tss_cpu(NULL);
    idt_enable_ist();
}

/**
 * Kernel stack for interrupts and system calls coming from user mode (this CPU)
 */
void set_rsp0(uint64_t rsp) {
    cpu_t *c = this_cpu();
    c->tss.rsp0 = rsp;
    c->syscall_rsp = rsp;       // the same stack for the syscall instruction
}
