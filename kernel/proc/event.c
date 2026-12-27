/*
 * Events (kernel/include/shared/handle.h): an object that is only its signals, and the
 * subscriptions that set them when something happens to another object.
 *
 * A subscription is an observer (kobject.h) in the list of the object's signal
 * source, so everything that calls sigsrc_notify or kobj_signal can be subscribed
 * to. It sets its signals in the event, and there they stay until the program
 * clears them: the event is the memory of what happened while nobody waited.
 *
 * Like a port's binding a subscription holds no reference to the object it watches,
 * and it goes with the handle it was made through. It holds one to its event.
 *
 * Locks: src->lock of the object -> src->lock of the event -> who waits for that
 * (a waitq, port->lock); src->lock of the object -> event->lock (the list). An event
 * that has subscriptions can't be subscribed to, nor can a port: no circles.
 */

#include <proc/event.h>
#include <proc/handle.h>
#include <proc/kobject.h>
#include <proc/mutex.h>
#include <proc/port.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>

typedef struct subscription {
    kobj_observer_t obs;            // first; owner and handle: who it is
    struct event *event;            // a reference
    uint32_t set;                   // the signals the event gets
    volatile int refs;              // one while attached
    struct subscription *next, *prev;
} subscription_t;

typedef struct event {
    kobject_t obj;
    spinlock_t lock;                // all below
    subscription_t *subs;
    int count;
    int closed;                     // no handle is left
} event_t;

// One thread at a time makes or ends subscriptions: the check for circles stays true
static mutex_t subscribe_lock = MUTEX_INIT;

/* ---- Subscriptions ---- */

static void sub_put(subscription_t *s) {
    if(__atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL))
        return;
    event_t *e = s->event;
    kfree(s);
    kobj_put(&e->obj);
}

static void sub_notify(kobj_observer_t *obs, uint32_t may_set) {
    (void) may_set;
    subscription_t *s = (subscription_t *) obs;
    kobj_signal(&s->event->obj, 0, s->set);
}

static int sub_closed(kobj_observer_t *obs) {
    (void) obs;
    return 1;
}

static void sub_detached(kobj_observer_t *obs) {
    subscription_t *s = (subscription_t *) obs;
    event_t *e = s->event;
    uint64_t f = spin_lock_irqsave(&e->lock);
    if(s->prev)
        s->prev->next = s->next;
    else
        e->subs = s->next;
    if(s->next)
        s->next->prev = s->prev;
    e->count--;
    spin_unlock_irqrestore(&e->lock, f);
}

static void sub_release(kobj_observer_t *obs) {
    sub_put((subscription_t *) obs);
}

static const kobj_observer_ops_t sub_ops = {
    .notify = sub_notify,
    .closed = sub_closed,
    .detached = sub_detached,
    .release = sub_release,
};

// Ends s (the caller has a reference to it and to the object it watches)
static void sub_remove(subscription_t *s) {
    if(kobj_unobserve(&s->obs))
        sub_put(s);
}

// The one made through handle id of owner to o, referenced
static subscription_t *find(event_t *e, kobject_t *o, const void *owner, int id) {
    uint64_t f = spin_lock_irqsave(&e->lock);
    subscription_t *s = e->subs;
    while(s && (s->obs.obj != o || s->obs.owner != owner || s->obs.handle != id))
        s = s->next;
    if(s)
        __atomic_add_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
    spin_unlock_irqrestore(&e->lock, f);
    return s;
}

/* ---- The event ---- */

// Nobody can see the signals any more: the subscriptions go, and with them their
// references to the event
static void event_close(kobject_t *o) {
    event_t *e = (event_t *) o;
    subscription_t *s;
    do {
        kobject_t *watched = NULL;
        mutex_lock(&subscribe_lock);
        uint64_t f = spin_lock_irqsave(&e->lock);
        e->closed = 1;
        s = e->subs;
        // An object that is just dying detaches s itself
        while(s && (watched = kobj_tryget(s->obs.obj)) == NULL)
            s = s->next;
        if(s)
            __atomic_add_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
        spin_unlock_irqrestore(&e->lock, f);
        if(s) {
            sub_remove(s);
            sub_put(s);
        }
        mutex_unlock(&subscribe_lock);
        kobj_put(watched);      // the last reference may go here, and close other events
    } while(s);
}

static void event_destroy(kobject_t *o) {
    kfree(o);
}

static void event_describe(kobject_t *o, kobj_desc_t *d) {
    int n = __atomic_load_n(&((event_t *) o)->count, __ATOMIC_RELAXED);
    if(n)
        snprintf(d->info, sizeof(d->info), "subscriptions=%d", n);
}

static const kobject_ops_t event_ops = {
    .name = "event",
    .destroy = event_destroy,
    .on_zero_handles = event_close,
    .user_signals = H_SIGNAL_SIGNALED,
    .describe = event_describe,
};

static int is_subscribed_to(kobject_t *o) {
    uint64_t f = spin_lock_irqsave(&o->src.lock);
    kobj_observer_t *obs = o->src.observers;
    while(obs && obs->ops != &sub_ops)
        obs = obs->next;
    spin_unlock_irqrestore(&o->src.lock, f);
    return obs != NULL;
}

// subscribe_lock held: e subscribed to o would tell itself, or could
static int makes_circle(event_t *e, kobject_t *o) {
    if(port_behind(o) || o == &e->obj || is_subscribed_to(&e->obj))
        return 1;
    return o->type == H_TYPE_EVENT && __atomic_load_n(&((event_t *) o)->subs, __ATOMIC_ACQUIRE) != NULL;
}

static int subscribe(event_t *e, kobject_t *o, process_t *owner, int id, uint32_t signals, uint32_t set) {
    if(makes_circle(e, o))
        return -ELOOP;
    subscription_t *s = kmalloc(sizeof(subscription_t));
    if(s == NULL)
        return -ENOMEM;
    memset(s, 0, sizeof(*s));
    s->obs = (kobj_observer_t) { .ops = &sub_ops, .obj = o, .mask = signals, .owner = owner, .handle = id };
    s->event = (event_t *) kobj_get(&e->obj);
    s->set = set;
    s->refs = 2;                // attached, and ours
    subscription_t *old = find(e, o, owner, id);
    uint64_t f = spin_lock_irqsave(&e->lock);
    int closed = e->closed;
    if(!closed) {
        s->next = e->subs;
        if(s->next)
            s->next->prev = s;
        e->subs = s;
        e->count++;
    }
    spin_unlock_irqrestore(&e->lock, f);
    int r = closed ? -EBADF : 0;
    if(closed)
        sub_put(s);
    else
        kobj_observe(o, &s->obs);
    // After the new one is there: nothing is missed between the two
    if(old) {
        sub_remove(old);
        sub_put(old);
    }
    // The handle was closed before the closer could find the subscription
    if(r == 0 && !handle_is_open(owner, id, o)) {
        sub_remove(s);
        r = -EBADF;
    }
    sub_put(s);
    return r;
}

/* ---- System calls ---- */

uint64_t sys_event_create(uint64_t flags) {
    if(flags)
        return (uint64_t) -EINVAL;
    event_t *e = kmalloc(sizeof(event_t));
    if(e == NULL)
        return (uint64_t) -ENOMEM;
    memset(e, 0, sizeof(*e));
    spinlock_init(&e->lock, "event");
    kobj_init(&e->obj, H_TYPE_EVENT, &event_ops, 0);
    int h = handle_create(get_cur_proc(), &e->obj, H_RIGHTS_EVENT);
    kobj_put(&e->obj);
    return (uint64_t) (int64_t) h;
}

// The event of handle ev and the object of handle h, both referenced
static int get_both(uint64_t ev, uint64_t h, uint32_t need, kobject_t **e, kobject_t **o) {
    process_t *me = get_cur_proc();
    int r = handle_get(me, (int) ev, H_TYPE_EVENT, H_RIGHT_SIGNAL, e, NULL);
    if(r == 0 && (r = handle_get(me, (int) h, 0, need, o, NULL)) < 0)
        kobj_put(*e);
    return r;
}

uint64_t sys_event_subscribe(uint64_t ev, uint64_t h, uint64_t signals, uint64_t set) {
    uint32_t want = (uint32_t) signals;
    if(want == 0 || set == 0 || (set & ~(uint64_t) (H_SIGNAL_SIGNALED | H_SIGNAL_USER_ALL)))
        return (uint64_t) -EINVAL;
    kobject_t *e, *o;
    int r = get_both(ev, h, H_RIGHT_WAIT, &e, &o);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    if(want & H_SIGNAL_NEWS & ~(o->ops->news ? o->ops->news(o) : 0)) {
        r = -ENOSYS;            // better than an event that never comes
    } else {
        mutex_lock(&subscribe_lock);
        r = subscribe((event_t *) e, o, get_cur_proc(), (int) h, want, (uint32_t) set);
        mutex_unlock(&subscribe_lock);
        // A state that is there already counts
        if(r == 0 && (kobj_signals(o) & want))
            kobj_signal(e, 0, (uint32_t) set);
    }
    kobj_put(o);
    kobj_put(e);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_event_unsubscribe(uint64_t ev, uint64_t h) {
    kobject_t *e, *o;
    int r = get_both(ev, h, 0, &e, &o);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    mutex_lock(&subscribe_lock);
    subscription_t *s = find((event_t *) e, o, get_cur_proc(), (int) h);
    mutex_unlock(&subscribe_lock);
    if(s) {
        sub_remove(s);
        sub_put(s);
    }
    kobj_put(o);
    kobj_put(e);
    return (uint64_t) (int64_t) (s ? 0 : -ENOENT);
}
