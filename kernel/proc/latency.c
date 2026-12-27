/*
 * Latencies as records (kernel/include/proc/latency.h). What a CPU does itself is
 * counted in its cpu_t without locks, the disks have theirs in device_t
 */

#include <arch/x86_64/clock.h>
#include <arch/x86_64/percpu.h>
#include <drivers/device.h>
#include <proc/info.h>
#include <proc/latency.h>
#include <shared/string.h>

static void sum(latency_t *to, const latency_t *l) {
    uint64_t count = to->count + l->count, total = to->total_ns + l->total_ns;
    for(int i = 0; i < MX_LATENCY_BUCKETS; i++)
        to->bucket[i] += l->bucket[i];
    if(l->worst_ns > to->worst_ns)
        memcpy(to, l, __builtin_offsetof(latency_t, bucket));
    to->count = count;
    to->total_ns = total;
}

static void record(info_buf_t *b, uint32_t kind, const char *name, const latency_t *l) {
    mx_latency_record_t *r = info_next(b);
    if(r == NULL)
        return;
    r->kind = kind;
    strlcpy(r->name, name, sizeof(r->name));
    r->count = l->count;
    r->total_ns = l->total_ns;
    r->worst_ns = l->worst_ns;
    r->worst_at_ms = l->worst_at / NSEC_PER_MSEC;
    r->worst_what = l->worst_what;
    r->worst_tid = l->worst_tid;
    memcpy(r->bucket, l->bucket, sizeof(r->bucket));
}

void latency_list(info_buf_t *b) {
    latency_t wakeups, interrupts;
    memset(&wakeups, 0, sizeof(wakeups));
    memset(&interrupts, 0, sizeof(interrupts));
    for(int i = 0; i < cpu_count(); i++) {
        sum(&wakeups, &get_cpu(i)->wakeups);
        sum(&interrupts, &get_cpu(i)->interrupts);
    }
    record(b, MX_LATENCY_WAKEUP, "", &wakeups);
    record(b, MX_LATENCY_INTERRUPT, "", &interrupts);
    for(int i = 0; i < device_count(); i++) {
        device_t *d = get_dev_by_id(i);
        if(d == NULL)
            continue;
        record(b, MX_LATENCY_DISK_READ, d->mount, &d->latency[0]);
        record(b, MX_LATENCY_DISK_WRITE, d->mount, &d->latency[1]);
    }
}
