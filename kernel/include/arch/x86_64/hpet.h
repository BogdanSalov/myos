#ifndef HPET_H
#define HPET_H

#include <types.h>
#include <shared/object_info.h>

/*
 * HPET (High Precision Event Timer, kernel/arch/x86_64/hpet.c): a 64 bit (or 32 bit) counter
 * of at least 10 MHz shared by every CPU, and comparators that interrupt.
 * Used as the clock when the TSC can't be trusted, to calibrate the TSC and
 * the local APIC timers, and for the watchdog (an NMI every second)
 */
int hpet_init();                // 1 if there is one (from the ACPI HPET table)
int hpet_present();
uint64_t hpet_counter();        // the main counter (32 bit ones are extended to 64)
uint64_t hpet_period_fs();      // femtoseconds per count
uint64_t hpet_mask();           // counter width
// A comparator that sends an NMI every period_ms through the I/O APIC. 0 if not possible
int hpet_nmi_start(uint32_t period_ms);
void hpet_nmi_rearm();          // one-shot comparators: called by the NMI handler
void hpet_info(mx_timer_info_t *i);     // its part of MX_INFO_TIMER

#endif
