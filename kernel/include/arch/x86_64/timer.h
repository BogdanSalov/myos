#ifndef TIMER_H
#define TIMER_H

#include <types.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/percpu.h>

/*
 * Event timers (kernel/arch/x86_64/timer.c): what interrupts the CPU for the scheduler.
 *
 * Every CPU has its own local APIC timer. It runs in one-shot mode: it is set
 * for the next event only (the end of the time slice of the running process, a
 * sleep or timeout that ends, an alarm), so an idle CPU is not woken 1000
 * times a second ("tickless"). With TSC-deadline the time is written as a TSC
 * value (one register, no conversion). Without a local APIC (noapic) the PIT
 * interrupts every millisecond.
 * Kernel command line timer=deadline|oneshot|periodic|pit chooses the mode.
 *
 * The NMI watchdog (HPET comparator, an NMI every second) stops the kernel
 * with a backtrace when a CPU stays with the interrupts off for 5 seconds
 * (nowatchdog: off).
 */

#define TICK_NS         1000000ULL      // periodic modes: 1000 Hz

#define TIMER_PIT       0
#define TIMER_PERIODIC  1
#define TIMER_ONESHOT   2
#define TIMER_DEADLINE  3

void timer_init();              // after clock_init: chooses and starts the event timer
void timer_init_ap();           // the local APIC timer of an AP (kernel/arch/x86_64/smp.c)
int timer_mode();
const char *timer_mode_name();
uint64_t timer_lapic_hz();
// Next interrupt at deadline (clock_ns time). 0: none (an idle CPU sleeps, at most 1 s)
void timer_set_next(uint64_t deadline);
// Called by isr_dispatch for the timer interrupt
void timer_tick(struct regs *r);
int timer_is_tick(uint64_t vector);

void watchdog_start();
void nmi_handler(struct regs *r);

struct info_buf;
void timer_info(struct info_buf *b);        // MX_INFO_TIMER
void interrupts_list(struct info_buf *b);   // MX_INFO_INTERRUPTS
void interrupt_counts_list(struct info_buf *b); // MX_INFO_INTERRUPT_COUNTS
void irq_count(uint64_t vector);
void irq_set_name(uint64_t vector, const char *name);

#endif
