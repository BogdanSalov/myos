#ifndef GUI_ANIMATION_H
#define GUI_ANIMATION_H
#include <types.h>
#include <gui_timing.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { GUI_ANIMATION_LINEAR, GUI_ANIMATION_EASE_IN_OUT };
typedef struct {
    int from, to, value, running, easing;
    uint64_t start_ms;
    uint32_t duration_ms;
} gui_animation_t;
/* Caller supplies monotonic milliseconds. No timers, allocations or threads.
 * Sample returns nonzero only when value changes; running clears at the end. */
void gui_animation_start(gui_animation_t *, int from, int to, uint64_t now_ms,
                         uint32_t duration_ms, int easing);
int gui_animation_sample(gui_animation_t *, uint64_t now_ms);
/* Next sample deadline (interval_ms >= 1), or GUI_DEADLINE_NONE. */
uint64_t gui_animation_deadline(const gui_animation_t *, uint64_t now_ms, uint32_t interval_ms);
#ifdef __cplusplus
}
#endif
#endif
