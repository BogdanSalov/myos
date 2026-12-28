/* Integer animation sampled by the application's event loop. */
#include <gui_animation.h>

void gui_animation_start(gui_animation_t *a, int from, int to, uint64_t now,
                         uint32_t duration, int easing) {
    *a = (gui_animation_t){.from = from, .to = to, .value = duration ? from : to,
        .running = duration && from != to, .easing = easing,
        .start_ms = now, .duration_ms = duration};
}

int gui_animation_sample(gui_animation_t *a, uint64_t now) {
    if(!a->running) return 0;
    int old = a->value;
    uint64_t elapsed = now > a->start_ms ? now - a->start_ms : 0;
    if(elapsed >= a->duration_ms) {
        a->value = a->to;
        a->running = 0;
    } else {
        /* Fixed-point smoothstep; intermediate products fit in int64_t. */
        int64_t t = (int64_t)(elapsed * 65536 / a->duration_ms);
        if(a->easing == GUI_ANIMATION_EASE_IN_OUT)
            t = t * t * (3 * 65536 - 2 * t) / (65536LL * 65536);
        a->value = (int)(a->from + ((int64_t)a->to - a->from) * t / 65536);
    }
    return old != a->value;
}

uint64_t gui_animation_deadline(const gui_animation_t *a, uint64_t now, uint32_t interval) {
    if(!a->running) return GUI_DEADLINE_NONE;
    if(!interval) interval = 1;
    uint64_t end = a->start_ms > UINT64_MAX - 1 - a->duration_ms ?
        UINT64_MAX - 1 : a->start_ms + a->duration_ms;
    uint64_t next = now > UINT64_MAX - 1 - interval ? UINT64_MAX - 1 : now + interval;
    return next < end ? next : end;
}
