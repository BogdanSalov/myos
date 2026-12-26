/*
 * Kernel objects behind handles: references, signals, waiters
 * (kernel/include/proc/kobject.h)
 */

#include <proc/kobject.h>
#include <mm/kheap.h>
#include <shared/string.h>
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
    "subject", "device", "irq", "dma", "aspace",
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
    spinlock_init(&o->lock, "kobject");
    o->signals = signals;
    o->observers = NULL;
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

void kobj_put(kobject_t *o) {
    if(o == NULL)
        return;
    int left = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    ASSERT(left >= 0);
    if(left == 0) {
        // A waiter holds a reference while it observes, so nobody is listed
        ASSERT(o->observers == NULL);
        unlist(o);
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

uint32_t kobj_take_signals(kobject_t *o, uint32_t mask) {
    uint64_t f = spin_lock_irqsave(&o->lock);
    uint32_t got = o->signals & mask;
    o->signals &= ~got;
    spin_unlock_irqrestore(&o->lock, f);
    return got;
}

uint32_t kobj_signals(kobject_t *o) {
    uint32_t s = __atomic_load_n(&o->signals, __ATOMIC_ACQUIRE);
    if(o->ops && o->ops->get_signals)
        s |= o->ops->get_signals(o);
    return s;
}

/*
 * Waiters on objects whose signals are computed (get_signals): poll_notify
 * wakes them all, like the pollers of kernel/fs/poll.c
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

// A reference to a listed object unless its last one is already gone (all_lock held)
static kobject_t *get_listed(kobject_t *o) {
    int r = __atomic_load_n(&o->refs, __ATOMIC_RELAXED);
    while(r > 0)
        if(__atomic_compare_exchange_n(&o->refs, &r, r + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return o;
    return NULL;
}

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
        lines[n].o = get_listed(o);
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
