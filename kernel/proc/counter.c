/*
 * Counter objects (kernel/include/shared/handle.h). The value changes under the
 * counter's lock, and so do its signals (order: counter -> kobject)
 */

#include <proc/kobject.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/spinlock.h>
#include <mm/kheap.h>
#include <mm/uaccess.h>
#include <shared/string.h>
#include <shared/errno.h>

typedef struct counter {
    kobject_t obj;
    spinlock_t lock;
    uint64_t value;
} counter_t;

static void counter_destroy(kobject_t *o) {
    kfree(o);
}

static void counter_describe(kobject_t *o, kobj_desc_t *d) {
    snprintf(d->info, sizeof(d->info), "value=%lu",
             (unsigned long) __atomic_load_n(&((counter_t *) o)->value, __ATOMIC_RELAXED));
}

static const kobject_ops_t counter_ops = {
    .name = "counter",
    .destroy = counter_destroy,
    .describe = counter_describe,
};

kobject_t *counter_new(uint64_t value) {
    counter_t *c = kmalloc(sizeof(counter_t));
    if(c == NULL)
        return NULL;
    memset(c, 0, sizeof(*c));
    spinlock_init(&c->lock, "counter");
    c->value = value;
    kobj_init(&c->obj, H_TYPE_COUNTER, &counter_ops,
              (value ? H_SIGNAL_READABLE : 0) | (value < H_COUNTER_MAX ? H_SIGNAL_WRITABLE : 0));
    return &c->obj;
}

int counter_add(kobject_t *o, uint64_t n) {
    counter_t *c = (counter_t *) o;
    int r = 0;
    uint64_t f = spin_lock_irqsave(&c->lock);
    if(n > H_COUNTER_MAX - c->value) {
        // Who waits to add as much wakes with the next take, not at once because
        // there is room for less
        kobj_signal(o, H_SIGNAL_WRITABLE, 0);
        r = -EAGAIN;
    } else if(n) {
        c->value += n;
        // Also when it was READABLE already: each add is news for an EDGE binding
        kobj_signal(o, c->value == H_COUNTER_MAX ? H_SIGNAL_WRITABLE : 0, H_SIGNAL_READABLE);
    }
    spin_unlock_irqrestore(&c->lock, f);
    return r;
}

int counter_take(kobject_t *o, int one, uint64_t *value) {
    counter_t *c = (counter_t *) o;
    int r = 0;
    uint64_t f = spin_lock_irqsave(&c->lock);
    if(c->value == 0)
        r = -EAGAIN;
    else {
        *value = one ? 1 : c->value;
        c->value -= *value;
        kobj_signal(o, c->value ? 0 : H_SIGNAL_READABLE, H_SIGNAL_WRITABLE);
    }
    spin_unlock_irqrestore(&c->lock, f);
    return r;
}

/* ---- System calls ---- */

uint64_t sys_counter_create(uint64_t value, uint64_t flags) {
    if(flags || value > H_COUNTER_MAX)
        return (uint64_t) -EINVAL;
    kobject_t *c = counter_new(value);
    if(c == NULL)
        return (uint64_t) -ENOMEM;
    int h = handle_create(get_cur_proc(), c, H_RIGHTS_COUNTER);
    kobj_put(c);
    return (uint64_t) (int64_t) h;
}

uint64_t sys_counter_add(uint64_t h, uint64_t n) {
    kobject_t *c;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_COUNTER, H_RIGHT_WRITE, &c, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    r = n > H_COUNTER_MAX ? -EINVAL : counter_add(c, n);
    kobj_put(c);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_counter_take(uint64_t h, uint64_t flags, uint64_t value) {
    if(flags & ~(uint64_t) H_COUNTER_ONE)
        return (uint64_t) -EINVAL;
    // Checked before anything is taken
    if(!vmm_user_ok(proc_pdir(get_cur_proc()), value, sizeof(uint64_t), 1))
        return (uint64_t) -EFAULT;
    kobject_t *c;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_COUNTER, H_RIGHT_READ, &c, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    uint64_t v = 0;
    r = counter_take(c, (flags & H_COUNTER_ONE) != 0, &v);
    kobj_put(c);
    if(r == 0)
        r = copy_to_user_u64((uint64_t *) value, v);
    return (uint64_t) (int64_t) r;
}
