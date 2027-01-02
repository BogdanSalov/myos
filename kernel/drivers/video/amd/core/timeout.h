#ifndef AMD_TIMEOUT_H
#define AMD_TIMEOUT_H
#include <types.h>
/* Both elapsed monotonic time and a finite poll count bound the wait. */
typedef struct {
    uint64_t start, ns;
    unsigned remaining;
} amd_timeout_t;
uint64_t amd_now_ns(void);
void amd_wait_relax(unsigned polls);
static inline amd_timeout_t amd_timeout_start(uint64_t ns, unsigned polls) {
    return (amd_timeout_t){.start=amd_now_ns(),.ns=ns,.remaining=polls};
}
static inline int amd_timeout_next(amd_timeout_t *t) {
    if(!t->remaining || amd_now_ns()-t->start >= t->ns)
        return 0;
    t->remaining--;
    return 1;
}
#endif
