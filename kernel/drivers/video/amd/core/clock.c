#include "core/timeout.h"
#include <arch/x86_64/clock.h>
uint64_t amd_now_ns(void) { return clock_ns(); }
