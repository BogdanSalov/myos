#ifndef WAITQ_H
#define WAITQ_H

#include <types.h>
#include <proc/spinlock.h>

/*
 * Wait queues: a process that waits for an event (a key, data in a pipe, a child
 * that ends, a free mutex, a timeout) is not run by the scheduler until the
 * event happens. Anything can wake a queue, interrupt handlers too.
 *
 * Use (the check and the sleep with interrupts off, so a wake-up is never lost
 * on this CPU; with several CPUs see waitq_sleep_lock and waitq_sleep_seq):
 *
 *     uint64_t f = irq_save();
 *     while(!condition) {
 *         if(waitq_sleep(&wq, 0) < 0) break;     // killed
 *     }
 *     irq_restore(f);
 */
struct thread;

/*
 * The threads sleeping on a queue are in its list, in arrival order: a wake-up
 * goes only through them (not through every thread), and can wake just one.
 * The list is guarded by the queue's own lock (taken with the interrupts off;
 * order: sched_lock -> a queue's lock -> a run queue's lock). A thread woken by
 * something else (timeout, signal) leaves the list itself when it runs.
 * All zeros is an empty queue (kmalloc + memset is fine).
 */
typedef struct waitq {
    spinlock_t lock;
    volatile uint32_t wakeups;      // times it was woken: also the waitq_seq number
    struct thread *first, *last;    // sleeping on it (thread.wq_next/wq_prev)
} waitq_t;

#define WAITQ_INIT {SPINLOCK_INIT("wait queue"), 0, 0, 0}

/*
 * Sleeps until the queue is woken, timeout_ms passed (0: no timeout) or the
 * process is killed. Call with interrupts off; they are off again on return.
 * Returns 0 if woken, 1 on timeout, < 0 (VFS_EINTR) if killed.
 * wq can be NULL: only the timeout (or a kill) wakes it.
 */
int waitq_sleep(waitq_t *wq, uint32_t timeout_ms);
// Names what the caller's next sleep waits for ("pipe", "futex"...: /proc/<pid>/threads)
void waitq_reason(const char *what);
int waitq_sleep_ns(waitq_t *wq, uint64_t timeout_ns);
/*
 * The same with a spinlock that protects the condition (for several CPUs):
 *     uint64_t f = spin_lock_irqsave(&lock);
 *     while(!condition)
 *         if(waitq_sleep_lock(&wq, 0, &lock) < 0) break;
 *     spin_unlock_irqrestore(&lock, f);
 */
int waitq_sleep_lock(waitq_t *wq, uint64_t timeout_ns, spinlock_t *lock);
/*
 * Without a lock (a condition that one atomic store makes true, e.g. a ring with
 * one writer): take the wake count BEFORE checking the condition; the sleep
 * doesn't start if the queue was woken since (so the wake-up of a store made
 * after the check is never lost, also from another CPU):
 *     uint64_t f = irq_save();
 *     while(1) {
 *         uint32_t seq = waitq_seq(&wq);
 *         if(condition) break;
 *         if(waitq_sleep_seq(&wq, seq, 0) < 0) break;
 *     }
 *     irq_restore(f);
 * The waker makes the condition true first, then calls waitq_wake.
 */
uint32_t waitq_seq(waitq_t *wq);
int waitq_sleep_seq(waitq_t *wq, uint32_t seq, uint64_t timeout_ns);

// Wakes every process sleeping on wq
void waitq_wake(waitq_t *wq);
// Wakes the first one (arrival order) / the first n: returns how many woke
int waitq_wake_one(waitq_t *wq);
int waitq_wake_n(waitq_t *wq, int n);

/*
 * For futexes (kernel/proc/futex.c), several keys sharing a queue:
 * - waitq_sleep_check: check(arg) runs under the queue's lock just before the
 *   thread goes into the queue; if it returns non zero, no sleep and that is
 *   returned (a waker that takes the queue's lock after it can't be missed).
 *   With lock (held on entry, like waitq_sleep_lock): released once queued
 * - waitq_wake_match: wakes the first n sleepers for which match(t, arg) is true
 * - waitq_requeue: moves the first n matching sleepers to another queue without
 *   waking them (moved(t, moved_arg) for each); takes both queues' locks
 */
int waitq_sleep_check(waitq_t *wq, uint64_t timeout_ns, int (*check)(void *), void *arg);
int waitq_sleep_check_lock(waitq_t *wq, uint64_t timeout_ns, spinlock_t *lock, int (*check)(void *), void *arg);
int waitq_wake_match(waitq_t *wq, int n, int (*match)(struct thread *, void *), void *arg);
int waitq_requeue(waitq_t *from, waitq_t *to, int n, int (*match)(struct thread *, void *), void *arg,
                  void (*moved)(struct thread *, void *), void *moved_arg);

// t leaves the list of the queue it is in, if any (takes that queue's lock)
void waitq_detach(struct thread *t);

// Sleeps for ms milliseconds (0 if done, < 0 if killed)
int sleep_ms(uint32_t ms);
int sleep_ns(uint64_t ns);      // < 0 if interrupted (killed, a signal)

#endif
