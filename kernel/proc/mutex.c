/*
 * Sleeping lock (kernel/include/proc/mutex.h)
 */

#include <proc/mutex.h>
#include <proc/sched.h>
#include <drivers/io.h>
#include <proc/spinlock.h>

uint64_t irq_save() {
    uint64_t flags;
    asm volatile("pushfq; popq %0; cli" : "=r" (flags) : : "memory");
    return flags;
}

void irq_restore(uint64_t flags) {
    if(flags & 0x200)
        asm volatile("sti" : : : "memory");
}

// The owner is a thread (its tid), not a process: threads of one process
// exclude each other
static int current_pid() {
    thread_t *t = get_cur_thread();
    if(t == NULL)
        return 0;   // before the scheduler starts
    return t->pid;
}

void mutex_lock(mutex_t *m) {
    assert_no_spinlocks("mutex_lock");
    int pid = current_pid();
    while(1) {
        uint64_t flags = spin_lock_irqsave(&m->lock);
        if(!m->locked) {
            m->locked = 1;
            m->owner = pid;
            m->depth = 1;
            m->taken++;
            spin_unlock_irqrestore(&m->lock, flags);
            return;
        }
        if(m->owner == pid) {
            m->depth++;
            spin_unlock_irqrestore(&m->lock, flags);
            return;
        }
        // Sleep until the owner unlocks it (a killed thread can't sleep: it waits its turn)
        waitq_reason("mutex");
        m->waiting++;
        thread_t *t = get_cur_thread();
        if(t)
            t->wait_mutex = m;
        int r = waitq_sleep_lock(&m->wq, 0, &m->lock);
        if(t)
            t->wait_mutex = NULL;
        m->waiting--;
        spin_unlock_irqrestore(&m->lock, flags);
        if(r < 0)
            sched_yield();
    }
}

int mutex_trylock(mutex_t *m) {
    int pid = current_pid();
    uint64_t flags = spin_lock_irqsave(&m->lock);
    int taken = !m->locked || m->owner == pid;
    if(taken) {
        m->taken += !m->locked;
        m->depth = m->locked ? m->depth + 1 : 1;
        m->locked = 1;
        m->owner = pid;
    }
    spin_unlock_irqrestore(&m->lock, flags);
    return taken;
}

void mutex_unlock(mutex_t *m) {
    uint64_t flags = spin_lock_irqsave(&m->lock);
    if(m->locked && --m->depth <= 0) {
        m->depth = 0;
        m->owner = 0;
        m->locked = 0;
        waitq_wake(&m->wq);
    }
    spin_unlock_irqrestore(&m->lock, flags);
}

void mutex_let_others(mutex_t *m) {
    uint64_t flags = spin_lock_irqsave(&m->lock);
    int others = m->waiting > 0 && m->depth == 1;
    uint32_t taken = m->taken;
    spin_unlock_irqrestore(&m->lock, flags);
    if(!others)
        return;
    mutex_unlock(m);
    // Taken again at once, the threads woken now would find it locked every time
    for(int i = 0; i < 5 && *(volatile uint32_t *) &m->taken == taken; i++)
        sleep_ms(1);
    mutex_lock(m);
}
