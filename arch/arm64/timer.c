#include <stdint.h>
#include <arch/arm64/timer.h>

/*
 * EL1 physical timer:
 *   CNTPCT_EL0  physical system counter
 *   CNTFRQ_EL0  counter frequency
 *   CNTP_TVAL_EL0 / CNTP_CTL_EL0 timer control
 *
 * The GICv3 Redistributor delivers this timer as PPI INTID 30.
 */
#define CNTP_CTL_ENABLE (1u << 0)
#define CNTP_CTL_IMASK  (1u << 1)

static uint64_t counter_frequency;
static uint64_t reload_ticks;
static uint64_t counter_epoch;
static volatile uint64_t timer_tick_count;

static inline uint64_t read_cntfrq(void) {
    uint64_t value;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(value));
    return value;
}

static inline uint64_t read_cntpct(void) {
    uint64_t value;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(value));
    return value;
}

static inline void write_cntp_tval(uint32_t value) {
    __asm__ volatile("msr cntp_tval_el0, %0\n\tisb"
                     :: "r"((uint64_t)value) : "memory");
}

static inline void write_cntp_ctl(uint32_t value) {
    __asm__ volatile("msr cntp_ctl_el0, %0\n\tisb"
                     :: "r"((uint64_t)value) : "memory");
}

int arm64_timer_init(uint32_t frequency_hz) {
    uint64_t interval;

    if(frequency_hz == 0)
        return -1;

    counter_frequency = read_cntfrq();
    if(counter_frequency == 0)
        return -2;

    interval = counter_frequency / frequency_hz;
    if(interval == 0 || interval > 0x7fffffffu)
        return -3;

    reload_ticks = interval;
    timer_tick_count = 0;
    counter_epoch = read_cntpct();

    /* Mask while programming, then start the first one-shot interval. */
    write_cntp_ctl(CNTP_CTL_IMASK);
    write_cntp_tval((uint32_t)reload_ticks);
    write_cntp_ctl(CNTP_CTL_ENABLE);

    return 0;
}

void arm64_timer_handle_irq(void) {
    ++timer_tick_count;

    /* CNTP_TVAL reloads the next periodic deadline relative to now. */
    write_cntp_tval((uint32_t)reload_ticks);
}

uint64_t arm64_timer_frequency(void) {
    return counter_frequency;
}

uint64_t arm64_timer_ticks(void) {
    return timer_tick_count;
}

uint64_t arm64_timer_uptime_ns(void) {
    uint64_t counter;
    uint64_t seconds;
    uint64_t remainder;

    if(counter_frequency == 0)
        return 0;

    counter = read_cntpct() - counter_epoch;
    seconds = counter / counter_frequency;
    remainder = counter % counter_frequency;

    /* Split the calculation to avoid counter * 1e9 overflow. */
    return seconds * 1000000000ull +
           (remainder * 1000000000ull) / counter_frequency;
}
