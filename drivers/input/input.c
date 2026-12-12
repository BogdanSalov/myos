/*
 * Input events: /dev/input/keyboard, /dev/input/mouse (include/lib/input.h)
 *
 * The keyboard and mouse drivers call input_report / input_sync from their
 * interrupt handlers. Every open of a device is a client with its own ring of
 * events, so several programs (a graphics server, evtest) all see every event.
 * A client that grabbed the device is the only one that gets its events. A
 * revoked client (INPUTIO_REVOKE, done by a seat manager when the user switches
 * away from a session) gets nothing more: read fails with ENODEV, poll reports
 * POLLERR. The kernel does not translate keys to characters (lib/keymap.c does).
 *
 * input_lock (a spinlock, interrupts off) protects the clients and their rings;
 * readers sleep on the device's wait queue and are woken after each group.
 */

#include <drivers/input.h>
#include <drivers/mouse.h>
#include <drivers/keyboard.h>
#include <fs/vfs.h>
#include <fs/devfs.h>
#include <mm/kheap.h>
#include <mm/memory.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/signal.h>
#include <proc/spinlock.h>
#include <proc/waitq.h>
#include <hal/clock.h>
#include <lib/string.h>
#include <lib/errno.h>
#include <lib/input.h>
#include <lib/poll.h>
#include <fs/poll.h>

#define QUEUE_LEN   256

typedef struct client {
    int dev;
    int nonblock;
    int revoked;                // INPUTIO_REVOKE: no more events, read -> ENODEV
    int head, tail;             // ring: events [tail, head)
    input_event_t ev[QUEUE_LEN];
    struct client *next;
} client_t;

typedef struct {
    const char *name;
    int type;
    client_t *clients;
    client_t *grab;             // NULL: every client gets the events
    waitq_t wq;
} input_dev_t;

static input_dev_t devs[INPUT_DEVS] = {
    { "PS/2 keyboard", INPUT_TYPE_KEYBOARD, NULL, NULL, WAITQ_INIT },
    { "PS/2 mouse", INPUT_TYPE_MOUSE, NULL, NULL, WAITQ_INIT },
};

static spinlock_t input_lock = SPINLOCK_INIT("input");

static int queued(client_t *c) {
    return (c->head - c->tail + QUEUE_LEN) % QUEUE_LEN;
}

/**
 * Adds an event to a client's ring (input_lock held). A full ring starts again
 * with SYN_DROPPED: the program knows it lost events
 */
static void client_push(client_t *c, input_event_t *e) {
    int next = (c->head + 1) % QUEUE_LEN;
    if(next == c->tail) {
        c->tail = c->head = 0;
        input_event_t d = { e->time_ns, EV_SYN, SYN_DROPPED, 0, 0, 0 };
        c->ev[c->head++] = d;
        next = c->head + 1;
    }
    c->ev[c->head] = *e;
    c->head = next;
}

static void deliver(int dev, input_event_t *e) {
    input_dev_t *d = &devs[dev];
    uint64_t flags = spin_lock_irqsave(&input_lock);
    if(d->grab) {
        client_push(d->grab, e);
    } else {
        for(client_t *c = d->clients; c; c = c->next)
            if(!c->revoked)
                client_push(c, e);
    }
    spin_unlock_irqrestore(&input_lock, flags);
}

void input_report(int dev, uint16_t type, uint16_t code, int32_t value, uint32_t ch) {
    if(dev < 0 || dev >= INPUT_DEVS || devs[dev].clients == NULL)
        return;
    input_event_t e = { clock_ns(), type, code, value, ch, 0 };
    deliver(dev, &e);
}

void input_sync(int dev) {
    if(dev < 0 || dev >= INPUT_DEVS || devs[dev].clients == NULL)
        return;
    input_report(dev, EV_SYN, SYN_REPORT, 0, 0);
    waitq_wake(&devs[dev].wq);
    poll_notify();
}

int input_grabbed(int dev) {
    return devs[dev].grab != NULL;
}

/* ------------------------------------------------------------------------- */
/* Files                                                                     */
/* ------------------------------------------------------------------------- */

static int dev_of(vfile_t *f) {
    return (int) (uintptr_t) f->vn->priv;
}

static int input_open(vfile_t *f) {
    client_t *c = kmalloc(sizeof(client_t));
    if(c == NULL)
        return VFS_ENOMEM;
    memset(c, 0, sizeof(*c));
    c->dev = dev_of(f);
    uint64_t flags = spin_lock_irqsave(&input_lock);
    c->next = devs[c->dev].clients;
    devs[c->dev].clients = c;
    spin_unlock_irqrestore(&input_lock, flags);
    f->priv = c;
    return 0;
}

static void input_close(vfile_t *f) {
    client_t *c = f->priv;
    if(c == NULL)
        return;
    input_dev_t *d = &devs[c->dev];
    uint64_t flags = spin_lock_irqsave(&input_lock);
    for(client_t **pp = &d->clients; *pp; pp = &(*pp)->next) {
        if(*pp == c) {
            *pp = c->next;
            break;
        }
    }
    if(d->grab == c)
        d->grab = NULL;
    spin_unlock_irqrestore(&input_lock, flags);
    f->priv = NULL;
    kfree(c);
}

#define READ_CHUNK 32

/**
 * Whole events; waits for the first one (EAGAIN without waiting in non-blocking
 * mode, EINTR on a signal or a kill)
 */
static int64_t input_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) off;
    client_t *c = f->priv;
    input_dev_t *d = &devs[c->dev];
    if(n < sizeof(input_event_t))
        return VFS_EINVAL;
    process_t *p = get_cur_proc();
    uint64_t done = 0;
    input_event_t tmp[READ_CHUNK];
    uint64_t flags = spin_lock_irqsave(&input_lock);
    while(c->revoked || queued(c) == 0) {
        if(c->revoked) {
            spin_unlock_irqrestore(&input_lock, flags);
            return -ENODEV;
        }
        if(c->nonblock || (f->mode & VFS_NONBLOCK)) {
            spin_unlock_irqrestore(&input_lock, flags);
            return -EAGAIN;
        }
        if(p && proc_interrupted(p)) {
            spin_unlock_irqrestore(&input_lock, flags);
            return VFS_EINTR;
        }
        if(waitq_sleep_lock(&d->wq, 0, &input_lock) < 0) {
            spin_unlock_irqrestore(&input_lock, flags);
            return VFS_EINTR;
        }
    }
    // Copied out of the lock (the buffer was checked by read(): no page fault
    // can wait here, but the interrupts stay off for as short as possible)
    while(done + sizeof(input_event_t) <= n && queued(c) > 0) {
        int k = 0;
        while(k < READ_CHUNK && queued(c) > 0 && done + (k + 1) * sizeof(input_event_t) <= n) {
            tmp[k++] = c->ev[c->tail];
            c->tail = (c->tail + 1) % QUEUE_LEN;
        }
        spin_unlock_irqrestore(&input_lock, flags);
        memcpy((uint8_t *) buf + done, tmp, k * sizeof(input_event_t));
        done += k * sizeof(input_event_t);
        flags = spin_lock_irqsave(&input_lock);
    }
    spin_unlock_irqrestore(&input_lock, flags);
    return done;
}

/**
 * Injected events (opened "r+"): to every client like the device's own (not to
 * the terminal). Only whole events
 */
static int64_t input_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) off;
    client_t *c = f->priv;
    if(c->revoked)
        return -ENODEV;
    if(n % sizeof(input_event_t))
        return VFS_EINVAL;
    const input_event_t *in = buf;
    for(uint64_t i = 0; i < n / sizeof(input_event_t); i++) {
        input_event_t e = in[i];
        e.time_ns = clock_ns();
        deliver(c->dev, &e);
    }
    waitq_wake(&devs[c->dev].wq);
    poll_notify();
    return n;
}

static int input_ioctl(vfile_t *f, uint64_t req, void *arg) {
    client_t *c = f->priv;
    input_dev_t *d = &devs[c->dev];
    process_t *p = get_cur_proc();
    int r = 0;
    switch(req) {
        case INPUTIO_GET_INFO: {
            if(p == NULL || !vmm_user_ok(p->pdir, (vmm_addr_t) arg, sizeof(input_info_t), 1))
                return -EFAULT;
            input_info_t info;
            memset(&info, 0, sizeof(info));
            strncpy(info.name, d->name, sizeof(info.name) - 1);
            info.type = d->type;
            info.grabbed = d->grab != NULL;
            if(c->dev == INPUT_DEV_MOUSE) {
                mouse_info_t *m = get_mouse_info();
                info.x = m->x;
                info.y = m->y;
                info.buttons = m->button;
                info.has_wheel = mouse_has_wheel();
            } else {
                info.mods = keyboard_mods();
            }
            memcpy(arg, &info, sizeof(info));
            return 0;
        }
        case INPUTIO_NONBLOCK:
            c->nonblock = arg != NULL;
            return 0;
        case INPUTIO_GRAB: {
            uint64_t flags = spin_lock_irqsave(&input_lock);
            if(c->revoked) {
                r = -ENODEV;
            } else if(arg) {
                if(d->grab && d->grab != c)
                    r = -EBUSY;
                else
                    d->grab = c;
            } else if(d->grab == c) {
                d->grab = NULL;
            }
            spin_unlock_irqrestore(&input_lock, flags);
            return r;
        }
        case INPUTIO_PENDING: {
            uint64_t flags = spin_lock_irqsave(&input_lock);
            r = queued(c);
            spin_unlock_irqrestore(&input_lock, flags);
            return r;
        }
        case INPUTIO_REVOKE: {
            // For good: the open stays, but gets no more events
            uint64_t flags = spin_lock_irqsave(&input_lock);
            c->revoked = 1;
            c->head = c->tail = 0;
            if(d->grab == c)
                d->grab = NULL;
            spin_unlock_irqrestore(&input_lock, flags);
            waitq_wake(&d->wq);
            poll_notify();
            return 0;
        }
        case INPUTIO_FLUSH: {
            uint64_t flags = spin_lock_irqsave(&input_lock);
            c->head = c->tail = 0;
            spin_unlock_irqrestore(&input_lock, flags);
            return 0;
        }
    }
    return -ENOTTY;
}

// POLLIN: events queued; POLLOUT: open for injection; POLLIN | POLLERR: revoked
static int input_poll(vfile_t *f) {
    client_t *c = f->priv;
    if(c->revoked)
        return POLLIN | POLLERR;
    uint64_t flags = spin_lock_irqsave(&input_lock);
    int ev = queued(c) ? POLLIN : 0;
    spin_unlock_irqrestore(&input_lock, flags);
    if(f->mode & VFS_WRITE)
        ev |= POLLOUT;
    return ev;
}

static const file_ops_t input_ops = {
    .open = input_open,
    .read = input_read,
    .write = input_write,
    .close = input_close,
    .ioctl = input_ioctl,
    .poll = input_poll,
    .stream = 1,
};

void input_register_devices() {
    devfs_register("input/keyboard", &input_ops, 0, (void *) (uintptr_t) INPUT_DEV_KEYBOARD);
    devfs_register("input/mouse", &input_ops, 0, (void *) (uintptr_t) INPUT_DEV_MOUSE);
}
