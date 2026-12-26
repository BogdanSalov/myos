/*
 * Ports: many objects watched with one wait (kernel/include/shared/handle.h).
 *
 * A binding is an observer (kobject.h) in the list of its object's signal
 * source. When the object tells that something may have changed, the binding goes
 * to the end of the port's queue and one waiting thread wakes. The thread
 * takes the queue in order and only then asks each object for its signals, so
 * the work of a wait depends on how much happened, not on how much is bound:
 *   - nothing of the binding's signals is set any more: it is dropped, the
 *     next change queues it again;
 *   - by default (level) a reported binding goes to the end of the queue, for
 *     the next wait to look at it again; EDGE: it waits for the next change;
 *     ONCE: it is off until it is bound again.
 *
 * A binding holds no reference to its object, so a port never keeps a file or
 * a channel open. It is detached when the object dies or its handle is closed.
 *
 * Locks: src->lock of the object -> port->lock (queue and table, any context).
 * port->scan is a mutex: one thread looks through the queue or changes bindings
 * at a time. Objects are never let go under it: that may close files. The
 * lock order of a port bound to a port is the binding order, which has no
 * cycles (check_nesting).
 */

#include <proc/port.h>
#include <proc/handle.h>
#include <proc/mutex.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/waitq.h>
#include <fs/objfile.h>
#include <arch/x86_64/clock.h>
#include <mm/kheap.h>
#include <mm/uaccess.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <panic.h>

#define BUCKETS         32
#define SCAN_BATCH      32      // objects looked at before their references are dropped

typedef struct item {
    struct item *next, *prev;
    int queued;
    int user;                   // of a user_packet_t, else of a binding_t
} item_t;

typedef struct binding {
    kobj_observer_t obs;        // first; owner and handle: who it is
    item_t item;
    port_t *port;               // a reference
    port_t *sub;                // the port behind the object, NULL: not a port
    struct binding *hnext;
    uint64_t key;
    uint32_t options;
    int armed;                  // ONCE: 0 after it was reported
    int gone;                   // detached
    volatile int refs;          // one while attached
} binding_t;

typedef struct user_packet {
    item_t item;
    uint64_t key;
    uint64_t data[2];
} user_packet_t;

struct port {
    kobject_t obj;
    mutex_t scan;
    spinlock_t lock;            // all below
    item_t *first, *last;       // what may be ready
    int nitems, nuser;
    binding_t *table[BUCKETS];
    int nbound;
    volatile int closed;        // no handle is left
    waitq_t wq;                 // threads in port_wait
};

static mutex_t nest_lock = MUTEX_INIT;      // binding ports to ports

static const kobj_observer_ops_t binding_ops;

/* ---- The queue (p->lock held) ---- */

static void enqueue(port_t *p, item_t *it, int at_front) {
    it->next = at_front ? p->first : NULL;
    it->prev = at_front ? NULL : p->last;
    if(it->next)
        it->next->prev = it;
    else
        p->last = it;
    if(it->prev)
        it->prev->next = it;
    else
        p->first = it;
    it->queued = 1;
    p->nitems++;
}

static void dequeue(port_t *p, item_t *it) {
    if(!it->queued)
        return;
    if(it->prev)
        it->prev->next = it->next;
    else
        p->first = it->next;
    if(it->next)
        it->next->prev = it->prev;
    else
        p->last = it->prev;
    it->queued = 0;
    p->nitems--;
}

static binding_t *binding_of(item_t *it) {
    return (binding_t *) ((uint8_t *) it - __builtin_offsetof(binding_t, item));
}

/* ---- Bindings ---- */

static void binding_put(binding_t *b) {
    if(__atomic_sub_fetch(&b->refs, 1, __ATOMIC_ACQ_REL))
        return;
    port_t *p = b->port;
    kfree(b);
    kobj_put(&p->obj);
}

static void binding_get(binding_t *b) {
    __atomic_add_fetch(&b->refs, 1, __ATOMIC_ACQ_REL);
}

// The object has to be looked at
static void binding_queue(binding_t *b) {
    port_t *p = b->port;
    uint64_t f = spin_lock_irqsave(&p->lock);
    int on = b->armed && !b->gone, added = on && !b->item.queued;
    if(added)
        enqueue(p, &b->item, 0);
    spin_unlock_irqrestore(&p->lock, f);
    if(added)
        waitq_wake_one(&p->wq);
    // Also when it was queued already: who watches the port with EDGE counts changes
    if(on)
        sigsrc_notify(&p->obj.src, H_SIGNAL_READABLE);
}

static void binding_notify(kobj_observer_t *obs, uint32_t may_set) {
    (void) may_set;
    binding_queue((binding_t *) obs);
}

static int binding_closed(kobj_observer_t *obs) {
    (void) obs;
    return 1;
}

static binding_t **bucket(port_t *p, int id) {
    return &p->table[((uint32_t) id ^ ((uint32_t) id >> 5)) % BUCKETS];
}

static void binding_detached(kobj_observer_t *obs) {
    binding_t *b = (binding_t *) obs;
    port_t *p = b->port;
    uint64_t f = spin_lock_irqsave(&p->lock);
    b->gone = 1;
    dequeue(p, &b->item);
    for(binding_t **pp = bucket(p, obs->handle); *pp; pp = &(*pp)->hnext)
        if(*pp == b) {
            *pp = b->hnext;
            p->nbound--;
            break;
        }
    spin_unlock_irqrestore(&p->lock, f);
}

static void binding_release(kobj_observer_t *obs) {
    binding_put((binding_t *) obs);
}

static const kobj_observer_ops_t binding_ops = {
    .notify = binding_notify,
    .closed = binding_closed,
    .detached = binding_detached,
    .release = binding_release,
};

// Detaches b (the caller has a reference to it and to its object)
static void binding_remove(binding_t *b) {
    if(kobj_unobserve(&b->obs))
        binding_put(b);
}

// p->lock held
static binding_t *find(port_t *p, kobject_t *o, const void *owner, int id) {
    for(binding_t *b = *bucket(p, id); b; b = b->hnext)
        if(b->obs.obj == o && b->obs.owner == owner && b->obs.handle == id)
            return b;
    return NULL;
}

/* ---- Ports bound to ports ---- */

// The port that o is, or that is behind the file o
static port_t *port_behind(kobject_t *o) {
    if(o->type == H_TYPE_FD)
        o = objfile_object((vfile_t *) o);
    return o && o->type == H_TYPE_PORT ? (port_t *) o : NULL;
}

// How many ports in a row are below p, 1 with itself; a big number if target is one of them
static int depth_below(port_t *p, port_t *target) {
    if(p == target)
        return H_PORT_MAX_NESTING + 1;
    int depth = 0;
    uint64_t f = spin_lock_irqsave(&p->lock);
    for(int i = 0; i < BUCKETS; i++)
        for(binding_t *b = p->table[i]; b; b = b->hnext) {
            int d = b->sub ? depth_below(b->sub, target) : 0;
            if(d > depth)
                depth = d;
        }
    spin_unlock_irqrestore(&p->lock, f);
    return depth + 1;
}

// How many are above, 1 with itself
static int depth_above(port_t *p) {
    int depth = 0;
    uint64_t f = spin_lock_irqsave(&p->obj.src.lock);
    for(kobj_observer_t *obs = p->obj.src.observers; obs; obs = obs->next) {
        int d = obs->ops == &binding_ops ? depth_above(((binding_t *) obs)->port) : 0;
        if(d > depth)
            depth = d;
    }
    spin_unlock_irqrestore(&p->obj.src.lock, f);
    return depth + 1;
}

// nest_lock held: sub may be bound to p
static int check_nesting(port_t *p, port_t *sub) {
    return depth_below(sub, p) + depth_above(p) > H_PORT_MAX_NESTING ? -ELOOP : 0;
}

/* ---- The port ---- */

static int scan(port_t *p, h_port_packet_t *out, int max);

static uint32_t port_signals(kobject_t *o) {
    return scan((port_t *) o, NULL, 1) ? H_SIGNAL_READABLE : 0;
}

// Nobody can wait or bind any more: the bindings go, and with them their
// references to the port
static void port_close(kobject_t *o) {
    port_t *p = (port_t *) o;
    mutex_lock(&p->scan);
    p->closed = 1;
    mutex_unlock(&p->scan);
    waitq_wake(&p->wq);
    while(1) {
        binding_t *got[SCAN_BATCH];
        kobject_t *objs[SCAN_BATCH];
        int n = 0;
        uint64_t f = spin_lock_irqsave(&p->lock);
        for(int i = 0; i < BUCKETS; i++)
            for(binding_t *b = p->table[i]; b && n < SCAN_BATCH; b = b->hnext)
                // An object that is just dying detaches b itself
                if((objs[n] = kobj_tryget(b->obs.obj)) != NULL) {
                    binding_get(b);
                    got[n++] = b;
                }
        spin_unlock_irqrestore(&p->lock, f);
        if(n == 0)
            break;
        while(n--) {
            binding_remove(got[n]);
            binding_put(got[n]);
            kobj_put(objs[n]);
        }
    }
}

static void port_destroy(kobject_t *o) {
    port_t *p = (port_t *) o;
    // Every binding had a reference: only packets of programs can be left
    while(p->first) {
        item_t *it = p->first;
        ASSERT(it->user);
        dequeue(p, it);
        kfree(it);
    }
    kfree(p);
}

static void port_describe(kobject_t *o, kobj_desc_t *d) {
    port_t *p = (port_t *) o;
    uint64_t f = spin_lock_irqsave(&p->lock);
    int bound = p->nbound, queued = p->nitems;
    spin_unlock_irqrestore(&p->lock, f);
    snprintf(d->info, sizeof(d->info), "bound=%d queued=%d", bound, queued);
}

static const kobject_ops_t port_ops = {
    .name = "port",
    .destroy = port_destroy,
    .on_zero_handles = port_close,
    .get_signals = port_signals,
    .describe = port_describe,
};

port_t *port_new(void) {
    port_t *p = kmalloc(sizeof(port_t));
    if(p == NULL)
        return NULL;
    memset(p, 0, sizeof(*p));
    p->scan = (mutex_t) MUTEX_INIT;
    p->wq = (waitq_t) WAITQ_INIT;
    spinlock_init(&p->lock, "port");
    kobj_init(&p->obj, H_TYPE_PORT, &port_ops, 0);
    return p;
}

// p->scan held; *out gets the binding with a reference
static int bind_locked(port_t *p, kobject_t *o, port_t *sub, const port_watch_t *w, int how, binding_t **out) {
    if(p->closed)
        return -EBADF;
    uint64_t f = spin_lock_irqsave(&p->lock);
    binding_t *b = find(p, o, w->owner, w->id);
    if(b)
        binding_get(b);
    spin_unlock_irqrestore(&p->lock, f);
    if(b) {
        if(!(how & PORT_MODIFY)) {
            binding_put(b);
            return -EEXIST;
        }
        kobj_observe_mask(&b->obs, w->signals);
        f = spin_lock_irqsave(&p->lock);
        b->key = w->key;
        b->options = w->options;
        b->armed = 1;
        spin_unlock_irqrestore(&p->lock, f);
        *out = b;
        return 0;
    }
    if(!(how & PORT_ADD))
        return -ENOENT;
    if(sub && check_nesting(p, sub) < 0)
        return -ELOOP;
    if((b = kmalloc(sizeof(binding_t))) == NULL)
        return -ENOMEM;
    memset(b, 0, sizeof(*b));
    b->obs = (kobj_observer_t) { .ops = &binding_ops, .obj = o, .mask = w->signals, .owner = w->owner,
                                 .handle = w->id };
    b->port = (port_t *) kobj_get(&p->obj);
    b->sub = sub;
    b->key = w->key;
    b->options = w->options;
    b->armed = 1;
    b->refs = 2;            // attached, and the caller's
    f = spin_lock_irqsave(&p->lock);
    binding_t **head = bucket(p, w->id);
    b->hnext = *head;
    *head = b;
    p->nbound++;
    spin_unlock_irqrestore(&p->lock, f);
    kobj_observe(o, &b->obs);
    *out = b;
    return 0;
}

int port_bind(port_t *p, kobject_t *o, const port_watch_t *w, int how) {
    port_t *sub = port_behind(o);
    if(sub)
        mutex_lock(&nest_lock);
    mutex_lock(&p->scan);
    binding_t *b;
    int r = bind_locked(p, o, sub, w, how, &b);
    mutex_unlock(&p->scan);
    if(sub)
        mutex_unlock(&nest_lock);
    if(r < 0)
        return r;
    // Closed before the binding was listed: the closer didn't see it
    if(w->owner && !handle_is_open((struct proc *) w->owner, w->id, o)) {
        binding_remove(b);
        r = -EBADF;
    } else {
        binding_queue(b);       // it may be ready already
    }
    binding_put(b);
    return r;
}

int port_unbind(port_t *p, kobject_t *o, const void *owner, int id) {
    mutex_lock(&p->scan);
    uint64_t f = spin_lock_irqsave(&p->lock);
    binding_t *b = find(p, o, owner, id);
    if(b)
        binding_get(b);
    spin_unlock_irqrestore(&p->lock, f);
    mutex_unlock(&p->scan);
    if(b == NULL)
        return -ENOENT;
    binding_remove(b);
    binding_put(b);
    return 0;
}

/**
 * Looks through the queue, each item once: up to max packets of what is ready go
 * to out. out NULL: nothing is taken, the answer is whether there is any
 */
static int scan(port_t *p, h_port_packet_t *out, int max) {
    int n = 0, left = -1;
    do {
        binding_t *held[SCAN_BATCH];
        kobject_t *objs[SCAN_BATCH];
        int nheld = 0;
        mutex_lock(&p->scan);
        if(left < 0)
            left = __atomic_load_n(&p->nitems, __ATOMIC_ACQUIRE);
        for(; n < max && left > 0 && nheld < SCAN_BATCH; left--) {
            uint64_t f = spin_lock_irqsave(&p->lock);
            item_t *it = p->first;
            if(it == NULL) {
                spin_unlock_irqrestore(&p->lock, f);
                left = 0;
                break;
            }
            if(it->user) {
                if(out) {
                    dequeue(p, it);
                    p->nuser--;
                }
                spin_unlock_irqrestore(&p->lock, f);
                if(out) {
                    user_packet_t *u = (user_packet_t *) it;
                    out[n] = (h_port_packet_t) { .key = u->key, .type = H_PORT_PACKET_USER,
                                                 .data = { u->data[0], u->data[1] } };
                    kfree(u);
                }
                n++;
                continue;
            }
            // Off the queue first: a change from now on queues it again
            binding_t *b = binding_of(it);
            dequeue(p, it);
            kobject_t *o = kobj_tryget(b->obs.obj);
            if(o)
                binding_get(b);
            spin_unlock_irqrestore(&p->lock, f);
            if(o == NULL)
                continue;
            held[nheld] = b;
            objs[nheld++] = o;
            uint32_t s = kobj_signals(o) & b->obs.mask;
            f = spin_lock_irqsave(&p->lock);
            if(s && !b->gone) {
                if(out == NULL) {
                    if(!it->queued)
                        enqueue(p, it, 1);
                } else {
                    out[n] = (h_port_packet_t) { .key = b->key, .type = H_PORT_PACKET_SIGNAL, .signals = s };
                    if(b->options & H_PORT_ONCE) {
                        b->armed = 0;
                        dequeue(p, it);
                    } else if(!(b->options & H_PORT_EDGE) && !it->queued) {
                        enqueue(p, it, 0);
                    }
                }
                n++;
            }
            spin_unlock_irqrestore(&p->lock, f);
        }
        mutex_unlock(&p->scan);
        // The last reference may go here
        while(nheld--) {
            binding_put(held[nheld]);
            kobj_put(objs[nheld]);
        }
    } while(n < max && left > 0);
    return n;
}

int port_wait(port_t *p, h_port_packet_t *out, int max, int64_t timeout_ns) {
    uint64_t deadline = timeout_ns > 0 ? clock_ns() + (uint64_t) timeout_ns : 0;
    int r;
    while(1) {
        uint32_t seq = waitq_seq(&p->wq);
        if(p->closed) {
            r = -ECANCELED;
            break;
        }
        if((r = scan(p, out, max)) > 0)
            break;
        r = -ETIMEDOUT;
        if(timeout_ns == 0)
            break;
        uint64_t left = 0;
        if(deadline) {
            uint64_t now = clock_ns();
            if(now >= deadline)
                break;
            left = deadline - now;
        }
        uint64_t f = irq_save();
        waitq_reason("port");
        int w = waitq_sleep_seq(&p->wq, seq, left);
        irq_restore(f);
        if(w < 0) {
            r = -EINTR;
            break;
        }
    }
    // A change wakes one thread. If more is queued than this one takes, or it was
    // woken but leaves for another reason, the next one has a look
    if(__atomic_load_n(&p->nitems, __ATOMIC_ACQUIRE))
        waitq_wake_one(&p->wq);
    return r;
}

int port_queue(port_t *p, uint64_t key, const uint64_t data[2]) {
    user_packet_t *u = kmalloc(sizeof(user_packet_t));
    if(u == NULL)
        return -ENOMEM;
    memset(u, 0, sizeof(*u));
    u->item.user = 1;
    u->key = key;
    u->data[0] = data[0];
    u->data[1] = data[1];
    uint64_t f = spin_lock_irqsave(&p->lock);
    int full = p->nuser >= H_PORT_MAX_QUEUED;
    if(!full) {
        p->nuser++;
        enqueue(p, &u->item, 0);
    }
    spin_unlock_irqrestore(&p->lock, f);
    if(full) {
        kfree(u);
        return -EAGAIN;
    }
    waitq_wake_one(&p->wq);
    sigsrc_notify(&p->obj.src, H_SIGNAL_READABLE);
    return 0;
}

/* ---- System calls ---- */

static int get_port(uint64_t h, uint32_t need, port_t **p) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_PORT, need, &o, NULL);
    if(r == 0)
        *p = (port_t *) o;
    return r;
}

uint64_t sys_port_create(uint64_t flags) {
    if(flags)
        return (uint64_t) -EINVAL;
    port_t *p = port_new();
    if(p == NULL)
        return (uint64_t) -ENOMEM;
    int h = handle_create(get_cur_proc(), &p->obj, H_RIGHTS_PORT);
    kobj_put(&p->obj);
    return (uint64_t) (int64_t) h;
}

uint64_t sys_port_bind(uint64_t port, uint64_t h, uint64_t key, uint64_t signals, uint64_t options) {
    if((options & ~(uint64_t) (H_PORT_ONCE | H_PORT_EDGE)) || (uint32_t) signals == 0)
        return (uint64_t) -EINVAL;
    process_t *me = get_cur_proc();
    port_t *p;
    int r = get_port(port, H_RIGHT_WRITE, &p);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    kobject_t *o;
    r = handle_get(me, (int) h, 0, H_RIGHT_WAIT, &o, NULL);
    if(r == 0) {
        port_watch_t w = { .owner = me, .id = (int) h, .signals = (uint32_t) signals,
                           .options = (uint32_t) options, .key = key };
        r = port_bind(p, o, &w, PORT_SET);
        kobj_put(o);
    }
    kobj_put(&p->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_port_unbind(uint64_t port, uint64_t h) {
    process_t *me = get_cur_proc();
    port_t *p;
    int r = get_port(port, H_RIGHT_WRITE, &p);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    kobject_t *o;
    r = handle_get(me, (int) h, 0, 0, &o, NULL);
    if(r == 0) {
        r = port_unbind(p, o, me, (int) h);
        kobj_put(o);
    }
    kobj_put(&p->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_port_wait(uint64_t port, uint64_t packets, uint64_t max, uint64_t timeout) {
    if(max == 0 || (int64_t) max < 0)
        return (uint64_t) -EINVAL;
    if(max > H_PORT_WAIT_MAX)
        max = H_PORT_WAIT_MAX;
    // Checked before anything leaves the queue
    if(!vmm_user_ok(proc_pdir(get_cur_proc()), packets, max * sizeof(h_port_packet_t), 1))
        return (uint64_t) -EFAULT;
    port_t *p;
    int r = get_port(port, H_RIGHT_READ, &p);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    h_port_packet_t out[H_PORT_WAIT_MAX];
    r = port_wait(p, out, (int) max, (int64_t) timeout);
    kobj_put(&p->obj);
    if(r > 0 && copy_to_user((void *) packets, out, (uint64_t) r * sizeof(h_port_packet_t)) < 0)
        r = -EFAULT;
    return (uint64_t) (int64_t) r;
}

uint64_t sys_port_queue(uint64_t port, uint64_t packet) {
    h_port_packet_t k;
    if(copy_from_user(&k, (const void *) packet, sizeof(k)) < 0)
        return (uint64_t) -EFAULT;
    port_t *p;
    int r = get_port(port, H_RIGHT_WRITE, &p);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    r = port_queue(p, k.key, k.data);
    kobj_put(&p->obj);
    return (uint64_t) (int64_t) r;
}
