#ifndef COMPOSITOR_SCHEDULER_H
#define COMPOSITOR_SCHEDULER_H

/* All durations are monotonic milliseconds. Cap samples before multiplication
 * so a suspended or stalled renderer cannot overflow the moving average. */
static inline unsigned long scheduler_interval(unsigned long *estimate, unsigned long cost) {
    if(cost > 33) cost = 33;
    *estimate = (*estimate * 3 + cost + 3) / 4;
    unsigned long interval = *estimate + 2;
    if(interval < 16) return 16;
    return interval > 33 ? 33 : interval;
}

static inline unsigned long scheduler_deadline(unsigned long last_compose,
                                                unsigned long last_callback,
                                                unsigned long interval,
                                                int shown) {
    if(!shown) return last_callback + 250;
    unsigned long a = last_compose + interval, b = last_callback + interval;
    return a > b ? a : b;
}

#endif
