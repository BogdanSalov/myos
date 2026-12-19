/*
 * Timer objects (kernel/include/shared/handle.h): SIGNALED when the deadline passes,
 * again every period for a periodic one.
 *
 * Armed timers are in one list sorted by deadline. The kernel thread "htimer"
 * (started with the first timer) sleeps until the first deadline, fires what
 * is due (kobj_signal wakes the h_wait_* callers) and sleeps again; arming a
 * timer that becomes the first wakes it. So the scheduler, the event timer
 * and h_wait_many know nothing about timer objects.
 *
 * An armed timer holds a reference (the list's); the last handle closed
 * disarms it, so a forgotten periodic timer doesn't fire forever.
 */

#include <proc/kobject.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/waitq.h>
#include <proc/spinlock.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/hal.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>

typedef struct ktimer {
    kobject_t obj;
    uint64_t deadline;          // clock_ns of the next firing (armed)
    uint64_t period;            // 0: one shot
    uint64_t fired;             // times fired since the last ack
    int armed;                  // in the list
    struct ktimer *next;
} ktimer_t;

// The list, every timer's fields and their SIGNALED bit (changed only under it,
// so a firing can't land after a set or cancel that came later). Order:
// timers_lock -> kobject lock
static spinlock_t timers_lock = SPINLOCK_INIT("htimer");
static ktimer_t *timers;
static waitq_t htimer_wq = WAITQ_INIT;
static volatile int htimer_started;

#define FIRE_BATCH  16
#define DEADLINE_MAX    0x7FFFFFFFFFFFFFFFLL

// Takes t out of the list (timers_lock held): 1 if it was there (the list's reference)
static int unlink_timer(ktimer_t *t) {
    if(!t->armed)
        return 0;
    for(ktimer_t **pp = &timers; *pp; pp = &(*pp)->next) {
        if(*pp == t) {
            *pp = t->next;
            break;
        }
    }
    t->next = NULL;
    t->armed = 0;
    return 1;
}

// Puts t in the list by deadline (timers_lock held): 1 if it is the first now
static int link_timer(ktimer_t *t) {
    ktimer_t **pp = &timers;
    while(*pp && (*pp)->deadline <= t->deadline)
        pp = &(*pp)->next;
    t->next = *pp;
    *pp = t;
    t->armed = 1;
    return pp == &timers;
}

static void htimer_main() {
    while(1) {
        uint32_t seq = waitq_seq(&htimer_wq);
        ktimer_t *due[FIRE_BATCH];
        int ndue = 0;
        uint64_t now = clock_ns();
        uint64_t f = spin_lock_irqsave(&timers_lock);
        while(timers && timers->deadline <= now && ndue < FIRE_BATCH) {
            ktimer_t *t = timers;
            timers = t->next;
            t->next = NULL;
            t->armed = 0;
            t->fired++;
            if(t->period) {
                // Periods missed (the thread ran late) count as firings too
                uint64_t late = (now - t->deadline) / t->period;
                t->fired += late;
                t->deadline += (late + 1) * t->period;
                link_timer(t);
            } else {
                due[ndue++] = t;    // the list's reference, put below
            }
            kobj_signal(&t->obj, 0, H_SIGNAL_SIGNALED);
        }
        uint64_t next = timers ? timers->deadline : 0;
        spin_unlock_irqrestore(&timers_lock, f);

        for(int i = 0; i < ndue; i++)
            kobj_put(&due[i]->obj);
        now = clock_ns();
        if(next && next <= now)
            continue;
        f = irq_save();
        // 0: no timer armed, sleep until one is
        waitq_reason("timers");
        waitq_sleep_seq(&htimer_wq, seq, next ? next - now : 0);
        irq_restore(f);
    }
}

static void htimer_start() {
    if(__atomic_exchange_n(&htimer_started, 1, __ATOMIC_ACQ_REL))
        return;
    start_kernel_proc("htimer", &htimer_main);
}

static void ktimer_destroy(kobject_t *o) {
    // Not armed: an armed timer has the list's reference
    kfree(o);
}

static void ktimer_zero_handles(kobject_t *o) {
    ktimer_t *t = (ktimer_t *) o;
    uint64_t f = spin_lock_irqsave(&timers_lock);
    int had = unlink_timer(t);
    spin_unlock_irqrestore(&timers_lock, f);
    if(had)
        kobj_put(o);
}

// "armed next=12ms period=100ms fired=0" or "idle fired=0"
static void ktimer_describe(kobject_t *o, kobj_desc_t *d) {
    ktimer_t *t = (ktimer_t *) o;
    uint64_t f = spin_lock_irqsave(&timers_lock);
    int armed = t->armed;
    uint64_t deadline = t->deadline, period = t->period, fired = t->fired;
    spin_unlock_irqrestore(&timers_lock, f);
    if(!armed) {
        snprintf(d->info, sizeof(d->info), "idle fired=%lu", (unsigned long) fired);
        return;
    }
    uint64_t now = clock_ns();
    uint64_t left = deadline > now ? deadline - now : 0;
    snprintf(d->info, sizeof(d->info), "armed next=%lums period=%lums fired=%lu", (unsigned long) (left / 1000000),
             (unsigned long) (period / 1000000), (unsigned long) fired);
}

static const kobject_ops_t ktimer_ops = {
    .name = "timer",
    .destroy = ktimer_destroy,
    .on_zero_handles = ktimer_zero_handles,
    .describe = ktimer_describe,
};

uint64_t sys_timer_create(uint64_t flags) {
    if(flags)
        return (uint64_t) -EINVAL;
    ktimer_t *t = kmalloc(sizeof(ktimer_t));
    if(t == NULL)
        return (uint64_t) -ENOMEM;
    memset(t, 0, sizeof(*t));
    kobj_init(&t->obj, H_TYPE_TIMER, &ktimer_ops, 0);
    htimer_start();
    int h = handle_create(get_cur_proc(), &t->obj, H_RIGHTS_TIMER);
    kobj_put(&t->obj);
    return (uint64_t) (int64_t) h;
}

static int get_timer(uint64_t h, uint32_t need, ktimer_t **t) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_TIMER, need, &o, NULL);
    if(r < 0)
        return r;
    *t = (ktimer_t *) o;
    return 0;
}

uint64_t sys_timer_set(uint64_t h, uint64_t deadline, uint64_t period, uint64_t flags) {
    int64_t dl = (int64_t) deadline, per = (int64_t) period;
    if((flags & ~(uint64_t) H_TIMER_RELATIVE) || dl < 0 || per < 0 || (per && per < H_TIMER_MIN_PERIOD))
        return (uint64_t) -EINVAL;
    ktimer_t *t;
    int r = get_timer(h, H_RIGHT_WRITE, &t);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    uint64_t now = clock_ns();
    if(flags & H_TIMER_RELATIVE)
        dl = dl > DEADLINE_MAX - (int64_t) now ? DEADLINE_MAX : dl + (int64_t) now;

    // Setting it again starts over: no firing pending
    uint64_t f = spin_lock_irqsave(&timers_lock);
    kobj_signal(&t->obj, H_SIGNAL_SIGNALED, 0);
    int had = unlink_timer(t);
    t->fired = 0;
    t->deadline = (uint64_t) dl;
    t->period = (uint64_t) per;
    if(!had)
        kobj_get(&t->obj);      // the list's reference
    int first = link_timer(t);
    spin_unlock_irqrestore(&timers_lock, f);
    if(first)
        waitq_wake(&htimer_wq);
    kobj_put(&t->obj);
    return 0;
}

uint64_t sys_timer_cancel(uint64_t h) {
    ktimer_t *t;
    int r = get_timer(h, H_RIGHT_WRITE, &t);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    uint64_t f = spin_lock_irqsave(&timers_lock);
    int had = unlink_timer(t);
    t->fired = 0;
    kobj_signal(&t->obj, H_SIGNAL_SIGNALED, 0);
    spin_unlock_irqrestore(&timers_lock, f);
    if(had)
        kobj_put(&t->obj);
    kobj_put(&t->obj);
    return 0;
}

uint64_t sys_timer_ack(uint64_t h) {
    ktimer_t *t;
    int r = get_timer(h, H_RIGHT_READ, &t);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    // A firing comes either before (counted here) or after (SIGNALED again)
    uint64_t f = spin_lock_irqsave(&timers_lock);
    uint64_t n = t->fired;
    t->fired = 0;
    if(n)
        kobj_signal(&t->obj, H_SIGNAL_SIGNALED, 0);
    spin_unlock_irqrestore(&timers_lock, f);
    kobj_put(&t->obj);
    return n;
}
