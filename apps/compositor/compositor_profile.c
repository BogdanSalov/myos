/*
 * compositor_profile.c: shared high-resolution profiling clock.
 */

#include <stdint.h>
#include <lib/time.h>

#include "compositor_internal.h"

uint64_t profile_now_ns(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC_RAW, &ts) < 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Percentile over the bounded compositor profiling sample window. */
uint64_t timing_percentile(const uint64_t *samples, uint32_t count, uint32_t percentile) {
    uint64_t sorted[PROFILE_WINDOW];
    if(!count) return 0;
    if(count > PROFILE_WINDOW) count = PROFILE_WINDOW;
    for(uint32_t i = 0; i < count; i++) sorted[i] = samples[i];
    for(uint32_t i = 1; i < count; i++) {
        uint64_t value = sorted[i];
        uint32_t j = i;
        while(j && sorted[j - 1] > value) {
            sorted[j] = sorted[j - 1];
            j--;
        }
        sorted[j] = value;
    }
    uint32_t rank = (count * percentile + 99) / 100;
    if(!rank) rank = 1;
    if(rank > count) rank = count;
    return sorted[rank - 1];
}
