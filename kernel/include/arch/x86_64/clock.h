#ifndef CLOCK_H
#define CLOCK_H

#include <types.h>
#include <shared/object_info.h>

/*
 * Time keeping (kernel/arch/x86_64/clock.c)
 *
 * The clock source is a counter that every CPU reads the same way:
 *   - TSC (time stamp counter of the CPU): the fastest, if it is invariant (it
 *     doesn't change with the CPU frequency) and its frequency is known
 *   - HPET, otherwise the ACPI PM timer (3.58 MHz)
 * Kernel command line clocksource=tsc|hpet|pmtimer chooses one.
 * clock_ns() is monotonic (since clock_init: 0 before it), clock_realtime_ns() adds the date read
 * from the RTC at boot (seconds since 1970, UTC as the RTC keeps it)
 */
#define NSEC_PER_SEC    1000000000ULL
#define NSEC_PER_MSEC   1000000ULL
#define NSEC_PER_USEC   1000ULL

#define CLOCK_SRC_NONE      0       // before clock_init
#define CLOCK_SRC_PMTIMER   1
#define CLOCK_SRC_HPET      2
#define CLOCK_SRC_TSC       3

void clock_init();                  // after acpi_init and apic_init
uint64_t clock_ns();
uint32_t get_total_ticks();         // the same in ms (wraps after 49 days: compare differences)
uint64_t clock_realtime_ns();
uint64_t clock_resolution_ns();
int clock_source();
const char *clock_source_name();

// TSC
static inline uint64_t rdtsc() {
    uint32_t lo, hi;
    asm volatile("rdtsc" : "=a" (lo), "=d" (hi));
    return ((uint64_t) hi << 32) | lo;
}
uint64_t tsc_hz();                  // 0 if unknown
int tsc_invariant();
int tsc_deadline_supported();
uint64_t tsc_after_ns(uint64_t ns); // the TSC value ns nanoseconds from now

// Busy waits (also with the interrupts off, also before the scheduler runs:
// starting the other CPUs needs 10 ms and 200 us pauses)
void udelay(uint64_t us);
void ndelay(uint64_t ns);
void mdelay(uint64_t ms);

void clock_info(mx_timer_info_t *i);    // its part of MX_INFO_TIMER

// TSC of the other CPUs compared with the boot CPU's (kernel/arch/x86_64/smp.c starts them)
struct cpu;
void tsc_sync_prepare();            // boot CPU, before synchronizing APs
int tsc_sync_bsp(struct cpu *c);                 // boot CPU, while the AP runs tsc_sync_ap
void tsc_sync_ap(struct cpu *c);    // the AP, interrupts off
void clock_tsc_unsynced();          // not in step: clock_ns() leaves the TSC
int tsc_synchronized();
void tsc_sync_simulate(int64_t skew, int can_adjust);   // crashtest=tsc|tscfail (next AP)

#endif
