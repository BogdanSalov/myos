#ifndef GUI_TIMING_H
#define GUI_TIMING_H
#include <libsys.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define GUI_DEADLINE_NONE UINT64_MAX
/* Native monotonic time, in the units used by libgui animations/tooltips.
 * A kernel timer can wake gui_wait_sources or an application's existing port.
 * The caller creates, acknowledges and closes it with libsys.
 * Passing GUI_DEADLINE_NONE cancels the timer. */
uint64_t gui_monotonic_ms(void);
mx_status_t gui_timer_schedule(mx_handle_t timer, uint64_t deadline_ms);
#ifdef __cplusplus
}
#endif
#endif
