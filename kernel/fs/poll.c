/*
 * Wake-ups for poll (include/fs/poll.h).
 *
 * A single counter and wait queue for every file: a compositor polls a few
 * descriptors, so waking all pollers on any event costs a re-check of a short
 * list, and no driver has to keep lists of who waits on what.
 */

#include <fs/poll.h>
#include <proc/waitq.h>
#include <proc/spinlock.h>
#include <proc/kobject.h>

static spinlock_t poll_lock = SPINLOCK_INIT("poll");
static volatile uint64_t poll_seq = 0;
static waitq_t poll_wq = WAITQ_INIT;

void poll_notify(void) {
    uint64_t flags = spin_lock_irqsave(&poll_lock);
    poll_seq++;
    spin_unlock_irqrestore(&poll_lock, flags);
    waitq_wake(&poll_wq);
    // h_wait_* on objects whose signals come from files (get_signals)
    kobj_poll_notify();
}

uint64_t poll_seq_now(void) {
    uint64_t flags = spin_lock_irqsave(&poll_lock);
    uint64_t s = poll_seq;
    spin_unlock_irqrestore(&poll_lock, flags);
    return s;
}

int poll_wait(uint64_t seq0, uint64_t timeout_ns) {
    uint64_t flags = spin_lock_irqsave(&poll_lock);
    int r = 0;
    if(poll_seq == seq0) {
        waitq_reason("poll");
        r = waitq_sleep_lock(&poll_wq, timeout_ns, &poll_lock);
    }
    spin_unlock_irqrestore(&poll_lock, flags);
    return r;
}
