#ifndef SPINLOCK_H
#define SPINLOCK_H

#include <types.h>

/*
 * Spinlocks (kernel/proc/spinlock.c): short critical sections shared by the CPUs and by
 * the interrupt handlers. The waiting CPU spins (pause), so the holder must not
 * sleep, nor wait for anything slow.
 *
 *   uint64_t f = spin_lock_irqsave(&lock);    // interrupts off on this CPU
 *   ...
 *   spin_unlock_irqrestore(&lock, f);
 *
 * spin_lock/spin_unlock leave the interrupts as they are and turn preemption
 * off: only for locks no interrupt handler takes (or with the interrupts off).
 * A recursive lock (RSPINLOCK_INIT) can be taken again by the CPU that holds it
 * (the scheduler lock: the scheduler calls functions that take it).
 *
 * Checks: a CPU that takes a non recursive lock twice, a lock held for more
 * than 5 seconds, and sleeping while holding one stop the kernel with a panic
 */
typedef struct spinlock {
    volatile uint32_t locked;
    volatile int owner;         // CPU id, -1 when free
    int depth;                  // recursive locks: times taken
    int recursive;
    const char *name;
    void *where;                // return address of the code that took it
} spinlock_t;

#define SPINLOCK_INIT(n)    {0, -1, 0, 0, (n), 0}
#define RSPINLOCK_INIT(n)   {0, -1, 0, 1, (n), 0}

void spinlock_init(spinlock_t *l, const char *name);
uint64_t spin_lock_irqsave(spinlock_t *l);
void spin_unlock_irqrestore(spinlock_t *l, uint64_t flags);
void spin_lock(spinlock_t *l);
void spin_unlock(spinlock_t *l);
int spin_trylock_irqsave(spinlock_t *l, uint64_t *flags);   // 1 if taken
int spin_held(spinlock_t *l);       // by this CPU

// Sleeping or waiting for a mutex with a spinlock held is a bug
void assert_no_spinlocks(const char *where);

#endif
