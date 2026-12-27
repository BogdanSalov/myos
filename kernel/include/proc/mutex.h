/*
 * Sleeping lock for kernel threads. The owner can take it again (recursive).
 * A thread that waits gives its time slice to the others (the CPU sleeps if
 * nobody else has work). Never take a mutex in an interrupt handler.
 */

#ifndef MUTEX_H
#define MUTEX_H

#include <types.h>
#include <proc/waitq.h>

typedef struct mutex {
    spinlock_t lock;        // the fields below
    volatile int locked;
    volatile int owner;     // pid of the owner thread
    int depth;              // times the owner has taken it
    int waiting;            // threads asleep until it is free
    uint32_t taken;         // times it was taken by another owner than before
    waitq_t wq;             // threads waiting for it
} mutex_t;

#define MUTEX_INIT {SPINLOCK_INIT("mutex"), 0, 0, 0, 0, 0, WAITQ_INIT}

void mutex_lock(mutex_t *m);
void mutex_unlock(mutex_t *m);
int mutex_trylock(mutex_t *m);      // 1: taken
/* The owner has long work: a thread that waits gets the mutex first, then the owner
 * has it again. What it protects may have changed. Nothing if nobody waits, or if the
 * owner has taken it more than once (its caller relies on it) */
void mutex_let_others(mutex_t *m);

/*
 * Short critical sections that interrupt handlers may also touch (heaps, frame
 * bitmap, console buffer): interrupts are disabled, the previous state is restored
 */
uint64_t irq_save();
void irq_restore(uint64_t flags);

#endif
