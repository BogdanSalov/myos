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
    return mx_timer_set(h, after < 0 ? 0 : after, 0, MX_TIMER_RELATIVE);
}

mx_status_t mx_timer_cancel(mx_handle_t h) {
    return mx_st(mx_syscall1(MX_SYS_TIMER_CANCEL, h));
}

mx_status_t mx_timer_ack(mx_handle_t h, uint64_t *count) {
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

mx_time_t mx_clock_get_monotonic(void) {
    mx_timespec_t ts = { 0, 0 };
    mx_syscall2(MX_SYS_CLOCK_GETTIME, CLOCK_MONOTONIC, &ts);
    return ts.sec * 1000000000LL + ts.nsec;
}

mx_status_t mx_nanosleep(mx_duration_t d) {
    if(d <= 0)
        return MX_OK;
    mx_timespec_t ts = { d / 1000000000LL, d % 1000000000LL };
    return mx_st(mx_syscall2(MX_SYS_NANOSLEEP, &ts, 0));
}
