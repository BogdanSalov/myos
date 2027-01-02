#include "core/timeout.h"
#include <arch/x86_64/clock.h>
#include <proc/sched.h>
#include <proc/waitq.h>
uint64_t amd_now_ns(void) { return clock_ns(); }
/* Most jobs take microseconds: spin first, then give the CPU away. During
 * the start of the kernel there is no thread that could sleep. */
void amd_wait_relax(unsigned polls) {
    if(polls < 20000 || !get_cur_thread())
        asm volatile("pause");
    else
        sleep_ms(1);
}
