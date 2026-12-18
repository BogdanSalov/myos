/*
 * Clock sources (kernel/include/arch/x86_64/clock.h)
 */

#include <proc/spinlock.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/hpet.h>
#include <drivers/acpi.h>
#include <drivers/io.h>
#include <drivers/pit.h>
#include <drivers/rtc.h>
#include <proc/mutex.h>
#include <boot_info.h>
#include <shared/string.h>
#include <kmsg.h>
#include <arch/x86_64/percpu.h>
#include <proc/atomic.h>

#define PMTIMER_HZ  3579545ULL

extern volatile uint32_t pit_total_ticks;

static int source = CLOCK_SRC_PIT;
static uint64_t mult;               // ns = counts * mult >> 32
static uint64_t base_ns;            // clock_ns() when the source was chosen
static uint64_t start_raw;          // counter value at that moment
static uint64_t last_raw;           // narrow counters: last value read
static uint64_t ext_total;          // and the counts since the start
static uint64_t mask;               // width of the counter
static uint64_t source_hz;

static uint64_t tsc_freq = 0;
static int tsc_inv = 0, tsc_dl = 0;
static uint64_t tsc_to_tsc_mult;    // ns -> TSC counts: ns * this >> 24
static uint64_t realtime_base;      // clock_realtime_ns() - clock_ns()
static int tsc_adjust_supported = 0;
static char tsc_freq_from[24] = "";

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    asm volatile("cpuid" : "=a" (*a), "=b" (*b), "=c" (*c), "=d" (*d) : "a" (leaf), "c" (sub));
}

static uint64_t mul_shift(uint64_t a, uint64_t m, int shift) {
    return (uint64_t) (((unsigned __int128) a * m) >> shift);
}

static uint64_t pmtimer_read() {
    return inportl(acpi_get_info()->pm_timer);
}

static spinlock_t clock_lock = SPINLOCK_INIT("clock");
/**
 * Counts since the source was chosen (narrow counters are extended to 64 bits:
 * they are read at least every second, the timer never sleeps longer)
 */
static uint64_t counts() {
    switch(source) {
        case CLOCK_SRC_TSC:
            return rdtsc() - start_raw;
        case CLOCK_SRC_HPET:
            if(hpet_mask() == ~0ULL)
                return hpet_counter() - start_raw;
            __attribute__((fallthrough));     // a 32 bit HPET: extended
        case CLOCK_SRC_PMTIMER: {
            uint64_t flags = spin_lock_irqsave(&clock_lock);
            uint64_t raw = (source == CLOCK_SRC_HPET) ? hpet_counter() : pmtimer_read();
            ext_total += (raw - last_raw) & mask;
            last_raw = raw;
            uint64_t r = ext_total;
            spin_unlock_irqrestore(&clock_lock, flags);
            return r;
        }
    }
    return 0;
}

uint64_t clock_ns() {
    if(source == CLOCK_SRC_PIT)
        return (uint64_t) pit_total_ticks * NSEC_PER_MSEC;
    return base_ns + mul_shift(counts(), mult, 32);
}

uint64_t clock_realtime_ns() {
    return realtime_base + clock_ns();
}

uint64_t clock_resolution_ns() {
    if(source == CLOCK_SRC_PIT)
        return NSEC_PER_MSEC;
    uint64_t r = NSEC_PER_SEC / source_hz;
    return r ? r : 1;
}

int clock_source() {
    return source;
}

const char *clock_source_name() {
    static const char *names[] = {"pit", "pmtimer", "hpet", "tsc"};
    return names[source];
}

uint64_t tsc_hz() {
    return tsc_freq;
}

int tsc_invariant() {
    return tsc_inv;
}

int tsc_deadline_supported() {
    return tsc_dl && tsc_freq;
}

uint64_t tsc_after_ns(uint64_t ns) {
    return rdtsc() + mul_shift(ns, tsc_to_tsc_mult, 24);
}

void ndelay(uint64_t ns) {
    uint64_t end = clock_ns() + ns;
    while(clock_ns() < end)
        asm volatile("pause");
}

void udelay(uint64_t us) {
    ndelay(us * NSEC_PER_USEC);
}

void mdelay(uint64_t ms) {
    ndelay(ms * NSEC_PER_MSEC);
}

/**
 * Measures the TSC against a reference counter for about 20 ms (interrupts off)
 */
static uint64_t calibrate_tsc(uint64_t (*ref)(), uint64_t ref_hz, uint64_t ref_mask) {
    uint64_t flags = irq_save();
    uint64_t r0 = ref(), t0 = rdtsc(), elapsed = 0, last = r0;
    uint64_t want = ref_hz / 50;
    while(elapsed < want) {
        uint64_t r = ref();
        elapsed += (r - last) & ref_mask;
        last = r;
    }
    uint64_t t1 = rdtsc();
    irq_restore(flags);
    return (t1 - t0) * ref_hz / elapsed;     // 20 ms of TSC * at most 1 GHz: fits in 64 bits
}

// The PIT ticks as a reference (interrupts on, 50 ms, not very precise)
static uint64_t calibrate_tsc_pit() {
    uint32_t start = pit_total_ticks;
    while(pit_total_ticks == start)
        asm volatile("sti; hlt");
    uint64_t t0 = rdtsc();
    start = pit_total_ticks;
    while(pit_total_ticks - start < 50)
        asm volatile("sti; hlt");
    return (rdtsc() - t0) * 20;
}

static uint64_t hpet_read_ref() {
    return hpet_counter();
}

static void tsc_init() {
    uint32_t a, b, c, d, max, maxext;
    cpuid(0, 0, &max, &b, &c, &d);
    cpuid(0x80000000, 0, &maxext, &b, &c, &d);
    if(maxext >= 0x80000007) {
        cpuid(0x80000007, 0, &a, &b, &c, &d);
        tsc_inv = (d >> 8) & 1;
    }
    cpuid(1, 0, &a, &b, &c, &d);
    tsc_dl = (c >> 24) & 1;
    if(max >= 7) {
        cpuid(7, 0, &a, &b, &c, &d);
        tsc_adjust_supported = (b >> 1) & 1;
    }
    // Exact frequency: crystal clock and ratio (CPUID 0x15, Intel)
    if(max >= 0x15) {
        cpuid(0x15, 0, &a, &b, &c, &d);
        if(a && b && c) {
            tsc_freq = (uint64_t) c * b / a;
            strcpy(tsc_freq_from, "CPUID 0x15");
        }
    }
    if(!tsc_freq && hpet_present()) {
        tsc_freq = calibrate_tsc(hpet_read_ref, 1000000000000000ULL / hpet_period_fs(), hpet_mask());
        strcpy(tsc_freq_from, "measured with HPET");
    }
    if(!tsc_freq && acpi_get_info()->pm_timer) {
        uint64_t m = (acpi_get_info()->fadt_flags & (1 << 8)) ? 0xFFFFFFFFULL : 0xFFFFFFULL;
        tsc_freq = calibrate_tsc(pmtimer_read, PMTIMER_HZ, m);
        strcpy(tsc_freq_from, "measured with PM timer");
    }
    if(!tsc_freq) {
        tsc_freq = calibrate_tsc_pit();
        strcpy(tsc_freq_from, "measured with PIT");
    }
    if(tsc_freq)
        tsc_to_tsc_mult = (tsc_freq << 24) / NSEC_PER_SEC;
}

// Days since 1970-01-01 (proleptic Gregorian calendar)
static int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void use_source(int s, uint64_t hz, uint64_t width) {
    uint64_t flags = spin_lock_irqsave(&clock_lock);
    base_ns = clock_ns();
    source = s;
    source_hz = hz;
    mask = width;
    mult = (NSEC_PER_SEC << 32) / hz;     // 1e9 * 2^32 < 2^64
    ext_total = 0;
    if(s == CLOCK_SRC_TSC)
        start_raw = rdtsc();
    else if(s == CLOCK_SRC_HPET)
        start_raw = last_raw = hpet_counter();
    else
        start_raw = last_raw = pmtimer_read();
    spin_unlock_irqrestore(&clock_lock, flags);
}

void clock_init() {
    hpet_init();
    tsc_init();
    acpi_info_t *a = acpi_get_info();
    char want[12] = "";
    cmdline_get("clocksource", want, sizeof(want));

    int s = CLOCK_SRC_PIT;
    if(strcmp(want, "pit") == 0)
        s = CLOCK_SRC_PIT;
    else if(strcmp(want, "tsc") == 0 && tsc_freq)
        s = CLOCK_SRC_TSC;
    else if(strcmp(want, "hpet") == 0 && hpet_present())
        s = CLOCK_SRC_HPET;
    else if(strcmp(want, "pmtimer") == 0 && a->pm_timer)
        s = CLOCK_SRC_PMTIMER;
    else if(tsc_inv && tsc_freq)
        s = CLOCK_SRC_TSC;
    else if(hpet_present())
        s = CLOCK_SRC_HPET;
    else if(a->pm_timer)
        s = CLOCK_SRC_PMTIMER;
    else if(tsc_freq)
        s = CLOCK_SRC_TSC;      // not invariant: good enough on most virtual machines

    if(s == CLOCK_SRC_TSC)
        use_source(s, tsc_freq, ~0ULL);
    else if(s == CLOCK_SRC_HPET)
        use_source(s, 1000000000000000ULL / hpet_period_fs(), hpet_mask());
    else if(s == CLOCK_SRC_PMTIMER)
        use_source(s, PMTIMER_HZ, (a->fadt_flags & (1 << 8)) ? 0xFFFFFFFFULL : 0xFFFFFFULL);

    // The date: the RTC at boot, then the monotonic clock
    rtc_time_t t;
    rtc_read(&t);
    int64_t secs = days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
    realtime_base = (uint64_t) secs * NSEC_PER_SEC - clock_ns();

    printk("Clock: %s (%lu Hz), TSC %lu MHz%s%s\n", clock_source_name(), (unsigned long) (s == CLOCK_SRC_PIT ? 1000 : source_hz),
           (unsigned long) (tsc_freq / 1000000), tsc_inv ? ", invariant" : "", tsc_dl ? ", deadline" : "");
}

/* ------------------------------------------------------------------------- */
/* TSC synchronization of the other CPUs                                     */
/* ------------------------------------------------------------------------- */

/*
 * When an AP starts, it compares its TSC with the boot CPU's, both with the
 * interrupts off. One round: the AP reads its TSC (a1), asks, the boot CPU
 * answers with its own TSC (b), the AP reads again (a2). If the two counters
 * are in step, b lies between a1 and a2; if a round finds it outside, they
 * are not. The round with the shortest round trip gives the offset
 * b - (a1 + a2) / 2 (right to +- (a2 - a1) / 2). An AP that is off moves its
 * TSC with IA32_TSC_ADJUST (it starts from the boot CPU's value: firmware
 * may have left different ones) and measures again. If it can't be put in
 * step, clock_ns() stops using the TSC (HPET or PM timer instead). The timer
 * in TSC-deadline mode only counts from the TSC of its own CPU: not affected
 */
#define MSR_TSC_ADJUST  0x3B
#define SYNC_ROUNDS     64
#define SYNC_PASSES     5

static int64_t sync_bsp_adjust;
static int tsc_unsynced = 0;
// crashtest=tsc / tscfail: an AP's TSC read as if it were off by sim_skew, and
// "moved" in software (emulators ignore writes to the TSC MSRs)
static int sim_can_adjust;
static int64_t sim_skew;

// rdtsc after every earlier load and store: on AMD lfence alone does not hold
// rdtsc back (unless the firmware or the OS set DE_CFG bit 1), so the TSC could be
// read before the sync flag was seen and the CPUs looked ~100 cycles apart when
// they were in step (Ryzen 5 5500U). mfence + lfence works on both Intel and AMD
static inline uint64_t rdtsc_ordered() {
    uint32_t lo, hi;
    asm volatile("mfence; lfence; rdtsc" : "=a" (lo), "=d" (hi) : : "memory");
    return ((uint64_t) hi << 32) | lo;
}

static uint64_t rdmsr64(uint32_t msr) {
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a" (lo), "=d" (hi) : "c" (msr));
    return ((uint64_t) hi << 32) | lo;
}

static void wrmsr64(uint32_t msr, uint64_t v) {
    asm volatile("wrmsr" : : "c" (msr), "a" ((uint32_t) v), "d" ((uint32_t) (v >> 32)));
}

/**
 * Boot CPU, before starting an AP
 */
void tsc_sync_prepare() {
    sync_bsp_adjust = tsc_adjust_supported ? (int64_t) rdmsr64(MSR_TSC_ADJUST) : 0;
}

/**
 * Boot CPU: answers the AP's rounds until it is done (interrupts off).
 * Returns 0 if the AP stopped asking (it hangs: the caller gives up on it)
 */
int tsc_sync_bsp(cpu_t *c) {
    uint64_t flags = irq_save();
    int last = 0, ok = 1;
    uint64_t t0 = rdtsc();
    uint64_t limit = tsc_freq ? tsc_freq * 2 : 4000000000ULL;   // ~2 s without any request
    while(!__atomic_load_n(&c->tsc_done, __ATOMIC_ACQUIRE)) {
        int r = __atomic_load_n(&c->tsc_req, __ATOMIC_ACQUIRE);
        if(r != last) {
            c->tsc_sample = rdtsc_ordered();
            __atomic_store_n(&c->tsc_ack, r, __ATOMIC_RELEASE);
            last = r;
            t0 = rdtsc();
        } else if(rdtsc() - t0 > limit) {
            ok = 0;
            break;
        }
        asm volatile("pause");
    }
    irq_restore(flags);
    return ok;
}

static inline uint64_t ap_tsc(int64_t simulated_skew) {
    return rdtsc_ordered() + (uint64_t) simulated_skew;
}

void tsc_sync_simulate(int64_t skew, int can_adjust) {
    sim_skew = skew;
    sim_can_adjust = can_adjust;
}

// One pass of rounds; returns the rounds that showed the TSCs not in step, -1 if no answer
static int sync_measure(cpu_t *c, int64_t simulated_skew, int64_t *offset, uint64_t *rtt) {
    int warps = 0;
    uint64_t best = ~0ULL, limit = tsc_freq ? tsc_freq : 2000000000ULL;
    for(int i = 0; i < SYNC_ROUNDS; i++) {
        int r = __atomic_load_n(&c->tsc_req, __ATOMIC_RELAXED) + 1;
        uint64_t start = rdtsc();
        uint64_t a1 = ap_tsc(simulated_skew);
        __atomic_store_n(&c->tsc_req, r, __ATOMIC_RELEASE);
        while(__atomic_load_n(&c->tsc_ack, __ATOMIC_ACQUIRE) != r) {
            if(rdtsc() - start > limit)
                return -1;
            asm volatile("pause");
        }
        uint64_t b = c->tsc_sample;
        uint64_t a2 = ap_tsc(simulated_skew);
        if((int64_t) (b - a1) < 0 || (int64_t) (a2 - b) < 0)
            warps++;
        if(a2 - a1 < best) {
            best = a2 - a1;
            *offset = (int64_t) (b - a1) - (int64_t) (best / 2);
        }
    }
    *rtt = best;
    return warps;
}

/**
 * AP: measures (and fixes) its TSC against the boot CPU's, with interrupts off,
 * while the boot CPU runs tsc_sync_bsp. The result goes to c->tsc_*
 */
void tsc_sync_ap(cpu_t *c) {
    int64_t total = 0, offset = 0;
    uint64_t rtt = 0;
    int warps = -1;
    int64_t simulated_skew = c->id == 1 ? sim_skew : 0;
    int simulated = simulated_skew != 0;
    int can_adjust = simulated ? sim_can_adjust : tsc_adjust_supported;
    if(tsc_adjust_supported && !simulated) {
        int64_t mine = (int64_t) rdmsr64(MSR_TSC_ADJUST);
        if(mine != sync_bsp_adjust) {
            wrmsr64(MSR_TSC_ADJUST, (uint64_t) sync_bsp_adjust);
            total = sync_bsp_adjust - mine;
        }
    }
    for(int pass = 0; pass < SYNC_PASSES; pass++) {
        warps = sync_measure(c, simulated_skew, &offset, &rtt);
        if(warps <= 0 || !can_adjust)
            break;
        if(simulated)
            simulated_skew += offset;
        else
            wrmsr64(MSR_TSC_ADJUST, rdmsr64(MSR_TSC_ADJUST) + (uint64_t) offset);
        total += offset;
    }
    c->tsc_adjusted = total;
    c->tsc_skew = offset;
    c->tsc_rtt = rtt;
    if(warps != 0)
        c->tsc_sync = TSC_SYNC_FAILED;      // still off, or the boot CPU stopped answering (-1)
    else
        c->tsc_sync = total ? TSC_SYNC_ADJUSTED : TSC_SYNC_OK;
    __atomic_store_n(&c->tsc_done, 1, __ATOMIC_RELEASE);
}

/**
 * The TSCs of the CPUs are not in step: clock_ns() takes another counter (only
 * while one CPU runs kernel code: called when an AP starts)
 */
void clock_tsc_unsynced() {
    if(tsc_unsynced)
        return;
    tsc_unsynced = 1;
    if(source != CLOCK_SRC_TSC)
        return;
    acpi_info_t *a = acpi_get_info();
    if(hpet_present())
        use_source(CLOCK_SRC_HPET, 1000000000000000ULL / hpet_period_fs(), hpet_mask());
    else if(a->pm_timer)
        use_source(CLOCK_SRC_PMTIMER, PMTIMER_HZ, (a->fadt_flags & (1 << 8)) ? 0xFFFFFFFFULL : 0xFFFFFFULL);
    printk(KERN_WARNING "Clock: the TSCs of the CPUs are not in step, clock source %s\n", clock_source_name());
}

int tsc_synchronized() {
    return !tsc_unsynced;
}

void clock_text(textbuf_t *t) {
    tb_printf(t, "Clock source:    %s, %lu Hz, resolution %lu ns\n", clock_source_name(),
              (unsigned long) (source == CLOCK_SRC_PIT ? 1000 : source_hz), (unsigned long) clock_resolution_ns());
    tb_printf(t, "Monotonic:       %lu ns\n", (unsigned long) clock_ns());
    uint64_t rt = clock_realtime_ns();
    tb_printf(t, "Realtime:        %lu.%09lu s since 1970\n", (unsigned long) (rt / NSEC_PER_SEC),
              (unsigned long) (rt % NSEC_PER_SEC));
    tb_printf(t, "TSC:             %lu Hz (%s), %s, deadline mode %s, %s\n", (unsigned long) tsc_freq,
              tsc_freq_from[0] ? tsc_freq_from : "unknown", tsc_inv ? "invariant" : "not invariant",
              tsc_dl ? "supported" : "not supported", tsc_unsynced ? "CPUs NOT in step" : "CPUs in step");
    if(tsc_adjust_supported) {
        uint32_t lo, hi;
        asm volatile("rdmsr" : "=a" (lo), "=d" (hi) : "c" (0x3B));
        tb_printf(t, "TSC adjust:      %ld\n", (long) (((uint64_t) hi << 32) | lo));
    }
    hpet_text(t);
    acpi_info_t *a = acpi_get_info();
    if(a->pm_timer)
        tb_printf(t, "PM timer:        port 0x%x, %d bit\n", a->pm_timer, (a->fadt_flags & (1 << 8)) ? 32 : 24);
}
