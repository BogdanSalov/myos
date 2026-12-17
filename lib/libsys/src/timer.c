/*
 * libsys: timers and time
 */

#include "sys.h"

mx_status_t mx_timer_create(uint32_t options, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall1(MX_SYS_TIMER_CREATE, options), out);
}

mx_status_t mx_timer_set(mx_handle_t h, mx_time_t deadline, mx_duration_t period, uint32_t options) {
    return mx_st(mx_syscall4(MX_SYS_TIMER_SET, h, deadline, period, options));
}

mx_status_t mx_timer_start_once(mx_handle_t h, mx_duration_t after) {
    if(after < 0)
        return MX_ERR_INVALID_ARGS;
    return mx_timer_set(h, after, 0, MX_TIMER_RELATIVE);
}

mx_status_t mx_timer_cancel(mx_handle_t h) {
    return mx_st(mx_syscall1(MX_SYS_TIMER_CANCEL, h));
}

mx_status_t mx_timer_ack(mx_handle_t h, uint64_t *count) {
    if(count)
        *count = 0;
    long r = mx_syscall1(MX_SYS_TIMER_ACK, h);
    if(r < 0)
        return (mx_status_t) r;
    if(count)
        *count = (uint64_t) r;
    return MX_OK;
}

typedef struct {
    int64_t sec, nsec;
} mx_timespec_t;

#define CLOCK_MONOTONIC 1

mx_status_t mx_clock_get_monotonic_status(mx_time_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = 0;
    mx_timespec_t ts = { 0, 0 };
    mx_status_t st = mx_st(mx_syscall2(MX_SYS_CLOCK_GETTIME, CLOCK_MONOTONIC, &ts));
    if(st != MX_OK)
        return st;
    if(ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000LL ||
       ts.sec > (INT64_MAX - ts.nsec) / 1000000000LL)
        return MX_ERR_OUT_OF_RANGE;
    *out = ts.sec * 1000000000LL + ts.nsec;
    return MX_OK;
}

mx_time_t mx_clock_get_monotonic(void) {
    mx_time_t now = 0;
    (void) mx_clock_get_monotonic_status(&now);
    return now;
}

mx_time_t mx_deadline_after(mx_duration_t delay) {
    mx_time_t now;
    if(mx_clock_get_monotonic_status(&now) != MX_OK)
        return 0;
    if(delay <= 0)
        return now;
    if(now > INT64_MAX - delay)
        return INT64_MAX;
    return now + delay;
}

mx_status_t mx_nanosleep(mx_duration_t d) {
    if(d < 0)
        return MX_ERR_INVALID_ARGS;
    if(d == 0)
        return MX_OK;
    mx_timespec_t ts = { d / 1000000000LL, d % 1000000000LL };
    return mx_st(mx_syscall2(MX_SYS_NANOSLEEP, &ts, 0));
}
