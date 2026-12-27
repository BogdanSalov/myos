/*
 * Who waits for whom, as records (MX_INFO_WAITS, MX_INFO_WAIT_OBJECTS). The kernel only
 * tells what it sees; that nobody is left who could wake a thread is found by who
 * reads it all (system/bin/diag). Nothing is written down when a thread goes to sleep:
 * while it is kept from waking, what it waits for is read from its own stack
 */

#include <arch/x86_64/clock.h>
#include <arch/x86_64/idt.h>
#include <panic.h>
#include <proc/kobject.h>
#include <proc/mutex.h>
#include <proc/sched.h>
#include <proc/waits.h>
#include <shared/string.h>

uint32_t wait_class(const char *what) {
    static const struct {
        const char *what;
        uint32_t wait_class;
    } reasons[] = {
        {"futex", MX_WAIT_LOCK}, {"mutex", MX_WAIT_LOCK},
        {"handles", MX_WAIT_MESSAGE}, {"port", MX_WAIT_MESSAGE}, {"eventfd", MX_WAIT_MESSAGE},
        {"poll", MX_WAIT_INPUT}, {"tty", MX_WAIT_INPUT}, {"pipe", MX_WAIT_INPUT},
        {"input", MX_WAIT_INPUT}, {"serial", MX_WAIT_INPUT},
        {"sleep", MX_WAIT_TIME}, {"timers", MX_WAIT_TIME}, {"timerfd", MX_WAIT_TIME},
        {"disk", MX_WAIT_DISK}, {"usb", MX_WAIT_DISK},
        {"socket", MX_WAIT_NETWORK}, {"packets", MX_WAIT_NETWORK},
        {"waitpid", MX_WAIT_CHILD}, {"vfork", MX_WAIT_CHILD},
    };
    for(uint32_t i = 0; what && i < sizeof(reasons) / sizeof(reasons[0]); i++)
        if(reasons[i].what[0] == what[0] && strcmp(reasons[i].what, what) == 0)
            return reasons[i].wait_class;
    return MX_WAIT_OTHER;
}

// Every thread that sleeps, held asleep for fn(t, b)
static void each_sleeper(void (*fn)(thread_t *t, void *b), info_buf_t *b) {
    uint64_t f = sched_lock_irqsave();
    process_t *p = sched_first();
    for(int i = 0; i < get_nproc(); i++, p = p->next) {
        thread_t *t = p->thread_list;
        for(int k = 0; k < p->threads; k++, t = t->next)
            sched_with_sleeper(t, fn, b);
    }
    sched_unlock_irqrestore(f);
}

static void walk_stack(thread_t *t, mx_wait_record_t *r) {
    uint64_t low = t->kernel_rsp, high = t->kernel_stack_top;
    if(low < (uint64_t) t->kernel_stack || low + sizeof(struct regs) > high)
        return;
    const struct regs *regs = (const struct regs *) low;
    uint64_t rip = regs->rip, rbp = regs->rbp;
    for(int n = 0; n < MX_WAIT_FRAMES; n++) {
        uint64_t off;
        const char *name = ksym_lookup(rip, &off);
        if(name == NULL)
            break;              // the end: from here on it is the program
        strlcpy(r->stack[n], name, sizeof(r->stack[0]));
        if(rbp <= low || rbp + 16 > high || (rbp & 7))
            break;
        rip = ((const uint64_t *) rbp)[1] - 1;      // inside the call instruction
        low = rbp;
        rbp = ((const uint64_t *) rbp)[0];
    }
}

static void fill_wait(thread_t *t, void *arg) {
    mx_wait_record_t *r = info_next(arg);
    if(r == NULL)
        return;
    process_t *p = thread_proc(t);
    uint64_t now = clock_ns();
    r->pid = p->thread_list->pid;
    r->tid = t->pid;
    strlcpy(r->name, p->name, sizeof(r->name));
    strlcpy(r->what, thread_wait_name(t), sizeof(r->what));
    r->timeout_ms = !t->wait_timeout ? -1 : t->wake_at > now ? (int64_t) ((t->wake_at - now) / NSEC_PER_MSEC) : 0;
    r->asleep_ms = now > t->off_since ? (now - t->off_since) / NSEC_PER_MSEC : 0;
    if(t->wait_mutex)
        r->owner_tid = t->wait_mutex->owner;
    if(strcmp(r->what, "futex") == 0 && t->futex_space == (uint64_t) proc_pdir(p))
        r->address = t->futex_addr;
    r->objects = (uint32_t) t->wait_n;
    walk_stack(t, r);
}

void waits_list(info_buf_t *b) {
    each_sleeper(fill_wait, b);
}

static void fill_objects(thread_t *t, void *arg) {
    for(int i = 0; i < t->wait_n; i++) {
        mx_wait_object_record_t *r = info_next(arg);
        if(r == NULL)
            continue;
        const kobj_wait_item_t *it = &t->wait_items[i];
        r->tid = t->pid;
        r->signals = it->mask;
        r->koid = it->obj->koid;
        r->type = it->obj->type;
    }
}

void wait_objects_list(info_buf_t *b) {
    each_sleeper(fill_objects, b);
}
