/*
 * eventfd and timerfd of Linux: files for a counter (kernel/proc/counter.c) and a
 * timer (kernel/proc/ktimer.c). A blocking read or write is the operation of the
 * object, and a wait for its signal while that says EAGAIN.
 */

#include <fs/epoll.h>
#include <fs/objfile.h>
#include <proc/hobjects.h>
#include <proc/fd.h>
#include <mm/uaccess.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/time.h>
#include <shared/sys/epoll.h>

#define R(v)    ((uint64_t) (int64_t) (v))

// After EAGAIN of the object: 0 to try again
static int wait_for(vfile_t *f, uint32_t signal, const char *what) {
    return (f->mode & VFS_NONBLOCK) ? -EAGAIN : kobj_wait_signal(f->priv, signal, -1, what);
}

/* ---- eventfd: the tag is EFD_SEMAPHORE or 0 ---- */

static int64_t eventfd_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) off;
    if(n < sizeof(uint64_t))
        return -EINVAL;
    uint64_t v;
    int r;
    while((r = counter_take(f->priv, objfile_tag(f) == EFD_SEMAPHORE, &v)) == -EAGAIN)
        if((r = wait_for(f, H_SIGNAL_READABLE, "eventfd")) < 0)
            return r;
    memcpy(buf, &v, sizeof(v));
    return sizeof(v);
}

static int64_t eventfd_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) off;
    uint64_t v;
    if(n < sizeof(v))
        return -EINVAL;
    memcpy(&v, buf, sizeof(v));
    if(v > H_COUNTER_MAX)
        return -EINVAL;
    int r;
    while(counter_add(f->priv, v) == -EAGAIN)
        if((r = wait_for(f, H_SIGNAL_WRITABLE, "eventfd")) < 0)
            return r;
    return sizeof(v);
}

static const file_ops_t eventfd_ops = { .read = eventfd_read, .write = eventfd_write, OBJFILE_OPS };

uint64_t sys_eventfd2(uint64_t value, uint64_t flags) {
    if(flags & ~(uint64_t) (EFD_SEMAPHORE | EFD_CLOEXEC | EFD_NONBLOCK))
        return R(-EINVAL);
    kobject_t *c = counter_new((uint32_t) value);
    if(c == NULL)
        return R(-ENOMEM);
    int fd = objfile_install(c, &eventfd_ops, (int) (flags & EFD_SEMAPHORE), (int) flags);
    kobj_put(c);
    return R(fd);
}

uint64_t sys_eventfd(uint64_t value) {
    return sys_eventfd2(value, 0);
}

/* ---- timerfd: the tag is the clock ---- */

static int64_t timerfd_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) off;
    if(n < sizeof(uint64_t))
        return -EINVAL;
    uint64_t v;
    int r;
    while((v = ktimer_ack(f->priv)) == 0)
        if((r = wait_for(f, H_SIGNAL_SIGNALED, "timerfd")) < 0)
            return r;
    memcpy(buf, &v, sizeof(v));
    return sizeof(v);
}

static const file_ops_t timerfd_ops = { .read = timerfd_read, OBJFILE_OPS };

uint64_t sys_timerfd_create(uint64_t clock, uint64_t flags) {
    if((flags & ~(uint64_t) (TFD_NONBLOCK | TFD_CLOEXEC)) ||
       (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC && clock != CLOCK_BOOTTIME))
        return R(-EINVAL);
    kobject_t *t = ktimer_new();
    if(t == NULL)
        return R(-ENOMEM);
    int fd = objfile_install(t, &timerfd_ops, (int) clock, (int) flags);
    kobj_put(t);
    return R(fd);
}

static int from_ts(const struct timespec *ts, uint64_t *ns) {
    if(ts->tv_sec < 0 || ts->tv_nsec < 0 || (uint64_t) ts->tv_nsec >= NSEC_PER_SEC)
        return -EINVAL;
    uint64_t max = 0x7FFFFFFFFFFFFFFFull / NSEC_PER_SEC - 1;
    *ns = ((uint64_t) ts->tv_sec > max ? max : (uint64_t) ts->tv_sec) * NSEC_PER_SEC + (uint64_t) ts->tv_nsec;
    return 0;
}

static struct timespec to_ts(uint64_t ns) {
    return (struct timespec) { (int64_t) (ns / NSEC_PER_SEC), (int64_t) (ns % NSEC_PER_SEC) };
}

// The time left (0: not armed, never 0 when it is) and the period
static struct itimerspec time_left(kobject_t *t) {
    uint64_t deadline, period, now = clock_ns();
    struct itimerspec v;
    int armed = ktimer_get(t, &deadline, &period);
    v.it_value = to_ts(!armed ? 0 : deadline > now ? deadline - now : 1);
    v.it_interval = to_ts(period);
    return v;
}

static kobject_t *get_timerfd(uint64_t fd, vfile_t **f, int *err) {
    *f = fd_borrow((int) fd);
    *err = *f ? -EINVAL : -EBADF;
    return objfile_get(*f, &timerfd_ops);
}

uint64_t sys_timerfd_gettime(uint64_t fd, uint64_t value) {
    vfile_t *f;
    int err;
    kobject_t *t = get_timerfd(fd, &f, &err);
    if(t == NULL)
        return R(err);
    struct itimerspec v = time_left(t);
    return R(copy_to_user((void *) value, &v, sizeof(v)));
}

uint64_t sys_timerfd_settime(uint64_t fd, uint64_t flags, uint64_t new, uint64_t old) {
    struct itimerspec v;
    uint64_t at, period;
    if(copy_from_user(&v, (const void *) new, sizeof(v)) < 0)
        return R(-EFAULT);
    // CANCEL_ON_SET has nothing to do: the date is never set while the system runs
    if((flags & ~(uint64_t) (TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET)) ||
       from_ts(&v.it_value, &at) < 0 || from_ts(&v.it_interval, &period) < 0)
        return R(-EINVAL);
    vfile_t *f;
    int err;
    kobject_t *t = get_timerfd(fd, &f, &err);
    if(t == NULL)
        return R(err);
    if(old) {
        struct itimerspec o = time_left(t);
        if(copy_to_user((void *) old, &o, sizeof(o)) < 0)
            return R(-EFAULT);
    }
    if(at == 0) {
        ktimer_cancel(t);
        return 0;
    }
    if(!(flags & TFD_TIMER_ABSTIME))
        at = ktimer_after(at);
    else if(objfile_tag(f) == CLOCK_REALTIME) {
        // The timer counts from boot
        uint64_t boot = clock_realtime_ns() - clock_ns();
        at = at > boot ? at - boot : 0;
    }
    if(period && period < H_TIMER_MIN_PERIOD)
        period = H_TIMER_MIN_PERIOD;
    ktimer_set(t, at, period);
    return 0;
}
