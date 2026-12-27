/*
 * Wait queues: sleeping threads are not in any run queue (kernel/proc/sched.c)
 */

#include <arch/x86_64/percpu.h>
#include <proc/waitq.h>
#include <proc/sched.h>
#include <proc/mutex.h>
#include <fs/vfs.h>
#include <proc/signal.h>
#include <arch/x86_64/clock.h>

/*
 * The list of a queue (its lock held). A thread is in the list of wq while
 * wait_on == wq: it went in to sleep there; a waker takes it out, or the
 * thread itself after something else woke it (waitq_detach)
 */
static void wq_append(waitq_t *wq, thread_t *t) {
    t->wq_next = NULL;
    t->wq_prev = wq->last;
    if(wq->last)
        wq->last->wq_next = t;
    else
        wq->first = t;
    wq->last = t;
    t->wait_on = wq;
}

static void wq_unlink(thread_t *t) {
    waitq_t *wq = t->wait_on;
    t->wait_on = NULL;
    if(wq == NULL)
        return;
    if(t->wq_prev)
        t->wq_prev->wq_next = t->wq_next;
    else
        wq->first = t->wq_next;
    if(t->wq_next)
        t->wq_next->wq_prev = t->wq_prev;
    else
        wq->last = t->wq_prev;
    t->wq_next = t->wq_prev = NULL;
}

void waitq_detach(thread_t *t) {
    waitq_t *wq;
    while((wq = t->wait_on) != NULL) {
        uint64_t f = spin_lock_irqsave(&wq->lock);
        int mine = t->wait_on == wq;    // not moved meanwhile (futex requeue)
        if(mine)
            wq_unlink(t);
        spin_unlock_irqrestore(&wq->lock, f);
        if(mine)
            break;
    }
}

uint32_t waitq_seq(waitq_t *wq) {
    return __atomic_load_n(&wq->wakeups, __ATOMIC_ACQUIRE);
}

/**
 * Sleeps on wq. Called with the interrupts off and, if lock is not NULL, with
 * lock held: it is released once the thread is in the queue (a CPU that
 * changes the condition under lock and wakes wq can't be missed) and taken again
 * before returning. With check_seq, it doesn't sleep if wq was woken since seq
 */
void waitq_reason(const char *what) {
    thread_t *t = get_cur_thread();
    if(t)
        t->wait_what = what;
}

static int sleep_inner(waitq_t *wq, uint64_t timeout_ns, spinlock_t *lock, int check_seq, uint32_t seq,
                       int (*check)(void *), void *arg);

// The reason set by waitq_reason holds for this one sleep
static int do_sleep(waitq_t *wq, uint64_t timeout_ns, spinlock_t *lock, int check_seq, uint32_t seq,
                    int (*check)(void *), void *arg) {
    int r = sleep_inner(wq, timeout_ns, lock, check_seq, seq, check, arg);
    thread_t *t = get_cur_thread();
    if(t)
        t->wait_what = NULL;
    return r;
}

static int sleep_inner(waitq_t *wq, uint64_t timeout_ns, spinlock_t *lock, int check_seq, uint32_t seq,
                       int (*check)(void *), void *arg) {
    thread_t *t = get_cur_thread();
    uint64_t start = clock_ns();
    if(t == NULL || !preemptible()) {
        // No scheduler (boot, or preemption off): wait for an interrupt
        if(check_seq && waitq_seq(wq) != seq)
            return 0;
        if(lock)
            spin_unlock_irqrestore(lock, 0);
        asm volatile("sti; hlt; cli" : : : "memory");
        if(lock)
            spin_lock_irqsave(lock);
        return (timeout_ns && clock_ns() - start >= timeout_ns) ? 1 : 0;
    }
    if(thread_interrupted(t))
        return VFS_EINTR;
    uint64_t f = 0;
    if(wq) {
        f = spin_lock_irqsave(&wq->lock);
        if(check_seq && wq->wakeups != seq) {
            spin_unlock_irqrestore(&wq->lock, f);
            return 0;
        }
        int r = check ? check(arg) : 0;
        if(r) {
            spin_unlock_irqrestore(&wq->lock, f);
            return r;
        }
    }
    t->wake_at = start + (timeout_ns ? timeout_ns : 1);
    t->wait_timeout = timeout_ns != 0;
    t->timed_out = 0;
    if(wq)
        wq_append(wq, t);
    __atomic_store_n(&t->blocked, 1, __ATOMIC_SEQ_CST);
    if(timeout_ns)
        sched_sleep_timeout(t);     // this CPU's timer ends it
    if(wq)
        spin_unlock_irqrestore(&wq->lock, f);
    if(lock)
        spin_unlock_irqrestore(lock, 0);
    // A signal sent before blocked was set found nobody to wake (the sender
    // sets the pending bit, then reads blocked; we set blocked, then read the bits)
    if(thread_interrupted(t))
        sched_unblock(t);
    // The scheduler switches away now and doesn't come back while blocked
    // (the timer is set for the end of the timeout)
    while(t->blocked) {
        sched_yield();
        asm volatile("cli" : : : "memory");
    }
    if(t->wait_on)
        waitq_detach(t);    // woken by a timeout or a signal: still in the list
    if(lock)
        spin_lock_irqsave(lock);
    if(thread_interrupted(t))
        return VFS_EINTR;
    return t->timed_out ? 1 : 0;
}

int waitq_sleep_lock(waitq_t *wq, uint64_t timeout_ns, spinlock_t *lock) {
    return do_sleep(wq, timeout_ns, lock, 0, 0, NULL, NULL);
}

int waitq_sleep_seq(waitq_t *wq, uint32_t seq, uint64_t timeout_ns) {
    return do_sleep(wq, timeout_ns, NULL, 1, seq, NULL, NULL);
}

int waitq_sleep_ns(waitq_t *wq, uint64_t timeout_ns) {
    return do_sleep(wq, timeout_ns, NULL, 0, 0, NULL, NULL);
}

int waitq_sleep(waitq_t *wq, uint32_t timeout_ms) {
    return waitq_sleep_ns(wq, (uint64_t) timeout_ms * NSEC_PER_MSEC);
}

int waitq_sleep_check(waitq_t *wq, uint64_t timeout_ns, int (*check)(void *), void *arg) {
    return do_sleep(wq, timeout_ns, NULL, 0, 0, check, arg);
}

int waitq_sleep_check_lock(waitq_t *wq, uint64_t timeout_ns, spinlock_t *lock, int (*check)(void *), void *arg) {
    return do_sleep(wq, timeout_ns, lock, 0, 0, check, arg);
}

/**
 * Wakes the first n sleepers of wq that match (match NULL: any). A thread in
 * the list that something else woke already leaves it without counting
 */
static int wake(waitq_t *wq, int n, int (*match)(thread_t *, void *), void *arg) {
    __atomic_add_fetch(&wq->wakeups, 1, __ATOMIC_SEQ_CST);
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    int woken = 0;
    thread_t *t = wq->first;
    while(t && woken < n) {
        thread_t *next = t->wq_next;
        if(match == NULL || match(t, arg)) {
            wq_unlink(t);
            woken += sched_unblock(t);
        }
        t = next;
    }
    spin_unlock_irqrestore(&wq->lock, flags);
    return woken;
}

int waitq_wake_n(waitq_t *wq, int n) {
    return wake(wq, n, NULL, NULL);
}

int waitq_wake_match(waitq_t *wq, int n, int (*match)(thread_t *, void *), void *arg) {
    return wake(wq, n, match, arg);
}

int waitq_requeue(waitq_t *from, waitq_t *to, int n, int (*match)(thread_t *, void *), void *arg,
                  void (*moved)(thread_t *, void *), void *moved_arg) {
    // Both locks, the lower address first (the only place holding two)
    waitq_t *a = from < to ? from : to, *b = from < to ? to : from;
    uint64_t fa = spin_lock_irqsave(&a->lock), fb = 0;
    if(b != a)
        fb = spin_lock_irqsave(&b->lock);
    int count = 0;
    thread_t *t = from->first;
    while(t && count < n) {
        thread_t *next = t->wq_next;
        if(match(t, arg)) {
            wq_unlink(t);
            if(t->blocked) {
                wq_append(to, t);
                if(moved)
                    moved(t, moved_arg);
                count++;
            }
        }
        t = next;
    }
    if(b != a)
        spin_unlock_irqrestore(&b->lock, fb);
    spin_unlock_irqrestore(&a->lock, fa);
    return count;
}

void waitq_wake(waitq_t *wq) {
    waitq_wake_n(wq, 0x7FFFFFFF);
}

int waitq_wake_one(waitq_t *wq) {
    return waitq_wake_n(wq, 1);
}

int sleep_ns(uint64_t ns) {
    uint64_t end = clock_ns() + ns;
    uint64_t flags = irq_save();
    int r = 0;
    uint64_t now;
    while((now = clock_ns()) < end) {
        waitq_reason("sleep");
        if((r = waitq_sleep_ns(NULL, end - now)) < 0)
            break;
        r = 0;
    }
    irq_restore(flags);
    return r;
}

int sleep_ms(uint32_t ms) {
    return sleep_ns((uint64_t) ms * NSEC_PER_MSEC);
}
