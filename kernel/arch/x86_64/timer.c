/*
 * Event timers, per-CPU data, NMI watchdog (kernel/include/arch/x86_64/timer.h)
 */

#include <arch/x86_64/timer.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/hpet.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/gdt.h>
#include <drivers/pit.h>
#include <proc/info.h>
#include <proc/mutex.h>
#include <proc/sched.h>
#include <boot_info.h>
#include <shared/string.h>
#include <panic.h>
#include <kmsg.h>

#define LVT_MASKED      (1 << 16)
#define LVT_PERIODIC    (1 << 17)
#define LVT_DEADLINE    (2 << 17)
#define MSR_TSC_DEADLINE 0x6E0
#define MAX_SLEEP_NS    NSEC_PER_SEC     // narrow clock counters are read at least every second
#define WATCHDOG_SECONDS 5

static int mode = TIMER_PIT;
static uint64_t lapic_hz = 0;       // local APIC timer counts per second (divide by 1)
static int ipi_test_ok = 0;
extern volatile int panic_cpu;
static int watchdog_on = 0;
static uint64_t nmis = 0;

// Interrupt counts per vector (/proc/interrupts)
static const char *vector_name[MAX_INTERRUPTS];

int timer_mode() {
    return mode;
}

const char *timer_mode_name() {
    static const char *names[] = {"PIT (1000 Hz)", "local APIC, periodic (1000 Hz)", "local APIC, one-shot",
                                  "local APIC, TSC-deadline"};
    return names[mode];
}

uint64_t timer_lapic_hz() {
    return lapic_hz;
}

int timer_is_tick(uint64_t vector) {
    return (mode == TIMER_PIT) ? vector == IRQ_VECTOR_BASE : vector == IRQ_LOCAL_TIMER;
}

void irq_count(uint64_t vector) {
    // Interrupts are off: this CPU's counters (no atomics needed)
    cpu_t *c = this_cpu_raw();
    if(vector < MAX_INTERRUPTS)
        c->vec_irqs[vector]++;
    if(vector >= 32)
        c->irqs++;      // not the NMIs: the watchdog compares this count
}

void irq_set_name(uint64_t vector, const char *name) {
    if(vector < MAX_INTERRUPTS)
        vector_name[vector] = name;
}

void timer_set_next(uint64_t deadline) {
    cpu_t *c = this_cpu();
    if(mode == TIMER_PIT || mode == TIMER_PERIODIC)
        return;
    uint64_t now = clock_ns();
    if(deadline == 0 || deadline > now + MAX_SLEEP_NS)
        deadline = now + MAX_SLEEP_NS;
    c->next_event = deadline;
    uint64_t delta = (deadline > now) ? deadline - now : 0;
    if(delta < 2000)
        delta = 2000;      // already due: 2 us from now
    if(mode == TIMER_DEADLINE) {
        uint64_t tsc = tsc_after_ns(delta);
        asm volatile("wrmsr" : : "c" (MSR_TSC_DEADLINE), "a" ((uint32_t) tsc), "d" ((uint32_t) (tsc >> 32)));
    } else {
        // delta <= 1 s: delta * lapic_hz fits in 64 bits up to 18 GHz
        uint64_t count = delta * lapic_hz / NSEC_PER_SEC;
        if(count == 0)
            count = 1;
        if(count > 0xFFFFFFFFULL)
            count = 0xFFFFFFFFULL;
        lapic_write(LAPIC_TIMER_INIT, (uint32_t) count);
    }
}

void timer_tick(struct regs *r) {
    (void) r;
    cpu_t *c = this_cpu();
    c->timer_irqs++;
    c->next_event = 0;
    if(mode == TIMER_PIT)
        pit_tick();
}

/**
 * Local APIC timer counts in 20 ms of the clock
 */
static uint64_t calibrate_lapic() {
    lapic_write(LAPIC_TIMER_DIV, 0xB);                  // divide by 1
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED | IRQ_LOCAL_TIMER);
    uint64_t flags = irq_save();
    lapic_write(LAPIC_TIMER_INIT, 0xFFFFFFFF);
    uint64_t t0 = clock_ns();
    while(clock_ns() - t0 < 20 * NSEC_PER_MSEC)
        asm volatile("pause");
    uint32_t cur = lapic_read(LAPIC_TIMER_CUR);
    uint64_t t1 = clock_ns();
    irq_restore(flags);
    lapic_write(LAPIC_TIMER_INIT, 0);
    return (0xFFFFFFFFULL - cur) * NSEC_PER_SEC / (t1 - t0);     // < 2^64: count < 2^32
}

static void ipi_test_irq(struct regs *r) {
    (void) r;
    this_cpu()->ipis++;
    ipi_test_ok = 1;
}

static void resched_irq(struct regs *r) {
    (void) r;
    this_cpu()->ipis++;     // isr_dispatch runs the scheduler on the way out
}

static void timer_dummy(struct regs *r) {
    (void) r;
}

void timer_init() {
    cpu_t *c = this_cpu();
    if(apic_enabled())
        smp_detect_cpus();
    c->last_account = clock_ns();
    irq_set_name(IRQ_VECTOR_BASE, "timer (PIT)");
    irq_set_name(IRQ_LOCAL_TIMER, "timer (local APIC)");
    irq_set_name(IRQ_YIELD, "scheduler (yield)");
    irq_set_name(IRQ_IPI_RESCHED, "IPI: reschedule");
    irq_set_name(IRQ_IPI_TEST, "IPI: test");
    irq_set_name(IRQ_IPI_TLB, "IPI: TLB shootdown");
    irq_set_name(2, "NMI");
    // The yield interrupt: a software int from the kernel (isr_dispatch handles it)
    install_ir(IRQ_YIELD, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &timer_dummy);
    install_ir(IRQ_LOCAL_TIMER, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &timer_dummy);
    install_ir(IRQ_IPI_RESCHED, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &resched_irq);
    install_ir(IRQ_IPI_TEST, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &ipi_test_irq);
    install_ir(2, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &nmi_handler);

    char want[12] = "";
    cmdline_get("timer", want, sizeof(want));
    if(!apic_enabled() || clock_source() == CLOCK_SRC_PIT || strcmp(want, "pit") == 0) {
        mode = TIMER_PIT;
        printk("Timer: PIT, 1000 Hz%s\n", apic_enabled() ? "" : " (no local APIC)");
        return;
    }

    // IPI to itself: the local APIC sends and receives
    lapic_send_self_ipi(IRQ_IPI_TEST);
    for(int i = 0; i < 1000 && !ipi_test_ok; i++)
        udelay(10);

    lapic_hz = calibrate_lapic();
    if(lapic_hz < 1000000) {
        printk(KERN_WARNING "Timer: local APIC timer not usable (%lu Hz), PIT kept\n", (unsigned long) lapic_hz);
        mode = TIMER_PIT;
        return;
    }
    if(strcmp(want, "periodic") == 0)
        mode = TIMER_PERIODIC;
    else if(strcmp(want, "oneshot") == 0 || !tsc_deadline_supported())
        mode = TIMER_ONESHOT;
    else
        mode = TIMER_DEADLINE;

    // The PIT stops interrupting (one-shot mode, never reloaded: its output stays
    // still, so its pin can serve the HPET), the local APIC timer takes over
    uint64_t flags = irq_save();
    irq_disable_isa(0);
    pit_send_command(0x30);         // channel 0, low and high byte, mode 0
    pit_send_data(0xFF, PIT_COUNTER_0);
    pit_send_data(0xFF, PIT_COUNTER_0);
    if(mode == TIMER_PERIODIC) {
        lapic_write(LAPIC_TIMER_DIV, 0xB);
        lapic_write(LAPIC_LVT_TIMER, LVT_PERIODIC | IRQ_LOCAL_TIMER);
        lapic_write(LAPIC_TIMER_INIT, (uint32_t) (lapic_hz / 1000));
    } else if(mode == TIMER_DEADLINE) {
        lapic_write(LAPIC_LVT_TIMER, LVT_DEADLINE | IRQ_LOCAL_TIMER);
        asm volatile("mfence" : : : "memory");
        timer_set_next(clock_ns() + TICK_NS);
    } else {
        lapic_write(LAPIC_TIMER_DIV, 0xB);
        lapic_write(LAPIC_LVT_TIMER, IRQ_LOCAL_TIMER);
        timer_set_next(clock_ns() + TICK_NS);
    }
    irq_restore(flags);
    printk("Timer: %s, local APIC timer %lu MHz, IPI self test %s\n", timer_mode_name(),
           (unsigned long) (lapic_hz / 1000000), ipi_test_ok ? "ok" : "FAILED");
}

/**
 * The local APIC timer of an AP (on the AP, interrupts off): the mode of the
 * boot CPU (one frequency for all: the APIC bus/crystal clock), first event in
 * a second. With the PIT as the timer the APs get none
 */
void timer_init_ap() {
    this_cpu()->last_account = clock_ns();
    if(!apic_enabled() || mode == TIMER_PIT) {
        lapic_write(LAPIC_LVT_TIMER, LVT_MASKED | IRQ_LOCAL_TIMER);
        return;
    }
    if(mode == TIMER_PERIODIC) {
        lapic_write(LAPIC_TIMER_DIV, 0xB);
        lapic_write(LAPIC_LVT_TIMER, LVT_PERIODIC | IRQ_LOCAL_TIMER);
        lapic_write(LAPIC_TIMER_INIT, (uint32_t) (lapic_hz / 1000));
    } else if(mode == TIMER_DEADLINE) {
        lapic_write(LAPIC_LVT_TIMER, LVT_DEADLINE | IRQ_LOCAL_TIMER);
        asm volatile("mfence" : : : "memory");
        timer_set_next(0);
    } else {
        lapic_write(LAPIC_TIMER_DIV, 0xB);
        lapic_write(LAPIC_LVT_TIMER, IRQ_LOCAL_TIMER);
        timer_set_next(0);
    }
}

/* ------------------------------------------------------------------------- */
/* Watchdog                                                                  */
/* ------------------------------------------------------------------------- */

void watchdog_start() {
    char flag[4];
    if(cmdline_get("nowatchdog", flag, sizeof(flag)))
        return;
    if(hpet_nmi_start(1000)) {
        watchdog_on = 1;
        printk("Watchdog: NMI every second (HPET), a CPU stuck for %d s stops the kernel\n", WATCHDOG_SECONDS);
    } else {
        printk("Watchdog: off (no HPET comparator for the NMI)\n");
    }
}

/**
 * NMI: the watchdog checks that the CPU handled interrupts since the last one.
 * No interrupt and the interrupts off for WATCHDOG_SECONDS: it is stuck
 */
void nmi_handler(struct regs *r) {
    // Another CPU panicked: this one stops
    if(panic_cpu >= 0) {
        if(panic_cpu != this_cpu_safe()->id) {
            while(1)
                asm volatile("cli; hlt");
        }
        return;     // the panicking CPU halted on purpose: not a lockup
    }
    nmis++;
    if(!watchdog_on) {
        printk(KERN_WARNING "NMI at 0x%lx (not from the watchdog)\n", r->rip);
        return;
    }
    hpet_nmi_rearm();
    cpu_t *c = this_cpu_safe();     // GS may still be the program's
    if(c->irqs == c->wd_last_irqs && !(r->rflags & (1 << 9))) {
        if(++c->wd_stuck >= WATCHDOG_SECONDS) {
            watchdog_on = 0;
            process_t *p = c->current ? thread_proc(c->current) : NULL;
            panic_at(r->rip, r->rbp, "watchdog: CPU %d stuck with the interrupts off for %d s (in %s)",
                     c->id, WATCHDOG_SECONDS, p ? p->name : "?");
        }
    } else {
        c->wd_stuck = 0;
    }
    c->wd_last_irqs = c->irqs;
}

/* ------------------------------------------------------------------------- */
/* What is told about them (kernel/include/proc/info.h)                      */
/* ------------------------------------------------------------------------- */

_Static_assert(MX_TSC_IN_STEP == TSC_SYNC_OK && MX_TSC_ADJUSTED == TSC_SYNC_ADJUSTED &&
               MX_TSC_FAILED == TSC_SYNC_FAILED, "MX_TSC_* are the values of cpu_t.tsc_sync");

void timer_info(info_buf_t *b) {
    mx_timer_info_t *i = info_next(b);
    if(i == NULL)
        return;
    clock_info(i);
    hpet_info(i);
    strncpy(i->event_timer, timer_mode_name(), sizeof(i->event_timer) - 1);
    i->lapic_hz = lapic_hz;
    i->flags |= (apic_enabled() ? MX_TIMER_LOCAL_APIC : 0) | (ipi_test_ok ? MX_TIMER_IPI_OK : 0) |
                (watchdog_on ? MX_TIMER_WATCHDOG : 0);
    i->nmis = nmis;
}

void interrupts_list(info_buf_t *b) {
    for(int v = 0; v < MAX_INTERRUPTS; v++) {
        uint64_t total = 0;
        for(int i = 0; i < cpu_count(); i++)
            total += get_cpu(i)->vec_irqs[v];
        // (the timer is there even before it ticks, a device before it does something)
        int target = irq_get_cpu((uint8_t) v);
        if(total == 0 && target < 0 && !(vector_name[v] && (v == IRQ_LOCAL_TIMER || v == IRQ_VECTOR_BASE)))
            continue;
        mx_interrupt_record_t *r = info_next(b);
        if(r == NULL)
            continue;
        r->vector = (uint32_t) v;
        r->target_cpu = target;
        if(vector_name[v])
            strncpy(r->name, vector_name[v], sizeof(r->name) - 1);
        r->count = total;
    }
}

void interrupt_counts_list(info_buf_t *b) {
    for(int v = 0; v < MAX_INTERRUPTS; v++)
        for(int i = 0; i < cpu_count(); i++) {
            uint64_t n = get_cpu(i)->vec_irqs[v];
            mx_interrupt_count_record_t *r = n ? info_next(b) : NULL;
            if(r) {
                r->vector = (uint32_t) v;
                r->cpu = (uint32_t) i;
                r->count = n;
            }
        }
}
