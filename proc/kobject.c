/*
 * Kernel objects behind handles: references, signals, waiters
 * (include/proc/kobject.h)
 */

#include <proc/kobject.h>
#include <panic.h>

static volatile uint64_t next_koid = 1024;

void kobj_init(kobject_t *o, uint32_t type, const kobject_ops_t *ops, uint32_t signals) {
    o->ops = ops;
    o->type = type;
    o->koid = __atomic_fetch_add(&next_koid, 1, __ATOMIC_RELAXED);
    o->refs = 1;
    o->handles = 0;
    spinlock_init(&o->lock, "kobject");
    o->signals = signals;
    o->observers = NULL;
}

kobject_t *kobj_get(kobject_t *o) {
    if(o)
        __atomic_add_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    return o;
}

void kobj_put(kobject_t *o) {
    if(o == NULL)
        return;
    int left = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    ASSERT(left >= 0);
    if(left == 0) {
        // A waiter holds a reference while it observes, so nobody is listed
        ASSERT(o->observers == NULL);
        if(o->ops && o->ops->destroy)
            o->ops->destroy(o);
    }
}

void kobj_signal(kobject_t *o, uint32_t clear, uint32_t set) {
    uint64_t f = spin_lock_irqsave(&o->lock);
    uint32_t s = (o->signals & ~clear) | set;
    o->signals = s;
    int all = clear == 0 && set == 0;
    // Waking takes each waiter's queue lock (order: object -> waitq)
    for(kobj_observer_t *obs = o->observers; obs; obs = obs->next)
        if(all || (obs->mask & s))
            waitq_wake(&obs->w->wq);
    spin_unlock_irqrestore(&o->lock, f);
}

uint32_t kobj_signals(kobject_t *o) {
    uint32_t s = __atomic_load_n(&o->signals, __ATOMIC_ACQUIRE);
    if(o->ops && o->ops->get_signals)
        s |= o->ops->get_signals(o);
    return s;
}

/*
 * Waiters on objects whose signals are computed (get_signals): poll_notify
 * wakes them all, like the pollers of fs/poll.c
 */
static spinlock_t poll_waiters_lock = SPINLOCK_INIT("kobj poll waiters");
static kobj_waiter_t *poll_waiters;

void kobj_waiter_init(kobj_waiter_t *w) {
    static const waitq_t empty = WAITQ_INIT;
    w->wq = empty;
    w->cancelled = 0;
    w->on_poll = 0;
    w->poll_next = w->poll_prev = NULL;
}

void kobj_waiter_done(kobj_waiter_t *w) {
    if(!w->on_poll)
        return;
    uint64_t f = spin_lock_irqsave(&poll_waiters_lock);
    if(w->poll_prev)
        w->poll_prev->poll_next = w->poll_next;
    else
        poll_waiters = w->poll_next;
    if(w->poll_next)
        w->poll_next->poll_prev = w->poll_prev;
    w->poll_next = w->poll_prev = NULL;
    w->on_poll = 0;
    spin_unlock_irqrestore(&poll_waiters_lock, f);
}

void kobj_observe(kobject_t *o, kobj_observer_t *obs, uint32_t mask, kobj_waiter_t *w,
                  const void *owner, int handle) {
    obs->obj = o;
    obs->mask = mask;
    obs->w = w;
    obs->owner = owner;
    obs->handle = handle;
    obs->cancelled = 0;
    obs->prev = NULL;
    uint64_t f = spin_lock_irqsave(&o->lock);
    obs->next = o->observers;
    if(o->observers)
        o->observers->prev = obs;
    o->observers = obs;
    spin_unlock_irqrestore(&o->lock, f);
    if(o->ops && o->ops->get_signals && !w->on_poll) {
        f = spin_lock_irqsave(&poll_waiters_lock);
        w->poll_prev = NULL;
        w->poll_next = poll_waiters;
        if(poll_waiters)
            poll_waiters->poll_prev = w;
        poll_waiters = w;
        w->on_poll = 1;
        spin_unlock_irqrestore(&poll_waiters_lock, f);
    }
}

void kobj_unobserve(kobj_observer_t *obs) {
    kobject_t *o = obs->obj;
    if(o == NULL)
        return;
    uint64_t f = spin_lock_irqsave(&o->lock);
    if(obs->prev)
        obs->prev->next = obs->next;
    else
        o->observers = obs->next;
    if(obs->next)
        obs->next->prev = obs->prev;
    spin_unlock_irqrestore(&o->lock, f);
    obs->next = obs->prev = NULL;
    obs->obj = NULL;
}

void kobj_cancel_waits(kobject_t *o, const void *owner, int handle) {
    if(owner == NULL || __atomic_load_n(&o->observers, __ATOMIC_ACQUIRE) == NULL)
        return;
    uint64_t f = spin_lock_irqsave(&o->lock);
    for(kobj_observer_t *obs = o->observers; obs; obs = obs->next)
        if(obs->owner == owner && obs->handle == handle) {
            __atomic_store_n(&obs->cancelled, 1, __ATOMIC_RELEASE);
            __atomic_store_n(&obs->w->cancelled, 1, __ATOMIC_RELEASE);
            waitq_wake(&obs->w->wq);
        }
    spin_unlock_irqrestore(&o->lock, f);
}

void kobj_poll_notify(void) {
    if(__atomic_load_n(&poll_waiters, __ATOMIC_ACQUIRE) == NULL)
        return;
    uint64_t f = spin_lock_irqsave(&poll_waiters_lock);
    for(kobj_waiter_t *w = poll_waiters; w; w = w->poll_next)
        waitq_wake(&w->wq);
    spin_unlock_irqrestore(&poll_waiters_lock, f);
}
