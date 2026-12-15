#ifndef COMPOSITOR_INTERNAL_H
#define COMPOSITOR_INTERNAL_H

#include <stdint.h>

#define PROFILE_WINDOW 256

/* Shared internal helpers between compositor translation units. */
uint64_t profile_now_ns(void);
uint64_t timing_percentile(const uint64_t *samples, uint32_t count, uint32_t percentile);

#endif
