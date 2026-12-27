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


#include <drivers/random.h>
#include <arch/x86_64/hal.h>
#include <arch/x86_64/exception.h>
#include <arch/x86_64/apic.h>
#include <proc/signal.h>
#include <arch/x86_64/timer.h>
#include <arch/x86_64/clock.h>
#include <drivers/io.h>
#include <drivers/pit.h>
#include <proc/sched.h>
#include <shared/string.h>
#include <mm/uaccess.h>

// Entry stubs from kernel/arch/x86_64/isr.asm
extern uint64_t isr_stub_table[];

static struct idt_info idt[MAX_INTERRUPTS] __attribute__((aligned(16)));
static struct idt_ptr idtr;
static isr_handler_t handlers[MAX_INTERRUPTS];

#define IRQ_BASE    0x20


// The IST stacks exist once the boot CPU has its TSS (install_tss -> idt_enable_ist).
// Before that an IST gate would switch to a stack from no TSS (or the firmware's):
// a triple fault, i.e. an instant reboot, instead of a panic on the screen
static int ist_ready;

static uint8_t gate_ist(uint32_t i) {
    if(!ist_ready)
        return 0;
    return (i == 8) ? 1 : (i == 2) ? 2 : (i == 18) ? 3 : 0;
}

static void idt_set_gate(uint32_t i, uint64_t addr, uint16_t sel, uint8_t flags) {
    idt[i].base_low = addr & 0xFFFF;
    idt[i].base_mid = (addr >> 16) & 0xFFFF;
    idt[i].base_high = (addr >> 32) & 0xFFFFFFFF;
    idt[i].sel = sel;
    // Own stacks (TSS IST): #DF 1, NMI 2, #MC 3 (kernel/arch/x86_64/tss.c). NMI and #MC can come
    // right after a syscall instruction, before the entry has left the user stack
    idt[i].ist = gate_ist(i);
    idt[i].flags = flags;
    idt[i].reserved = 0;
}

void idt_init(uint16_t code) {
    memset(&idt, 0, sizeof(idt));
    memset(handlers, 0, sizeof(handlers));
    
    for(int i = 0; i < MAX_INTERRUPTS; i++)
        idt_set_gate(i, isr_stub_table[i], code, IDT_GATE_KERNEL);
    
    // CPU exceptions
    for(int i = 0; i < 32; i++)
        handlers[i] = &exception_handler;
    // Double fault on its own stack (IST1 in the TSS, see gate_ist): it comes when the
    // kernel stack overflows into its guard page and the CPU can't push the page fault frame
    
    idtr.limit = sizeof(idt) - 1;
    idtr.base = (uint64_t) &idt;
    idt_load();
}

/**
 * The boot CPU has its TSS: #DF, NMI and #MC on their own stacks from now on
 */
void idt_enable_ist() {
    ist_ready = 1;
    idt[2].ist = gate_ist(2);
    idt[8].ist = gate_ist(8);
    idt[18].ist = gate_ist(18);
}

// The same table on every CPU (the APs load it when they start)
void idt_load() {
    asm volatile("lidt %0" : : "m" (idtr));
}

// The scheduler runs on this CPU: sched_on and the CPU has its idle thread (APs
// started before the scheduler takes them only answer interrupts)
static inline int cpu_schedules() {
    return sched_on && this_cpu_read(sched_ready);
}

void install_ir(uint32_t i, uint16_t flags, uint16_t sel, isr_handler_t handler) {
    if(i >= MAX_INTERRUPTS)
        return;
    handlers[i] = handler;
    idt_set_gate(i, isr_stub_table[i], sel, (uint8_t) flags);
    // An ISA interrupt with the I/O APIC: route its pin now
    if(i >= IRQ_BASE && i < IRQ_BASE + 16)
        irq_enable_isa(i - IRQ_BASE);
}

int idt_has_handler(uint32_t vector) {
    return vector < MAX_INTERRUPTS && handlers[vector] != NULL;
}

/**
 * Called by kernel/arch/x86_64/isr.asm for every interrupt
 * Returns the stack pointer to restore (the scheduler may switch to another thread)
 */
uint64_t isr_dispatch(struct regs *r) {
    uint64_t rsp = (uint64_t) r;
    uint64_t vector = r->int_no;
    
    // A program may set AC (popf), and an interrupt gate keeps it: that would turn
    // SMAP off in here (iretq gives the flag back)
    if(vmm_smap_active())
        asm volatile("clac" ::: "memory");
    irq_count(vector);
    // Spurious interrupt of the local APIC: no end of interrupt
    if(vector == IRQ_SPURIOUS)
        return rsp;
    // When interrupts come (and where they found the CPU) feeds the entropy pool
    // (not system calls: a program chooses when it makes them)
    if(vector >= 32 && vector != IRQ_YIELD && vector != 0x72)
        add_interrupt_randomness(vector, r->rip);
    
    // Timer (local APIC or PIT): time slices, sleeps that end, the next event
    if(timer_is_tick(vector)) {
        timer_tick(r);
        irq_eoi(vector);
        if(cpu_schedules()) {
            rsp = schedule(rsp, 0);
        } else {
            // Before the scheduler: ticks on the boot CPU; an AP without work
            // only once a second (timer_set_next's longest sleep)
            timer_set_next(this_cpu_read(id) == 0 ? clock_ns() + TICK_NS : 0);
            return rsp;
        }
        // The thread that runs now goes back to its program: signals first
        proc_deliver_signals((struct regs *) rsp);
        return rsp;
    }
    
    // sched_yield(): the kernel gives the CPU away now
    if(vector == IRQ_YIELD) {
        if(cpu_schedules())
            rsp = schedule(rsp, 1);
        return rsp;
    }
    
    if(handlers[vector])
        handlers[vector](r);
    
    // Hardware interrupts: end of interrupt to the APIC or the 8259s
    if(irq_is_hardware(vector)) {
        irq_eoi(vector);
        // It may have woken a process while the CPU was idle: run it now
        // (no need to wait for a timer: an idle CPU may have none for a while)
        if(cpu_schedules() && (sched_cpu_idle() || sched_need_resched()))
            rsp = schedule(rsp, 0);
    }
    if(!this_cpu_read(sched_ready))
        return rsp;     // an AP outside the scheduler: no thread, no signals
    // Back to a program after an interrupt: a caught signal runs its handler
    // (the system calls do it themselves)
    if(vector != 0x72 && vector >= 32)
        proc_deliver_signals((struct regs *) rsp);
    return rsp;
}
