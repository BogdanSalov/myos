/* Native monotonic clock and one-shot timer scheduling. */
#include <gui_timing.h>
#include <limits.h>

uint64_t gui_monotonic_ms(void) {
    mx_time_t now = mx_clock_get_monotonic();
    return now > 0 ? (uint64_t)now / 1000000u : 0;
}

mx_status_t gui_timer_schedule(mx_handle_t timer, uint64_t deadline_ms) {
    if(deadline_ms == GUI_DEADLINE_NONE) return mx_timer_cancel(timer);
    if(deadline_ms > (uint64_t)INT64_MAX / 1000000u) return MX_ERR_OUT_OF_RANGE;
    return mx_timer_set(timer, (mx_time_t)(deadline_ms * 1000000u), 0, 0);
}
