/*
 * Input devices as channels (kernel/include/shared/input.h): the keyboard and the
 * mouse (every pointing device) of the kernel's drivers.
 *
 * The drivers call input_report / input_sync from their interrupt handlers:
 * the events go into the device's ring (input_lock, interrupts off), and a
 * sync makes them a whole group and wakes the "input" kernel thread. That
 * thread sends them, as INPUT_MSG_EVENTS messages of whole groups, to every
 * connection: a channel whose one end stays here (proc/kchannel.h) and whose
 * other end is a handle of the program that called mx_input_connect
 * (normally seatd only). The program writing to its end lands in input_recv:
 * GET_INFO is answered at once, EVENTS are injected like the device's own.
 *
 * Nothing is kept while nobody listens. Lost events (the ring full, or a
 * connection whose 256 messages are not read) become one EV_SYN /
 * SYN_DROPPED in front of the next events that fit. The kernel does not
 * translate keys to characters (lib/libinput/keymap.c does).
 *
 * Locks: input_lock (spinlock, irq-safe) guards the rings; conn_lock (a
 * mutex, thread context) the list of connections, taken before a channel's
 * lock (kchan_write).
 */

#include <drivers/random.h>
#include <drivers/input.h>
#include <drivers/mouse.h>
#include <drivers/keyboard.h>
#include <mm/kheap.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/spinlock.h>
#include <proc/mutex.h>
#include <proc/waitq.h>
#include <proc/kchannel.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/handle.h>
#include <shared/input.h>
#include <proc/handle.h>
#include <mm/paging.h>
#include <proc/subject.h>

#define RING_LEN    512

typedef struct {
    const char *name;
    int type;
    input_event_t ring[RING_LEN];
    int head;                   // next free slot
    int commit;                 // events [tail, commit) are whole groups, ready to send
    int tail;
    int overflow;               // the ring was full: SYN_DROPPED to everyone
    volatile int readers;       // connections (events are dropped at once without any)
} input_dev_t;

static input_dev_t devs[INPUT_DEVS] = {
    { .name = "PS/2 keyboard", .type = INPUT_TYPE_KEYBOARD },
    { .name = "mouse", .type = INPUT_TYPE_MOUSE },
};

typedef struct conn {
    struct conn *next;
    int dev;
    int dropped;                // a message did not fit: SYN_DROPPED goes first
    kchan_t *k;
} conn_t;

static spinlock_t input_lock = SPINLOCK_INIT("input");
static mutex_t conn_lock = MUTEX_INIT;
static conn_t *conns;
static waitq_t input_wq = WAITQ_INIT;
static volatile int sweep;      // a program closed its end: drop such connections
static int thread_started;

// The ring is full when head + 1 == tail (input_lock held)
static void ring_push(input_dev_t *d, const input_event_t *e) {
    int next = (d->head + 1) % RING_LEN;
    if(next == d->tail) {
        // Everything waiting is thrown away; the readers hear about it
        d->head = d->commit = d->tail = 0;
        d->overflow = 1;
        next = 1;
    }
    d->ring[d->head] = *e;
    d->head = next;
}

void input_report(int dev, uint16_t type, uint16_t code, int32_t value, uint32_t ch) {
    add_input_randomness(type, code, value);
    if(dev < 0 || dev >= INPUT_DEVS || devs[dev].readers == 0)
        return;
    input_event_t e = { clock_ns(), type, code, value, ch, 0 };
    uint64_t f = spin_lock_irqsave(&input_lock);
    ring_push(&devs[dev], &e);
    spin_unlock_irqrestore(&input_lock, f);
}

void input_sync(int dev) {
    if(dev < 0 || dev >= INPUT_DEVS || devs[dev].readers == 0)
        return;
    input_event_t e = { clock_ns(), EV_SYN, SYN_REPORT, 0, 0, 0 };
    uint64_t f = spin_lock_irqsave(&input_lock);
    ring_push(&devs[dev], &e);
    devs[dev].commit = devs[dev].head;
    spin_unlock_irqrestore(&input_lock, f);
    waitq_wake(&input_wq);
}

/**
 * The next message's events of d: up to INPUT_MSG_MAX_EVENTS whole events,
 * cut after a SYN_REPORT when there are more. *lost: the ring overflowed
 */
static int take_batch(input_dev_t *d, input_event_t *out, int *lost) {
    uint64_t f = spin_lock_irqsave(&input_lock);
    *lost = d->overflow;
    d->overflow = 0;
    int avail = (d->commit - d->tail + RING_LEN) % RING_LEN;
    int n = avail < INPUT_MSG_MAX_EVENTS ? avail : INPUT_MSG_MAX_EVENTS;
    if(avail > n) {
        int cut = 0;
        for(int i = 0; i < n; i++) {
            input_event_t *e = &d->ring[(d->tail + i) % RING_LEN];
            if(e->type == EV_SYN && e->code == SYN_REPORT)
                cut = i + 1;
        }
        if(cut)
            n = cut;
    }
    for(int i = 0; i < n; i++)
        out[i] = d->ring[(d->tail + i) % RING_LEN];
    d->tail = (d->tail + n) % RING_LEN;
    spin_unlock_irqrestore(&input_lock, f);
    return n;
}

static void dropped_msg(input_msg_t *m) {
    memset(m, 0, INPUT_MSG_SIZE(1));
    m->type = INPUT_MSG_EVENTS;
    m->count = 1;
    m->ev[0].time_ns = clock_ns();
    m->ev[0].type = EV_SYN;
    m->ev[0].code = SYN_DROPPED;
}

/**
 * m to connection c (conn_lock held), with a SYN_DROPPED first if it lost
 * some: 0, or -EPIPE (the program's end is gone)
 */
static int conn_send(conn_t *c, input_msg_t *m, uint32_t size) {
    if(c->dropped) {
        input_msg_t d;
        dropped_msg(&d);
        int r = kchan_write(c->k, &d, INPUT_MSG_SIZE(1));
        if(r == -EPIPE)
            return r;
        if(r < 0)
            return 0;       // still full: m is lost too
        c->dropped = 0;
    }
    int r = kchan_write(c->k, m, size);
    if(r == -EPIPE)
        return r;
    if(r < 0)
        c->dropped = 1;
    return 0;
}

static void conn_free(conn_t *c) {
    __atomic_sub_fetch(&devs[c->dev].readers, 1, __ATOMIC_ACQ_REL);
    kchan_close(c->k);
    kfree(c);
}

// Drops the connections whose program end is gone (conn_lock held)
static void sweep_closed() {
    sweep = 0;
    for(conn_t **pp = &conns; *pp;) {
        conn_t *c = *pp;
        if(kchan_peer_closed(c->k)) {
            *pp = c->next;
            conn_free(c);
        } else {
            pp = &c->next;
        }
    }
}

/**
 * Sends what device dev has (thread "input"): 1 if there was something
 */
static int forward(int dev, input_msg_t *m) {
    int lost = 0;
    int n = take_batch(&devs[dev], m->ev, &lost);
    if(n == 0 && !lost)
        return 0;
    mutex_lock(&conn_lock);
    for(conn_t **pp = &conns; *pp;) {
        conn_t *c = *pp;
        if(c->dev == dev) {
            if(lost)
                c->dropped = 1;
            m->type = INPUT_MSG_EVENTS;
            m->count = n;
            if(n && conn_send(c, m, INPUT_MSG_SIZE(n)) == -EPIPE) {
                *pp = c->next;
                conn_free(c);
                continue;
            }
        }
        pp = &c->next;
    }
    mutex_unlock(&conn_lock);
    return 1;
}

static void input_main() {
    input_msg_t *m = kmalloc(sizeof(input_msg_t));
    if(m == NULL)
        return;
    while(1) {
        uint32_t seq = waitq_seq(&input_wq);
        int any = 0;
        for(int d = 0; d < INPUT_DEVS; d++)
            any |= forward(d, m);
        if(sweep) {
            mutex_lock(&conn_lock);
            sweep_closed();
            mutex_unlock(&conn_lock);
        }
        if(any)
            continue;
        uint64_t f = irq_save();
        waitq_reason("input");
        waitq_sleep_seq(&input_wq, seq, 0);
        irq_restore(f);
    }
}

/* ------------------------------------------------------------------------- */
/* Connections                                                               */
/* ------------------------------------------------------------------------- */

static void fill_info(int dev, input_msg_t *m) {
    memset(m, 0, INPUT_INFO_SIZE);
    m->type = INPUT_MSG_INFO;
    input_info_t *info = &m->info;
    strncpy(info->name, devs[dev].name, sizeof(info->name) - 1);
    info->type = devs[dev].type;
    info->readers = devs[dev].readers;
    if(dev == INPUT_DEV_MOUSE) {
        mouse_info_t *mi = get_mouse_info();
        info->x = mi->x;
        info->y = mi->y;
        info->buttons = mi->button;
        info->has_wheel = mouse_has_wheel();
    } else {
        info->mods = keyboard_mods();
    }
}

/**
 * A program wrote to its end (its system call, no locks held)
 */
static int input_recv(kchan_t *k, void *ctx, const void *bytes, uint32_t n) {
    int dev = (int) (uintptr_t) ctx;
    const input_msg_t *in = bytes;
    if(n < INPUT_MSG_HDR)
        return -EINVAL;
    if(in->type == INPUT_MSG_GET_INFO) {
        if(n != INPUT_MSG_HDR)
            return -EINVAL;
        input_msg_t m;
        fill_info(dev, &m);
        int r = kchan_write(k, &m, INPUT_INFO_SIZE);
        return r == -EPIPE ? 0 : r;
    }
    if(in->type != INPUT_MSG_EVENTS || in->count == 0 || in->count > INPUT_MSG_MAX_EVENTS ||
       n != INPUT_MSG_SIZE(in->count))
        return -EINVAL;
    // One whole group, stamped now, like the device's own
    uint64_t now = clock_ns();
    uint64_t f = spin_lock_irqsave(&input_lock);
    for(uint32_t i = 0; i < in->count; i++) {
        input_event_t e = in->ev[i];
        e.time_ns = now;
        e.reserved = 0;
        ring_push(&devs[dev], &e);
    }
    devs[dev].commit = devs[dev].head;
    spin_unlock_irqrestore(&input_lock, f);
    waitq_wake(&input_wq);
    return 0;
}

static void input_peer_closed(kchan_t *k, void *ctx) {
    (void) k;
    (void) ctx;
    sweep = 1;
    waitq_wake(&input_wq);
}

static const kchan_ops_t input_kops = {
    .recv = input_recv,
    .peer_closed = input_peer_closed,
};

uint64_t sys_input_connect(uint64_t dev, uint64_t flags, uint64_t out) {
    if(flags)
        return (uint64_t) -EINVAL;
    if(dev >= INPUT_DEVS)
        return (uint64_t) -ENOENT;
    if(!subject_privileged(H_SUBJECT_PRIV_INPUT))
        return (uint64_t) -EPERM;
    process_t *p = get_cur_proc();
    if(!vmm_user_ok(proc_pdir(p), out, sizeof(int32_t), 1))
        return (uint64_t) -EFAULT;
    if(!__atomic_exchange_n(&thread_started, 1, __ATOMIC_ACQ_REL))
        start_kernel_proc("input", &input_main);
    conn_t *c = kmalloc(sizeof(conn_t));
    if(c == NULL)
        return (uint64_t) -ENOMEM;
    memset(c, 0, sizeof(*c));
    c->dev = (int) dev;
    int h = kchan_create(p, H_RIGHTS_CHANNEL, &input_kops, (void *) (uintptr_t) dev, &c->k);
    if(h < 0) {
        kfree(c);
        return (uint64_t) (int64_t) h;
    }
    mutex_lock(&conn_lock);
    sweep_closed();
    __atomic_add_fetch(&devs[dev].readers, 1, __ATOMIC_ACQ_REL);
    // The first message: what the device is (no event can come before it:
    // the thread sends under conn_lock)
    input_msg_t *m = kmalloc(sizeof(input_msg_t));
    if(m) {
        fill_info((int) dev, m);
        kchan_write(c->k, m, INPUT_INFO_SIZE);
        kfree(m);
    }
    c->next = conns;
    conns = c;
    mutex_unlock(&conn_lock);
    int32_t hv = h;
    if(!vmm_user_ok(proc_pdir(p), out, sizeof(hv), 1)) {
        handle_close(p, h);         // the thread drops the connection
        return (uint64_t) -EFAULT;
    }
    memcpy((void *) out, &hv, sizeof(hv));
    return 0;
}
