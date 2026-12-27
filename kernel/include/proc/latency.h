/*
 * How long things take in the kernel (MX_INFO_LATENCY): wake-ups, device interrupts,
 * requests to disks. Always counted, so what happened once at night is there in the
 * morning. Only where the clock is read anyway or the thing itself takes much longer:
 * not system calls
 */

#ifndef PROC_LATENCY_H
#define PROC_LATENCY_H

#include <types.h>
#include <shared/object_info.h>

typedef struct latency {
    uint64_t count, total_ns;
    uint64_t worst_ns, worst_at;        // at: clock_ns()
    uint64_t worst_what;                // a vector, a sector
    int worst_tid;
    uint64_t bucket[MX_LATENCY_BUCKETS];
} latency_t;

// One more that took ns until now. The caller holds whatever guards l
static inline void latency_add(latency_t *l, uint64_t ns, uint64_t now, int tid, uint64_t what) {
    int bucket = ns ? 63 - __builtin_clzll(ns) : 0;
    l->bucket[bucket < MX_LATENCY_BUCKETS ? bucket : MX_LATENCY_BUCKETS - 1]++;
    l->count++;
    l->total_ns += ns;
    if(ns <= l->worst_ns)
        return;
    l->worst_ns = ns;
    l->worst_at = now;
    l->worst_tid = tid;
    l->worst_what = what;
}

struct info_buf;
void latency_list(struct info_buf *b);

#endif
