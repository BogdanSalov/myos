/*
 * Kernel objects behind handles: references, signals, observers, waiting
 * (kernel/include/proc/kobject.h)
 */

#include <proc/kobject.h>
#include <proc/handle.h>
#include <proc/mutex.h>
#include <mm/kheap.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <panic.h>

static volatile uint64_t next_koid = 1024;

// Every live object, for /proc/kobjects (a leaf lock). An object is listed
// from kobj_init until its last reference goes, before destroy
static spinlock_t all_lock = SPINLOCK_INIT("kobject list");
static kobject_t *all_first;
static int all_count;
static uint64_t created[KOBJ_TYPES];
static int live[KOBJ_TYPES];

static const char *type_names[KOBJ_TYPES] = {
    "none", "event", "timer", "channel", "vmo", "fd", "process", "thread", "surface",
    "subject", "device", "irq", "dma", "port", "counter", "aspace",
};

const char *kobj_type_name(uint32_t type) {
    return type < KOBJ_TYPES ? type_names[type] : "?";
}

void kobj_init(kobject_t *o, uint32_t type, const kobject_ops_t *ops, uint32_t signals) {
    o->ops = ops;
    o->type = type;
    o->koid = __atomic_fetch_add(&next_koid, 1, __ATOMIC_RELAXED);
    o->refs = 1;
    o->handles = 0;
    spinlock_init(&o->src.lock, "kobject");
    o->src.observers = NULL;
    o->signals = signals;
    uint32_t ti = type < KOBJ_TYPES ? type : 0;
    uint64_t f = spin_lock_irqsave(&all_lock);
    o->all_prev = NULL;
    o->all_next = all_first;
    if(all_first)
        all_first->all_prev = o;
    all_first = o;
    all_count++;
    created[ti]++;
    live[ti]++;
    spin_unlock_irqrestore(&all_lock, f);
}

// Off the list of live objects (its last reference is gone)
static void unlist(kobject_t *o) {
    uint64_t f = spin_lock_irqsave(&all_lock);
    if(o->all_prev)
        o->all_prev->all_next = o->all_next;
    else
        all_first = o->all_next;
    if(o->all_next)
        o->all_next->all_prev = o->all_prev;
    o->all_next = o->all_prev = NULL;
    all_count--;
    live[o->type < KOBJ_TYPES ? o->type : 0]--;
    spin_unlock_irqrestore(&all_lock, f);
}

kobject_t *kobj_get(kobject_t *o) {
    if(o)
        __atomic_add_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    return o;
}

kobject_t *kobj_tryget(kobject_t *o) {
    int r = __atomic_load_n(&o->refs, __ATOMIC_RELAXED);
    while(r > 0)
        if(__atomic_compare_exchange_n(&o->refs, &r, r + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return o;
    return NULL;
}

/* ---- Observers ---- */

static sigsrc_t *source_of(kobject_t *o) {
    return o->ops && o->ops->source ? o->ops->source(o) : &o->src;
}

// src->lock held
static void unlink_observer(sigsrc_t *src, kobj_observer_t *obs) {
    if(obs->prev)
        obs->prev->next = obs->next;
    else
        src->observers = obs->next;
    if(obs->next)
        obs->next->prev = obs->prev;
    obs->next = obs->prev = NULL;
    obs->src = NULL;
    if(obs->ops->detached)
        obs->ops->detached(obs);
}

// src->lock held
static void notify_locked(sigsrc_t *src, uint32_t may_set) {
    for(kobj_observer_t *obs = src->observers; obs; obs = obs->next)
        if(obs->mask & may_set)
            obs->ops->notify(obs, may_set);
}

void sigsrc_notify(sigsrc_t *src, uint32_t may_set) {
    // The change is visible before the list is looked at; kobj_observe has the
    // other half: listed first, then the state is looked at
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if(__atomic_load_n(&src->observers, __ATOMIC_RELAXED) == NULL)
        return;
    uint64_t f = spin_lock_irqsave(&src->lock);
    notify_locked(src, may_set);
    spin_unlock_irqrestore(&src->lock, f);
}

void kobj_observe(kobject_t *o, kobj_observer_t *obs) {
    sigsrc_t *src = source_of(o);
    obs->obj = o;
    obs->prev = NULL;
    uint64_t f = spin_lock_irqsave(&src->lock);
    obs->src = src;
    obs->next = src->observers;
    if(src->observers)
        src->observers->prev = obs;
    src->observers = obs;
    spin_unlock_irqrestore(&src->lock, f);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

int kobj_unobserve(kobj_observer_t *obs) {
    sigsrc_t *src = source_of(obs->obj);
    uint64_t f = spin_lock_irqsave(&src->lock);
    int listed = obs->src != NULL;
    if(listed)
        unlink_observer(src, obs);
    spin_unlock_irqrestore(&src->lock, f);
    return listed;
}

void kobj_observe_mask(kobj_observer_t *obs, uint32_t mask) {
    sigsrc_t *src = source_of(obs->obj);
    uint64_t f = spin_lock_irqsave(&src->lock);
    obs->mask = mask;
    spin_unlock_irqrestore(&src->lock, f);
}

/**
 * Takes out the observers of o: with owner those made through its handle
 * (and whose closed() agrees), without all of them (o is going away). A source can
 * be shared by several objects (two opens of one terminal): only o's are looked at
 */
static void detach_observers(kobject_t *o, const void *owner, int handle) {
    sigsrc_t *src = source_of(o);
    if(__atomic_load_n(&src->observers, __ATOMIC_ACQUIRE) == NULL)
        return;
    kobj_observer_t *gone = NULL;
    uint64_t f = spin_lock_irqsave(&src->lock);
    for(kobj_observer_t *obs = src->observers, *next; obs; obs = next) {
        next = obs->next;
        if(obs->obj != o || (owner && (obs->owner != owner || obs->handle != handle || !obs->ops->closed(obs))))
            continue;
        // A waiting thread holds a reference while it observes
        ASSERT(obs->ops->detached != NULL);
        unlink_observer(src, obs);
        obs->next = gone;
        gone = obs;
    }
    spin_unlock_irqrestore(&src->lock, f);
    while(gone) {
        kobj_observer_t *next = gone->next;
        gone->ops->release(gone);
        gone = next;
    }
}

void kobj_cancel_waits(kobject_t *o, const void *owner, int handle) {
    if(owner)
        detach_observers(o, owner, handle);
}

void kobj_put(kobject_t *o) {
    if(o == NULL)
        return;
    int left = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    ASSERT(left >= 0);
    if(left == 0) {
        detach_observers(o, NULL, 0);
        unlist(o);
        if(o->ops && o->ops->destroy)
            o->ops->destroy(o);
    }
}

/* ---- Signals ---- */

void kobj_signal(kobject_t *o, uint32_t clear, uint32_t set) {
    uint64_t f = spin_lock_irqsave(&o->src.lock);
    o->signals = (o->signals & ~clear) | set;
    if(set)
        notify_locked(&o->src, set);
    spin_unlock_irqrestore(&o->src.lock, f);
}

uint32_t kobj_take_signals(kobject_t *o, uint32_t mask) {
    uint64_t f = spin_lock_irqsave(&o->src.lock);
    uint32_t got = o->signals & mask;
    o->signals &= ~got;
    spin_unlock_irqrestore(&o->src.lock, f);
    return got;
}

uint32_t kobj_signals(kobject_t *o) {
    uint32_t s = __atomic_load_n(&o->signals, __ATOMIC_ACQUIRE);
    if(o->ops && o->ops->get_signals)
        s |= o->ops->get_signals(o);
    return s;
}

/* ---- Waiting ---- */

typedef struct kobj_waiter {
    waitq_t wq;
    volatile int cancelled;         // the handle of one of its items was closed
} kobj_waiter_t;

static kobj_wait_item_t *item_of(kobj_observer_t *obs) {
    return (kobj_wait_item_t *) ((uint8_t *) obs - __builtin_offsetof(kobj_wait_item_t, obs));
}

static void wait_notify(kobj_observer_t *obs, uint32_t may_set) {
    (void) may_set;
    waitq_wake(&item_of(obs)->w->wq);
}

static int wait_closed(kobj_observer_t *obs) {
    kobj_wait_item_t *it = item_of(obs);
    __atomic_store_n(&it->cancelled, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&it->w->cancelled, 1, __ATOMIC_RELEASE);
    waitq_wake(&it->w->wq);
    return 0;       // the thread takes it out
}

static const kobj_observer_ops_t wait_ops = {
    .notify = wait_notify,
    .closed = wait_closed,
};

int kobj_wait(kobj_wait_item_t *items, int n, int64_t timeout_ns, const char *what) {
    static const waitq_t empty = WAITQ_INIT;
    uint64_t deadline = timeout_ns > 0 ? clock_ns() + (uint64_t) timeout_ns : 0;
    kobj_waiter_t w = { empty, 0 };
    int observing = 0;
    int ret;
    for(int i = 0; i < n; i++)
        items[i].cancelled = 0;
    while(1) {
        uint32_t seq = waitq_seq(&w.wq);
        int count = 0;
        for(int i = 0; i < n; i++) {
            items[i].pending = kobj_signals(items[i].obj);
            if(items[i].pending & items[i].mask)
                count++;
        }
        if(__atomic_load_n(&w.cancelled, __ATOMIC_ACQUIRE)) {
            for(int i = 0; i < n; i++)
                if(__atomic_load_n(&items[i].cancelled, __ATOMIC_ACQUIRE))
                    items[i].pending |= H_SIGNAL_HANDLE_CLOSED;
            ret = -ECANCELED;
            break;
        }
        if(count) {
            ret = count;
            break;
        }
        if(timeout_ns == 0) {
            ret = -ETIMEDOUT;
            break;
        }
        // Listed before the next check, so no signal after it is missed
        if(!observing) {
            for(int i = 0; i < n; i++) {
                kobj_wait_item_t *it = &items[i];
                it->w = &w;
                it->obs = (kobj_observer_t) { .ops = &wait_ops, .mask = it->mask, .owner = it->owner,
                                              .handle = it->handle };
                kobj_observe(it->obj, &it->obs);
            }
            observing = 1;
            // A handle closed before its observer was listed: the closer
            // found nobody to cancel, so cancel here
            for(int i = 0; i < n; i++)
                if(items[i].owner && !handle_is_open((struct proc *) items[i].owner, items[i].handle, items[i].obj))
                    items[i].cancelled = w.cancelled = 1;
            continue;
        }
        uint64_t left = 0;
        if(deadline) {
            uint64_t now = clock_ns();
            if(now >= deadline) {
                ret = -ETIMEDOUT;
                break;
            }
            left = deadline - now;
        }
        uint64_t f = irq_save();
        waitq_reason(what);
        int r = waitq_sleep_seq(&w.wq, seq, left);
        irq_restore(f);
        if(r < 0) {
            ret = -EINTR;
            break;
        }
    }
    if(observing)
        for(int i = 0; i < n; i++)
            kobj_unobserve(&items[i].obs);
    return ret;
}

int kobj_wait_signal(kobject_t *o, uint32_t mask, int64_t timeout_ns, const char *what) {
    kobj_wait_item_t it = { .obj = o, .mask = mask };
    int r = kobj_wait(&it, 1, timeout_ns, what);
    return r > 0 ? 0 : r;
}

void kobj_describe(kobject_t *o, kobj_desc_t *d) {
    memset(d, 0, sizeof(*d));
    if(o->ops && o->ops->describe)
        o->ops->describe(o, d);
    d->info[sizeof(d->info) - 1] = 0;
}

typedef struct {
    kobject_t *o;               // a reference of ours, NULL: it was going away
    uint64_t koid;
    uint32_t type;
    uint32_t signals;
    int refs, handles;
} obj_line_t;

void kobj_text(textbuf_t *t) {
    uint64_t c[KOBJ_TYPES];
    int l[KOBJ_TYPES];
    // Copied under the lock (no allocation there) with a reference each,
    // described and printed without it (describe may take other locks)
    uint64_t f = spin_lock_irqsave(&all_lock);
    int want = all_count + 16;
    spin_unlock_irqrestore(&all_lock, f);
    obj_line_t *lines = kmalloc(want * sizeof(obj_line_t));
    int n = 0, total;
    f = spin_lock_irqsave(&all_lock);
    memcpy(c, created, sizeof(c));
    memcpy(l, live, sizeof(l));
    total = all_count;
    for(kobject_t *o = all_first; o && lines && n < want; o = o->all_next) {
        lines[n].o = kobj_tryget(o);
        lines[n].koid = o->koid;
        lines[n].type = o->type;
        lines[n].signals = __atomic_load_n(&o->signals, __ATOMIC_RELAXED);
        lines[n].refs = __atomic_load_n(&o->refs, __ATOMIC_RELAXED) - (lines[n].o != NULL);
        lines[n].handles = __atomic_load_n(&o->handles, __ATOMIC_RELAXED);
        n++;
    }
    spin_unlock_irqrestore(&all_lock, f);

    tb_printf(t, "Type     Live    Created\n");
    for(int i = 1; i < KOBJ_TYPES; i++)
        tb_printf(t, "%-8s %-7d %lu\n", type_names[i], l[i], (unsigned long) c[i]);
    tb_printf(t, "total    %d\n\n", total);
    tb_printf(t, "Koid     Type     Refs  Handles Signals    Peer     Info\n");
    // Oldest first (the list has the newest at the head); whole lines only
    int i;
    for(i = n - 1; i >= 0 && t->len + 160 < t->cap; i--) {
        obj_line_t *x = &lines[i];
        kobj_desc_t d;
        memset(&d, 0, sizeof(d));
        if(x->o)
            kobj_describe(x->o, &d);
        char peer[24];
        if(d.peer)
            snprintf(peer, sizeof(peer), "%lu", (unsigned long) d.peer);
        else
            strcpy(peer, "-");
        tb_printf(t, "%-8lu %-8s %-5d %-7d 0x%08x %-8s %s\n", (unsigned long) x->koid, kobj_type_name(x->type),
                  x->refs, x->handles, x->signals, peer, d.info);
    }
    if(i >= 0 || n < total)
        tb_printf(t, "... %d more\n", i + 1 + (total - n));
    // The last reference may go here (no locks held)
    for(int j = 0; j < n; j++)
        kobj_put(lines[j].o);
    kfree(lines);
}
