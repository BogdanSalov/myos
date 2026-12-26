/*
 * Channel objects (kernel/include/shared/handle.h): two ends, each with a queue of the
 * messages written to the other end. A message is a copy of the bytes plus
 * the handles it carries: taken out of the writer's table (handle_take: they
 * still count as handles while in flight, so an end sent through a channel
 * doesn't look closed to its peer), installed into the reader's.
 *
 * Signals of an end: READABLE (its queue has a message), WRITABLE (the
 * peer's queue has room and the peer is open), PEER_CLOSED. One spinlock per
 * channel guards both queues; kobj_signal is called under it (order: channel
 * -> kobject). Copies from and to the program and handle table changes are
 * done without it.
 *
 * Cycles: an end can only be read through its one handle (channel ends have
 * no DUPLICATE right). An end E queued at an end it holds itself (directly,
 * or through ends queued at the ends in its own queue) could never be read
 * again, nor anything queued with it: such a write is refused (EINVAL), so
 * every channel end in flight stays reachable and nothing leaks. "Holds" is a
 * graph of ends in messages; it only grows by a write (or a failed read
 * putting its message back), and both do that under graph_lock with the
 * check (write) or without a gap the check could miss (read), so the check
 * walks a graph that can't change meanwhile. Messages without channel ends
 * don't take graph_lock.
 */

#include <proc/kobject.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/kchannel.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/spinlock.h>
#include <proc/mutex.h>
#include <mm/paging.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>

typedef struct {
    kobject_t *obj;
    uint32_t rights;
} msg_handle_t;

typedef struct chan_msg {
    struct chan_msg *next;
    uint32_t nbytes, nhandles;
    uint32_t nchan;             // how many of the handles are channel ends
    msg_handle_t *handles;      // inside the same block, after the struct
    uint8_t *bytes;             // after the handles
} chan_msg_t;

struct chan_pair;

typedef struct chan_end {
    kobject_t obj;
    struct chan_pair *pair;
    int side;                   // pair->end[side] is this end
    int closed;                 // its last handle is gone
    chan_msg_t *first, *last;   // messages to read here
    uint32_t count;
    uint64_t walk_gen;          // graph_lock: reaches() saw it in walk walk_gen
    struct chan_end *walk_next; // graph_lock: reaches()'s list of ends to look at
    const kchan_ops_t *kops;    // a kernel end (kernel/include/proc/kchannel.h), else NULL
    void *kctx;
} chan_end_t;

typedef struct chan_pair {
    spinlock_t lock;
    chan_end_t *end[2];         // NULL once destroyed
} chan_pair_t;

// Adding channel ends to queues (and checking for cycles): see the top
static mutex_t graph_lock = MUTEX_INIT;
static uint64_t walk_gen;

static int user_ok(const void *addr, uint64_t len, int write) {
    return vmm_user_ok(proc_pdir(get_cur_proc()), (uint64_t) addr, len, write);
}

static chan_msg_t *msg_alloc(uint32_t nbytes, uint32_t nhandles) {
    uint64_t hsize = (uint64_t) nhandles * sizeof(msg_handle_t);
    chan_msg_t *m = kmalloc(sizeof(chan_msg_t) + hsize + nbytes);
    if(m == NULL)
        return NULL;
    m->next = NULL;
    m->nchan = 0;
    m->nbytes = nbytes;
    m->nhandles = nhandles;
    m->handles = (msg_handle_t *) (m + 1);
    m->bytes = (uint8_t *) m->handles + hsize;
    return m;
}

// Closes the handles still in m and frees it (no spinlocks held: callbacks)
static void msg_free(chan_msg_t *m) {
    for(uint32_t i = 0; i < m->nhandles; i++)
        handle_drop(m->handles[i].obj);
    kfree(m);
}

static void msg_list_free(chan_msg_t *m) {
    while(m) {
        chan_msg_t *next = m->next;
        msg_free(m);
        m = next;
    }
}

// The peer of e if it is still open (pair lock held)
static chan_end_t *open_peer(chan_end_t *e) {
    chan_end_t *p = e->pair->end[1 - e->side];
    return (p && !p->closed) ? p : NULL;
}

// Takes e's queue away (pair lock held)
static chan_msg_t *take_queue(chan_end_t *e) {
    chan_msg_t *m = e->first;
    e->first = e->last = NULL;
    e->count = 0;
    return m;
}

static void chan_zero_handles(kobject_t *o) {
    chan_end_t *e = (chan_end_t *) o;
    chan_pair_t *pair = e->pair;
    uint64_t f = spin_lock_irqsave(&pair->lock);
    chan_end_t *peer = open_peer(e);
    e->closed = 1;
    chan_msg_t *list = take_queue(e);
    kobj_signal(&e->obj, H_SIGNAL_READABLE | H_SIGNAL_WRITABLE, 0);
    if(peer)
        kobj_signal(&peer->obj, H_SIGNAL_WRITABLE, H_SIGNAL_PEER_CLOSED);
    // A kernel end is told (outside the lock; the reference keeps it)
    chan_end_t *kpeer = (peer && peer->kops && peer->kops->peer_closed) ? peer : NULL;
    if(kpeer)
        kobj_get(&kpeer->obj);
    spin_unlock_irqrestore(&pair->lock, f);
    msg_list_free(list);
    if(kpeer) {
        kpeer->kops->peer_closed(kpeer, kpeer->kctx);
        kobj_put(&kpeer->obj);
    }
}

static void chan_destroy(kobject_t *o) {
    chan_end_t *e = (chan_end_t *) o;
    chan_pair_t *pair = e->pair;
    uint64_t f = spin_lock_irqsave(&pair->lock);
    chan_end_t *peer = open_peer(e);
    int was_open = !e->closed;
    pair->end[e->side] = NULL;
    int last = pair->end[1 - e->side] == NULL;
    chan_msg_t *list = take_queue(e);
    // Only an end that never had a handle (creation failed) gets here open
    if(was_open && peer)
        kobj_signal(&peer->obj, H_SIGNAL_WRITABLE, H_SIGNAL_PEER_CLOSED);
    spin_unlock_irqrestore(&pair->lock, f);
    msg_list_free(list);
    kfree(e);
    if(last)
        kfree(pair);
}

// The other end (while it has handles) and the messages waiting here
static void chan_describe(kobject_t *o, kobj_desc_t *d) {
    chan_end_t *e = (chan_end_t *) o;
    uint64_t f = spin_lock_irqsave(&e->pair->lock);
    chan_end_t *peer = open_peer(e);
    d->peer = peer ? peer->obj.koid : 0;
    uint32_t count = e->count;
    spin_unlock_irqrestore(&e->pair->lock, f);
    snprintf(d->info, sizeof(d->info), "queued=%u", count);
}

static const kobject_ops_t chan_ops = {
    .name = "channel",
    .destroy = chan_destroy,
    .on_zero_handles = chan_zero_handles,
    .describe = chan_describe,
};

// A new pair of ends, refs = 1 each (the caller's), no handles yet
static int pair_new(chan_end_t **out0, chan_end_t **out1) {
    chan_pair_t *pair = kmalloc(sizeof(chan_pair_t));
    chan_end_t *e0 = kmalloc(sizeof(chan_end_t));
    chan_end_t *e1 = kmalloc(sizeof(chan_end_t));
    if(pair == NULL || e0 == NULL || e1 == NULL) {
        kfree(pair);
        kfree(e0);
        kfree(e1);
        return -ENOMEM;
    }
    memset(pair, 0, sizeof(*pair));
    spinlock_init(&pair->lock, "channel");
    chan_end_t *ends[2] = { e0, e1 };
    for(int i = 0; i < 2; i++) {
        memset(ends[i], 0, sizeof(chan_end_t));
        kobj_init(&ends[i]->obj, H_TYPE_CHANNEL, &chan_ops, H_SIGNAL_WRITABLE);
        ends[i]->pair = pair;
        ends[i]->side = i;
        pair->end[i] = ends[i];
    }
    *out0 = e0;
    *out1 = e1;
    return 0;
}

uint64_t sys_channel_create(uint64_t flags, uint64_t out) {
    if(flags)
        return (uint64_t) -EINVAL;
    if(!user_ok((void *) out, 2 * sizeof(int32_t), 1))
        return (uint64_t) -EFAULT;
    chan_end_t *e0, *e1;
    int err = pair_new(&e0, &e1);
    if(err)
        return (uint64_t) (int64_t) err;
    process_t *p = get_cur_proc();
    int32_t h[2];
    h[0] = handle_create(p, &e0->obj, H_RIGHTS_CHANNEL);
    h[1] = h[0] < 0 ? h[0] : handle_create(p, &e1->obj, H_RIGHTS_CHANNEL);
    err = h[1] < 0 ? h[1] : 0;
    if(!err) {
        if(user_ok((void *) out, sizeof(h), 1))
            memcpy((void *) out, h, sizeof(h));
        else
            err = -EFAULT;
    }
    if(err) {
        if(h[0] > 0)
            handle_close(p, h[0]);
        if(h[1] > 0)
            handle_close(p, h[1]);
    }
    kobj_put(&e0->obj);
    kobj_put(&e1->obj);
    return (uint64_t) (int64_t) err;
}

/**
 * Whether end target is from, or is queued at from or (transitively) at an
 * end queued there: then queuing from at target makes a cycle. graph_lock
 * held, so the ends in queues can only leave them (a close), not come in
 */
static int reaches(chan_end_t *from, chan_end_t *target) {
    uint64_t gen = ++walk_gen;
    from->walk_gen = gen;
    from->walk_next = NULL;
    kobj_get(&from->obj);
    chan_end_t *list = from;
    int found = 0;
    while(list) {
        chan_end_t *x = list;
        list = x->walk_next;
        if(!found && x == target)
            found = 1;
        if(!found) {
            // Each end is listed once (walk_gen), with a reference
            uint64_t f = spin_lock_irqsave(&x->pair->lock);
            for(chan_msg_t *m = x->first; m; m = m->next)
                for(uint32_t i = 0; m->nchan && i < m->nhandles; i++) {
                    kobject_t *o = m->handles[i].obj;
                    if(o == NULL || o->type != H_TYPE_CHANNEL)
                        continue;
                    chan_end_t *c = (chan_end_t *) o;
                    if(c->walk_gen == gen)
                        continue;
                    c->walk_gen = gen;
                    c->walk_next = list;
                    kobj_get(o);
                    list = c;
                }
            spin_unlock_irqrestore(&x->pair->lock, f);
        }
        kobj_put(&x->obj);      // may free x (closed meanwhile): no lock held
    }
    return found;
}

// Gives taken handles back to p (a failed write or read)
static void handles_restore(process_t *p, msg_handle_t *hs, uint32_t n) {
    for(uint32_t i = 0; i < n; i++)
        if(handle_install(p, hs[i].obj, hs[i].rights) < 0)
            handle_drop(hs[i].obj);     // no room: closed
}

uint64_t sys_channel_write(uint64_t h, uint64_t ubytes, uint64_t nbytes, uint64_t uhandles, uint64_t nhandles) {
    if(nbytes > H_CHANNEL_MAX_BYTES || nhandles > H_CHANNEL_MAX_HANDLES)
        return (uint64_t) -EMSGSIZE;
    if(!user_ok((void *) ubytes, nbytes, 0) || !user_ok((void *) uhandles, nhandles * sizeof(int32_t), 0))
        return (uint64_t) -EFAULT;
    process_t *p = get_cur_proc();
    kobject_t *o;
    int r = handle_get(p, (int) h, H_TYPE_CHANNEL, H_RIGHT_WRITE, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    chan_end_t *e = (chan_end_t *) o;
    chan_pair_t *pair = e->pair;

    chan_msg_t *m = msg_alloc((uint32_t) nbytes, (uint32_t) nhandles);
    if(m == NULL) {
        kobj_put(o);
        return (uint64_t) -ENOMEM;
    }
    int32_t hv[H_CHANNEL_MAX_HANDLES];
    memcpy(hv, (void *) uhandles, nhandles * sizeof(int32_t));
    memcpy(m->bytes, (void *) ubytes, nbytes);

    // To a kernel end: its recv gets the bytes now, nothing is queued
    uint64_t f = spin_lock_irqsave(&pair->lock);
    chan_end_t *kpeer = open_peer(e);
    if(kpeer && kpeer->kops)
        kobj_get(&kpeer->obj);
    else
        kpeer = NULL;
    spin_unlock_irqrestore(&pair->lock, f);
    if(kpeer) {
        if(nhandles)
            r = -EINVAL;
        else if(kpeer->kops->recv == NULL)
            r = -EACCES;
        else
            r = kpeer->kops->recv(kpeer, kpeer->kctx, m->bytes, (uint32_t) nbytes);
        kobj_put(&kpeer->obj);
        kfree(m);
        kobj_put(o);
        return (uint64_t) (int64_t) r;
    }

    // Check the handles before taking any, so a failed write keeps them as
    // they were: present, with TRANSFER, not twice, not this channel, no end
    // that would hold the peer it is queued at (a cycle). With channel ends
    // graph_lock is held from the cycle check until they are queued
    f = spin_lock_irqsave(&pair->lock);
    // Only compared, never used: a peer destroyed meanwhile fails the write
    chan_end_t *peer = pair->end[1 - e->side];
    spin_unlock_irqrestore(&pair->lock, f);
    int graph = 0;
    for(uint32_t i = 0; i < nhandles && r == 0; i++) {
        for(uint32_t j = 0; j < i; j++)
            if(hv[j] == hv[i])
                r = -EINVAL;
        kobject_t *x;
        if(r == 0 && (r = handle_get(p, hv[i], 0, H_RIGHT_TRANSFER, &x, NULL)) == 0) {
            if(x == o || (peer && x == &peer->obj))
                r = -EINVAL;
            else if(x->type == H_TYPE_CHANNEL) {
                m->nchan++;
                if(!graph) {
                    mutex_lock(&graph_lock);
                    graph = 1;
                }
                if(peer && reaches((chan_end_t *) x, peer))
                    r = -EINVAL;
            }
            kobj_put(x);
        }
    }
    // Room and a reader (checked again when queuing)
    if(r == 0) {
        f = spin_lock_irqsave(&pair->lock);
        chan_end_t *pe = open_peer(e);
        r = pe == NULL ? -EPIPE : pe->count >= H_CHANNEL_MAX_QUEUE ? -EAGAIN : 0;
        spin_unlock_irqrestore(&pair->lock, f);
    }
    uint32_t taken = 0;
    for(; r == 0 && taken < nhandles; taken++)
        r = handle_take(p, hv[taken], &m->handles[taken].obj, &m->handles[taken].rights);
    if(r < 0 && taken)
        taken--;        // the failed one was not taken
    if(r == 0) {
        f = spin_lock_irqsave(&pair->lock);
        chan_end_t *pe = open_peer(e);
        if(pe == NULL)
            r = -EPIPE;
        else if(pe->count >= H_CHANNEL_MAX_QUEUE)
            r = -EAGAIN;
        else {
            if(pe->last)
                pe->last->next = m;
            else
                pe->first = m;
            pe->last = m;
            pe->count++;
            kobj_signal(&pe->obj, 0, H_SIGNAL_READABLE);
            if(pe->count >= H_CHANNEL_MAX_QUEUE)
                kobj_signal(&e->obj, H_SIGNAL_WRITABLE, 0);
        }
        spin_unlock_irqrestore(&pair->lock, f);
    }
    if(graph)
        mutex_unlock(&graph_lock);
    if(r < 0) {
        // Only another thread closing a handle meanwhile gives them new values
        handles_restore(p, m->handles, taken);
        kfree(m);
    }
    kobj_put(o);
    return (uint64_t) (int64_t) r;
}

// Puts m back at the head of e's queue (a read that failed late)
static void requeue(chan_end_t *e, chan_msg_t *m) {
    chan_pair_t *pair = e->pair;
    uint64_t f = spin_lock_irqsave(&pair->lock);
    if(e->closed) {
        spin_unlock_irqrestore(&pair->lock, f);
        msg_free(m);
        return;
    }
    m->next = e->first;
    e->first = m;
    if(e->last == NULL)
        e->last = m;
    e->count++;
    kobj_signal(&e->obj, 0, H_SIGNAL_READABLE);
    chan_end_t *peer = open_peer(e);
    if(peer && e->count >= H_CHANNEL_MAX_QUEUE)
        kobj_signal(&peer->obj, H_SIGNAL_WRITABLE, 0);
    spin_unlock_irqrestore(&pair->lock, f);
}

uint64_t sys_channel_read(uint64_t h, uint64_t uargs) {
    h_channel_read_args_t a;
    h_channel_read_args_t *ua = (h_channel_read_args_t *) uargs;
    if(!user_ok(ua, sizeof(a), 1))
        return (uint64_t) -EFAULT;
    memcpy(&a, ua, sizeof(a));
    process_t *p = get_cur_proc();
    kobject_t *o;
    int r = handle_get(p, (int) h, H_TYPE_CHANNEL, H_RIGHT_READ, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    chan_end_t *e = (chan_end_t *) o;
    chan_pair_t *pair = e->pair;

    // A message with channel ends is taken out and put back (failure) under
    // graph_lock, so no write checks for cycles while it is out of the graph
    int graph = 0;
    uint64_t f;
    chan_msg_t *m;
again:
    f = spin_lock_irqsave(&pair->lock);
    m = e->first;
    if(m && m->nchan && !graph) {
        spin_unlock_irqrestore(&pair->lock, f);
        mutex_lock(&graph_lock);
        graph = 1;
        goto again;
    }
    uint32_t nb = 0, nh = 0;
    if(m == NULL) {
        r = open_peer(e) ? -EAGAIN : -EPIPE;
    } else {
        nb = m->nbytes;
        nh = m->nhandles;
        if(nb > a.nbytes || nh > a.nhandles) {
            r = -EMSGSIZE;
        } else {
            e->first = m->next;
            if(e->first == NULL)
                e->last = NULL;
            m->next = NULL;
            e->count--;
            if(e->first == NULL)
                kobj_signal(&e->obj, H_SIGNAL_READABLE, 0);
            chan_end_t *peer = open_peer(e);
            if(peer && e->count == H_CHANNEL_MAX_QUEUE - 1)
                kobj_signal(&peer->obj, 0, H_SIGNAL_WRITABLE);
        }
    }
    spin_unlock_irqrestore(&pair->lock, f);

    if(r == 0) {
        // The handles get values in this table, then everything goes out
        int32_t hv[H_CHANNEL_MAX_HANDLES];
        uint32_t done = 0;
        for(; done < nh; done++) {
            int v = handle_install(p, m->handles[done].obj, m->handles[done].rights);
            if(v < 0) {
                r = v;
                break;
            }
            hv[done] = v;
        }
        if(r == 0 && (!user_ok(a.bytes, nb, 1) || !user_ok(a.handles, nh * sizeof(int32_t), 1)))
            r = -EFAULT;
        if(r == 0) {
            memcpy(a.bytes, m->bytes, nb);
            memcpy(a.handles, hv, nh * sizeof(int32_t));
            kfree(m);       // its handle references are in the table now
        } else {
            // Back into the message, which goes back into the queue
            for(uint32_t i = 0; i < done; i++)
                if(handle_take(p, hv[i], &m->handles[i].obj, &m->handles[i].rights) < 0)
                    m->handles[i].obj = NULL;   // another thread closed it already
            uint32_t n = 0, nchan = 0;
            for(uint32_t i = 0; i < m->nhandles; i++)
                if(m->handles[i].obj) {
                    nchan += m->handles[i].obj->type == H_TYPE_CHANNEL;
                    m->handles[n++] = m->handles[i];
                }
            m->nhandles = n;
            m->nchan = nchan;
            requeue(e, m);
        }
    }
    if(graph)
        mutex_unlock(&graph_lock);
    kobj_put(o);
    if(r == 0 || r == -EMSGSIZE) {
        a.actual_bytes = nb;
        a.actual_handles = nh;
        if(!user_ok(ua, sizeof(a), 1))
            return (uint64_t) -EFAULT;
        memcpy(&ua->actual_bytes, &a.actual_bytes, 2 * sizeof(uint32_t));
    }
    return (uint64_t) (int64_t) r;
}

/* ------------------------------------------------------------------------- */
/* Kernel ends (kernel/include/proc/kchannel.h)                                     */
/* ------------------------------------------------------------------------- */

int kchan_create(process_t *p, uint32_t rights, const kchan_ops_t *ops, void *ctx, kchan_t **out) {
    chan_end_t *k, *u;
    int err = pair_new(&k, &u);
    if(err)
        return err;
    k->kops = ops;
    k->kctx = ctx;
    // The kernel's end counts as one handle (kchan_close drops it with the
    // creation reference, like handle_drop)
    __atomic_add_fetch(&k->obj.handles, 1, __ATOMIC_ACQ_REL);
    int h = handle_create(p, &u->obj, rights);
    kobj_put(&u->obj);
    if(h < 0) {
        handle_drop(&k->obj);
        return h;
    }
    *out = k;
    return h;
}

int kchan_write(kchan_t *k, const void *bytes, uint32_t n) {
    if(n > H_CHANNEL_MAX_BYTES)
        return -EMSGSIZE;
    chan_msg_t *m = msg_alloc(n, 0);
    if(m == NULL)
        return -ENOMEM;
    memcpy(m->bytes, bytes, n);
    chan_pair_t *pair = k->pair;
    int r = 0;
    uint64_t f = spin_lock_irqsave(&pair->lock);
    chan_end_t *pe = k->closed ? NULL : open_peer(k);
    if(pe == NULL)
        r = -EPIPE;
    else if(pe->count >= H_CHANNEL_MAX_QUEUE)
        r = -EAGAIN;
    else {
        if(pe->last)
            pe->last->next = m;
        else
            pe->first = m;
        pe->last = m;
        pe->count++;
        kobj_signal(&pe->obj, 0, H_SIGNAL_READABLE);
        if(pe->count >= H_CHANNEL_MAX_QUEUE)
            kobj_signal(&k->obj, H_SIGNAL_WRITABLE, 0);
    }
    spin_unlock_irqrestore(&pair->lock, f);
    if(r)
        kfree(m);
    return r;
}

int kchan_peer_closed(kchan_t *k) {
    uint64_t f = spin_lock_irqsave(&k->pair->lock);
    int closed = open_peer(k) == NULL;
    spin_unlock_irqrestore(&k->pair->lock, f);
    return closed;
}

void kchan_close(kchan_t *k) {
    handle_drop(&k->obj);
}
