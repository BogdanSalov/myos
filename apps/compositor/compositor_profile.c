/*
 * compositor_profile.c: shared high-resolution profiling clock.
 */

#include <stdint.h>
#include <time.h>
#include <lib/time.h>

#include "compositor_internal.h"

uint64_t profile_now_ns(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC_RAW, &ts) < 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
