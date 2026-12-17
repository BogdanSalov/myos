/*
 * Spinlocks (kernel/include/proc/spinlock.h)
 */

#include <proc/spinlock.h>
#include <proc/mutex.h>
#include <proc/atomic.h>
#include <arch/x86_64/percpu.h>
#include <arch/x86_64/clock.h>
#include <panic.h>

extern volatile int panic_cpu;

void spinlock_init(spinlock_t *l, const char *name) {
    l->locked = 0;
    l->owner = -1;
    l->depth = 0;
    l->recursive = 0;
    l->name = name;
    l->where = 0;
}

static void acquire(spinlock_t *l, void *where) {
    cpu_t *c = this_cpu();
    // After a panic its CPU prints without locks (the others are stopped)
    if(panic_cpu >= 0 && panic_cpu == c->id)
        return;
    if(l->locked && l->owner == c->id) {
        if(l->recursive) {
            l->depth++;
            c->locks_held++;
            return;
        }
        panic("spinlock \"%s\" taken twice by CPU %d (first at %p, again at %p)", l->name, c->id, l->where, where);
    }
    uint64_t start = 0, limit = tsc_hz() ? tsc_hz() * 5 : 0;
    uint32_t spins = 0;
    while(__atomic_exchange_n(&l->locked, 1, __ATOMIC_ACQUIRE)) {
        while(l->locked) {
            cpu_relax();
            if(c->tlb_pending)
                tlb_poll();     // the holder may be waiting for our TLB flush
            if(++spins < 4096)
                continue;
            spins = 0;
            // Held for 5 seconds: a lost unlock or a deadlock
            uint64_t now = rdtsc();
            if(start == 0)
                start = now;
            else if(limit && now - start > limit)
                panic("spinlock \"%s\" held for 5 s by CPU %d (taken at %p); CPU %d waits at %p",
                      l->name, l->owner, l->where, c->id, where);
        }
    }
    l->owner = c->id;
    l->where = where;
    l->depth = 1;
    c->locks_held++;
}

static void release(spinlock_t *l) {
    cpu_t *c = this_cpu();
    if(l->owner != c->id)
        return;     // not taken (panic mode)
    c->locks_held--;
    if(l->recursive && --l->depth > 0)
        return;
    l->owner = -1;
    l->where = 0;
    __atomic_store_n(&l->locked, 0, __ATOMIC_RELEASE);
}

uint64_t spin_lock_irqsave(spinlock_t *l) {
    uint64_t flags = irq_save();
    acquire(l, __builtin_return_address(0));
    return flags;
}

void spin_unlock_irqrestore(spinlock_t *l, uint64_t flags) {
    release(l);
    irq_restore(flags);
}

void spin_lock(spinlock_t *l) {
    preempt_disable();
    acquire(l, __builtin_return_address(0));
}

void spin_unlock(spinlock_t *l) {
    release(l);
    preempt_enable();
}

int spin_trylock_irqsave(spinlock_t *l, uint64_t *flags) {
    *flags = irq_save();
    cpu_t *c = this_cpu();
    if(l->locked && l->owner == c->id && l->recursive) {
        l->depth++;
        c->locks_held++;
        return 1;
    }
    if(__atomic_exchange_n(&l->locked, 1, __ATOMIC_ACQUIRE)) {
        irq_restore(*flags);
        return 0;
    }
    l->owner = c->id;
    l->where = __builtin_return_address(0);
    l->depth = 1;
    c->locks_held++;
    return 1;
}

int spin_held(spinlock_t *l) {
    return l->locked && l->owner == this_cpu_read(id);
}

void assert_no_spinlocks(const char *where) {
    // One read: a CPU that holds a spinlock doesn't switch, so the count is ours
    int held = this_cpu_read(locks_held);
    if(held > 0 && panic_cpu < 0)
        panic("%s with %d spinlock%s held (CPU %d)", where, held, held == 1 ? "" : "s", this_cpu_read(id));
}
