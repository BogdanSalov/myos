/*
 * Process and thread objects behind handles (kernel/include/proc/task.h,
 * kernel/include/shared/handle.h): TERMINATED when they end, the exit status kept in
 * the object, h_process_kill, the kernel side of h_process_spawn, and the processes
 * and threads made step by step (process_create, thread_create).
 *
 * A process_t / thread_t holds one reference to its object (hobj). The
 * object reaches its process only through po->p, set while the process is
 * in the process list and read under sched_lock (a listed process holds the
 * list's reference, so a proc ref taken there is safe). A thread object has
 * no pointer back: it only needs its signals, set when the thread stops.
 *
 * What hasn't started belongs to its object (fresh): the process_t or thread_t
 * goes with the last handle, with a kill, or it starts, and then it lives as
 * any other. Only one of these gets it: fresh is taken under sched_lock.
 *
 * Reaping: a process started by h_process_spawn (autoreap) is removed by the
 * kernel once it has stopped and the last handle to it is gone: by
 * on_zero_handles if it stopped first, else by the "reaper" kernel thread
 * (proc_autoreap, woken by proc_exit_notify). waitpid by the parent works as
 * well; remove_proc's reaped flag makes the first one win.
 */

#include <proc/task.h>
#include <proc/handle.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/signal.h>
#include <proc/init.h>
#include <proc/subject.h>
#include <proc/fd.h>
#include <mm/aspace.h>
#include <mm/uaccess.h>
#include <arch/x86_64/memory_layout.h>
#include <mm/kheap.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <panic.h>

typedef struct proc_obj {
    kobject_t obj;              // first: the handle code sees a kobject_t
    process_t *p;               // while it is listed (sched_lock), else NULL
    process_t *fresh;           // not started yet: ours (sched_lock)
    mutex_t start_lock;         // process_start against the end of fresh
    int pid;
    int autoreap;               // started by a handle call: reaped when no handle is left
    volatile uint32_t flags;    // H_TASK_EXITED
    volatile int status;        // wait status, once exited
} proc_obj_t;

typedef struct thread_obj {
    kobject_t obj;
    volatile int tid;           // sched_lock (exec may swap ids)
    int pid;
    volatile uint32_t flags;
    thread_t *fresh;            // not started yet: ours, with a reference to its process (sched_lock)
} thread_obj_t;

#define PO(o)   ((proc_obj_t *) (o))
#define TO(o)   ((thread_obj_t *) (o))

static void task_obj_destroy(kobject_t *o) {
    kfree(o);
}

static void proc_obj_zero_handles(kobject_t *o);
static void thread_obj_zero_handles(kobject_t *o);

// "pid=12", "pid=12 exit=0", "pid=12 signal=9"
static void proc_obj_describe(kobject_t *o, kobj_desc_t *d) {
    proc_obj_t *po = PO(o);
    int n = snprintf(d->info, sizeof(d->info), "pid=%d%s", po->pid,
                     __atomic_load_n(&po->fresh, __ATOMIC_RELAXED) ? " new" : "");
    if(__atomic_load_n(&po->flags, __ATOMIC_ACQUIRE) & H_TASK_EXITED) {
        int s = po->status;
        if((s & 0x7f) == 0)
            snprintf(d->info + n, sizeof(d->info) - n, " exit=%d", (s >> 8) & 0xff);
        else
            snprintf(d->info + n, sizeof(d->info) - n, " signal=%d", s & 0x7f);
    }
}

static void thread_obj_describe(kobject_t *o, kobj_desc_t *d) {
    thread_obj_t *to = TO(o);
    snprintf(d->info, sizeof(d->info), "tid=%d pid=%d%s", __atomic_load_n(&to->tid, __ATOMIC_RELAXED), to->pid,
             (__atomic_load_n(&to->flags, __ATOMIC_ACQUIRE) & H_TASK_EXITED) ? " exited" : "");
}

static const kobject_ops_t proc_obj_ops = {
    .name = "process",
    .destroy = task_obj_destroy,
    .on_zero_handles = proc_obj_zero_handles,
    .describe = proc_obj_describe,
};

static const kobject_ops_t thread_obj_ops = {
    .name = "thread",
    .destroy = task_obj_destroy,
    .on_zero_handles = thread_obj_zero_handles,
    .describe = thread_obj_describe,
};

static proc_obj_t *proc_obj_new(int pid, int autoreap) {
    proc_obj_t *po = kmalloc(sizeof(proc_obj_t));
    if(po == NULL)
        return NULL;
    memset(po, 0, sizeof(proc_obj_t));
    kobj_init(&po->obj, H_TYPE_PROCESS, &proc_obj_ops, 0);
    static const mutex_t lock_init = MUTEX_INIT;
    po->start_lock = lock_init;
    po->pid = pid;
    po->autoreap = autoreap;
    return po;
}

static thread_obj_t *thread_obj_new(int tid, int pid) {
    thread_obj_t *to = kmalloc(sizeof(thread_obj_t));
    if(to == NULL)
        return NULL;
    memset(to, 0, sizeof(thread_obj_t));
    kobj_init(&to->obj, H_TYPE_THREAD, &thread_obj_ops, 0);
    to->tid = tid;
    to->pid = pid;
    return to;
}

// The process that hasn't started, now the caller's, or NULL
static process_t *take_fresh(proc_obj_t *po) {
    uint64_t f = sched_lock_irqsave();
    process_t *p = po->fresh;
    po->fresh = NULL;
    sched_unlock_irqrestore(f);
    return p;
}

// p with a new reference if it ended and may be reaped by us (sched_lock held)
static process_t *reapable_locked(proc_obj_t *po) {
    process_t *p = po->p;
    if(p == NULL || p->state != PROC_STOPPED || p->reaped)
        return NULL;
    __atomic_add_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    return p;
}

// The last handle went: a spawned process that ended goes now, and one that never started
static void proc_obj_zero_handles(kobject_t *o) {
    proc_obj_t *po = PO(o);
    if(!po->autoreap)
        return;
    mutex_lock(&po->start_lock);
    process_t *fresh = take_fresh(po);
    mutex_unlock(&po->start_lock);
    if(fresh) {
        process_discard(fresh);
        return;
    }
    uint64_t f = sched_lock_irqsave();
    process_t *p = reapable_locked(po);
    sched_unlock_irqrestore(f);
    if(p)
        proc_remove(p);
}

static void drop_thread(thread_t *t) {
    process_t *p = thread_proc(t);
    free_thread(t);
    proc_put(p);
}

static void thread_obj_zero_handles(kobject_t *o) {
    uint64_t f = sched_lock_irqsave();
    thread_t *t = TO(o)->fresh;
    TO(o)->fresh = NULL;
    sched_unlock_irqrestore(f);
    if(t)
        drop_thread(t);
}

/* ---- Hooks of kernel/proc/proc.c and kernel/proc/sched.c ---- */

void task_exited_locked(process_t *p, thread_t *t) {
    if(t->hobj) {
        __atomic_or_fetch(&TO(t->hobj)->flags, H_TASK_EXITED, __ATOMIC_RELEASE);
        kobj_signal(t->hobj, 0, H_SIGNAL_TERMINATED);
    }
    if(p->state == PROC_STOPPED && p->hobj) {
        proc_obj_t *po = PO(p->hobj);
        po->status = proc_wait_status(p->exit_code);
        __atomic_or_fetch(&po->flags, H_TASK_EXITED, __ATOMIC_RELEASE);
        kobj_signal(p->hobj, 0, H_SIGNAL_TERMINATED);
    }
}

void task_thread_renamed(thread_t *t) {
    if(t->hobj)
        TO(t->hobj)->tid = t->pid;
}

kobject_t *task_proc_detach(process_t *p) {
    kobject_t *o = p->hobj;
    p->hobj = NULL;
    if(o && PO(o)->p == p)
        PO(o)->p = NULL;
    return o;
}

void task_proc_free(process_t *p) {
    // Never listed (a failed start) or already detached: nobody reads po->p
    kobject_t *o = p->hobj;
    p->hobj = NULL;
    if(o) {
        PO(o)->p = NULL;
        kobj_put(o);
    }
    kfree(p->h_startup);
    p->h_startup = NULL;
    p->h_startup_n = 0;
}

void task_thread_free(thread_t *t) {
    kobject_t *o = t->hobj;
    t->hobj = NULL;
    kobj_put(o);
}

void task_exec(process_t *p) {
    int32_t *v = p->h_startup;
    p->h_startup = NULL;
    p->h_startup_n = 0;
    kfree(v);
}

int task_reap_ready(process_t *p) {
    kobject_t *o = p->hobj;
    return o && PO(o)->autoreap && PO(o)->p == p && p->state == PROC_STOPPED && !p->reaped &&
           __atomic_load_n(&o->handles, __ATOMIC_ACQUIRE) == 0;
}

/* ---- h_process_spawn ---- */

// The handles hv can be moved out of the table of me: present, with TRANSFER, not twice
static int handles_check(process_t *me, const int32_t *hv, uint32_t n) {
    if(n > H_SPAWN_MAX_HANDLES)
        return -EINVAL;
    for(uint32_t i = 0; i < n; i++) {
        for(uint32_t j = 0; j < i; j++)
            if(hv[j] == hv[i])
                return -EINVAL;
        kobject_t *x;
        int r = handle_get(me, hv[i], 0, H_RIGHT_TRANSFER, &x, NULL);
        if(r < 0)
            return r;
        kobj_put(x);
    }
    return 0;
}

int task_spawn_begin(task_spawn_t *s, const int32_t *hv, uint32_t n, int flags) {
    process_t *me = get_cur_proc();
    memset(s, 0, sizeof(*s));
    int r = handles_check(me, hv, n);
    if(r < 0)
        return r;
    memcpy(s->hv, hv, n * sizeof(int32_t));
    s->n = n;
    // spawn (1000) children are reaped by waitpid, and the caller gets no handle
    int waitpid_only = flags & TASK_SPAWN_NO_HANDLE;
    proc_obj_t *po = proc_obj_new(0, !waitpid_only);
    if(po == NULL)
        return -ENOMEM;
    s->obj = &po->obj;
    if(!waitpid_only)
        r = s->handle = handle_create(me, s->obj, H_RIGHTS_PROCESS);
    if(r < 0) {
        kobj_put(s->obj);
        s->obj = NULL;
        return r;
    }
    return 0;
}

/*
 * The child is built but not listed yet: its handles go in, out of the caller's
 * table. The last step that can fail, and what can comes first; only when another
 * thread closes one meanwhile, or the child's table can't grow, the ones
 * moved already come back (as new handles)
 */
int task_spawn_setup(process_t *child, void *ctx) {
    task_spawn_t *s = ctx;
    process_t *me = get_cur_proc();
    int32_t *vals = NULL;
    if(s->n && (vals = kmalloc(s->n * sizeof(int32_t))) == NULL)
        return -ENOMEM;
    int r = handle_table_prepare(child);
    kobject_t *obj;
    uint32_t rights, i;
    for(i = 0; i < s->n && r == 0; i++) {
        if((r = handle_take(me, s->hv[i], &obj, &rights)) < 0)
            break;
        vals[i] = handle_install(child, obj, rights);
        if(vals[i] < 0) {
            r = vals[i];
            if(handle_install(me, obj, rights) < 0)
                handle_drop(obj);       // no room: closed
            break;
        }
    }
    if(r < 0) {
        while(i-- > 0)
            if(handle_take(child, vals[i], &obj, &rights) == 0 && handle_install(me, obj, rights) < 0)
                handle_drop(obj);
        kfree(vals);
        return r;
    }
    child->h_startup = vals;
    child->h_startup_n = (int) s->n;
    PO(s->obj)->pid = child->thread_list->pid;
    if(child->hobj == NULL)         // (a process made step by step has it)
        child->hobj = kobj_get(s->obj);
    return 0;
}

void task_spawn_abort(task_spawn_t *s) {
    if(s->handle > 0)
        handle_close(get_cur_proc(), s->handle);
    kobj_put(s->obj);
    s->obj = NULL;
}

// The child is listed now: the object may reach it (unless it is gone already)
void task_spawn_done(task_spawn_t *s) {
    proc_obj_t *po = PO(s->obj);
    uint64_t f = sched_lock_irqsave();
    process_t *p = get_proc_by_id(po->pid);
    if(p && p->hobj == s->obj)
        po->p = p;
    sched_unlock_irqrestore(f);
    kobj_put(s->obj);
    s->obj = NULL;
}

/* ---- System calls ---- */

static int user_ok(uint64_t addr, size_t len, int write) {
    return vmm_user_ok(proc_pdir(get_cur_proc()), addr, len, write);
}

uint64_t sys_process_self(void) {
    process_t *me = get_cur_proc();
    proc_obj_t *spare = proc_obj_new(me->thread_list->pid, 0);
    if(spare == NULL)
        return (uint64_t) -ENOMEM;
    uint64_t f = sched_lock_irqsave();
    if(me->hobj == NULL) {
        spare->p = me;
        me->hobj = &spare->obj;     // the process's reference
        spare = NULL;
    }
    kobject_t *o = kobj_get(me->hobj);
    sched_unlock_irqrestore(f);
    if(spare)
        kobj_put(&spare->obj);
    int h = handle_create(me, o, H_RIGHTS_PROCESS);
    kobj_put(o);
    return (uint64_t) (int64_t) h;
}

uint64_t sys_thread_self(void) {
    process_t *me = get_cur_proc();
    thread_t *t = get_cur_thread();
    // Only the thread itself makes its object
    if(t->hobj == NULL) {
        thread_obj_t *to = thread_obj_new(t->pid, me->thread_list->pid);
        if(to == NULL)
            return (uint64_t) -ENOMEM;
        uint64_t f = sched_lock_irqsave();
        t->hobj = &to->obj;
        sched_unlock_irqrestore(f);
    }
    int h = handle_create(me, t->hobj, H_RIGHTS_THREAD);
    return (uint64_t) (int64_t) h;
}

uint64_t sys_process_kill(uint64_t h) {
    process_t *me = get_cur_proc();
    kobject_t *o;
    int r = handle_get(me, (int) h, H_TYPE_PROCESS, H_RIGHT_DESTROY, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    mutex_lock(&PO(o)->start_lock);
    process_t *fresh = take_fresh(PO(o));
    mutex_unlock(&PO(o)->start_lock);
    if(fresh) {
        // It never ran: it ends here
        process_discard(fresh);
        PO(o)->status = proc_wait_status(EXIT_SIGNALED(SIGKILL));
        __atomic_or_fetch(&PO(o)->flags, H_TASK_EXITED, __ATOMIC_RELEASE);
        kobj_signal(o, 0, H_SIGNAL_TERMINATED);
        kobj_put(o);
        return 0;
    }
    uint64_t f = sched_lock_irqsave();
    process_t *p = PO(o)->p;
    if(p && p->state == PROC_STOPPED)
        p = NULL;               // ended already: nothing to do
    if(p && (proc_is_kernel(p) || p->thread_list->pid == INIT_PID)) {
        p = NULL;
        r = -EPERM;
    }
    if(p)
        __atomic_add_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    sched_unlock_irqrestore(f);
    if(p) {
        proc_signal(p, SIGKILL);
        proc_put(p);
    }
    kobj_put(o);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_process_info(uint64_t h, uint64_t info) {
    if(!user_ok(info, sizeof(h_process_info_t), 1))
        return (uint64_t) -EFAULT;
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_PROCESS, H_RIGHT_READ, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    h_process_info_t i;
    memset(&i, 0, sizeof(i));
    i.pid = PO(o)->pid;
    i.flags = __atomic_load_n(&PO(o)->flags, __ATOMIC_ACQUIRE);
    if(i.flags & H_TASK_EXITED)
        i.status = PO(o)->status;
    else if(__atomic_load_n(&PO(o)->fresh, __ATOMIC_ACQUIRE))
        i.flags |= H_TASK_NEW;
    kobj_put(o);
    if(!user_ok(info, sizeof(i), 1))
        return (uint64_t) -EFAULT;
    memcpy((void *) info, &i, sizeof(i));
    return 0;
}

uint64_t sys_thread_info(uint64_t h, uint64_t info) {
    if(!user_ok(info, sizeof(h_thread_info_t), 1))
        return (uint64_t) -EFAULT;
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_THREAD, H_RIGHT_READ, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    h_thread_info_t i;
    memset(&i, 0, sizeof(i));
    uint64_t f = sched_lock_irqsave();
    i.tid = TO(o)->tid;
    sched_unlock_irqrestore(f);
    i.pid = TO(o)->pid;
    i.flags = __atomic_load_n(&TO(o)->flags, __ATOMIC_ACQUIRE);
    if(__atomic_load_n(&TO(o)->fresh, __ATOMIC_ACQUIRE))
        i.flags |= H_TASK_NEW;
    kobj_put(o);
    if(!user_ok(info, sizeof(i), 1))
        return (uint64_t) -EFAULT;
    memcpy((void *) info, &i, sizeof(i));
    return 0;
}

uint64_t sys_startup_handles(uint64_t out, uint64_t max) {
    process_t *me = get_cur_proc();
    int n = me->h_startup_n;
    uint64_t copy = (uint64_t) n < max ? (uint64_t) n : max;
    if(copy && !user_ok(out, copy * sizeof(int32_t), 1))
        return (uint64_t) -EFAULT;
    if(copy)
        memcpy((void *) out, me->h_startup, copy * sizeof(int32_t));
    return (uint64_t) n;
}

/* ---- Processes and threads made step by step ---- */

uint64_t sys_process_create(uint64_t uargs, uint64_t uout) {
    process_t *me = get_cur_proc();
    h_process_create_args_t a;
    if(copy_from_user(&a, (void *) uargs, sizeof(a)) < 0 || !user_ok(uout, 2 * sizeof(int32_t), 1))
        return (uint64_t) -EFAULT;
    if(a.size != sizeof(a) || a.flags || a.reserved)
        return (uint64_t) -EINVAL;
    a.name[sizeof(a.name) - 1] = 0;
    for(char *c = a.name; *c; c++)
        if((uint8_t) *c < 0x20)
            *c = '?';           // /proc shows it: one line
    subject_t *subject = subject_get(subject_current());
    int r = 0;
    if(a.subject != H_INVALID) {
        subject_put(subject);
        subject = NULL;
        r = subject_from_handle(a.subject, &subject);
        if(r < 0)
            return (uint64_t) (int64_t) r;
    }
    aspace_t *as = aspace_new();
    process_t *p = as ? process_new(a.name, as, subject) : NULL;
    subject_put(subject);
    proc_obj_t *po = p ? proc_obj_new(p->thread_list->pid, 1) : NULL;
    if(po == NULL) {
        if(p)
            process_discard(p);
        return (uint64_t) -ENOMEM;
    }
    p->hobj = kobj_get(&po->obj);
    po->fresh = p;
    // From the first handle on another thread may close it, and p is gone
    kobj_get(&as->obj);
    int32_t hv[2];
    r = hv[0] = handle_create(me, &po->obj, H_RIGHTS_PROCESS | H_RIGHT_WRITE);
    if(r < 0) {
        process_discard(take_fresh(po));
    } else {
        r = hv[1] = handle_create(me, &as->obj, H_RIGHTS_ASPACE);
        if(r >= 0 && (r = copy_to_user((void *) uout, hv, sizeof(hv))) < 0)
            handle_close(me, hv[1]);
        if(r < 0)
            handle_close(me, hv[0]);
    }
    aspace_put(as);
    kobj_put(&po->obj);
    return (uint64_t) (int64_t) (r < 0 ? r : 0);
}

// The registers of a thread that hasn't run, from the program
static int regs_from_user(uint64_t uregs, h_thread_regs_t *r) {
    if(copy_from_user(r, (void *) uregs, sizeof(*r)) < 0)
        return -EFAULT;
    // The CPU faults in the kernel when it loads an address that isn't canonical
    return r->rip < USER_SPACE_END && r->rsp < USER_SPACE_END && r->fs_base < USER_SPACE_END ? 0 : -EINVAL;
}

static void set_regs(thread_t *t, const h_thread_regs_t *u) {
    t->esp_kernel = build_thread_frame(t, u->rip, u->rsp, 1, u->rdi, u->rsi);
    struct regs *r = (struct regs *) t->esp_kernel;
    r->rflags |= u->rflags & 0xCD5;         // CF PF AF ZF SF DF OF
    r->rax = u->rax; r->rbx = u->rbx; r->rcx = u->rcx; r->rdx = u->rdx; r->rbp = u->rbp;
    r->r8 = u->r8; r->r9 = u->r9; r->r10 = u->r10; r->r11 = u->r11;
    r->r12 = u->r12; r->r13 = u->r13; r->r14 = u->r14; r->r15 = u->r15;
    t->fs_base = u->fs_base;
}

// The descriptors fds of me become 0, 1, 2... of p, which hasn't started. 0 or -EBADF
static int give_fds(process_t *p, process_t *me, const int32_t *fds, uint32_t n) {
    for(uint32_t i = 0; i < n; i++) {
        if(fds[i] < 0)
            continue;
        if((p->files[i] = fd_get(me, fds[i])) == NULL) {
            while(i-- > 0) {
                fd_put(p->files[i]);
                p->files[i] = NULL;
            }
            return -EBADF;
        }
    }
    return 0;
}

// With start_lock held. 0 or -errno (nothing changed)
static int start_fresh(proc_obj_t *po, const h_process_start_args_t *a, task_spawn_t *s, const int32_t *fds) {
    process_t *me = get_cur_proc(), *p = po->fresh;
    if(p == NULL)
        return -EBADFD;
    int r = handles_check(me, s->hv, s->n);
    if(r == 0)
        r = give_fds(p, me, fds, a->nfds);
    if(r < 0)
        return r;
    s->obj = kobj_get(&po->obj);
    r = task_spawn_setup(p, s);
    if(r < 0) {
        kobj_put(s->obj);
        for(uint32_t i = 0; i < a->nfds; i++) {
            if(p->files[i])
                fd_put(p->files[i]);
            p->files[i] = NULL;
        }
        return r;
    }
    set_regs(p->thread_list, &a->regs);
    proc_inherit_session(p, me);
    // In one step: the object always reaches the process. It may end at once, with
    // the last handle to itself among its own
    uint64_t f = sched_lock_irqsave();
    po->fresh = NULL;
    process_launch(p);
    po->p = p;
    sched_unlock_irqrestore(f);
    kobj_put(s->obj);
    return 0;
}

uint64_t sys_process_start(uint64_t h, uint64_t uargs) {
    h_process_start_args_t a;
    int32_t fds[H_START_MAX_FDS];
    task_spawn_t s;
    memset(&s, 0, sizeof(s));
    if(copy_from_user(&a, (void *) uargs, sizeof(a)) < 0)
        return (uint64_t) -EFAULT;
    if(a.size != sizeof(a) || a.flags || a.nhandles > H_SPAWN_MAX_HANDLES || a.nfds > H_START_MAX_FDS)
        return (uint64_t) -EINVAL;
    int r = regs_from_user(uargs + __builtin_offsetof(h_process_start_args_t, regs), &a.regs);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    s.n = a.nhandles;
    if(copy_from_user(s.hv, (void *) a.handles, a.nhandles * sizeof(int32_t)) < 0 ||
       copy_from_user(fds, (void *) a.fds, a.nfds * sizeof(int32_t)) < 0)
        return (uint64_t) -EFAULT;
    kobject_t *o;
    r = handle_get(get_cur_proc(), (int) h, H_TYPE_PROCESS, H_RIGHT_WRITE, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    mutex_lock(&PO(o)->start_lock);
    r = start_fresh(PO(o), &a, &s, fds);
    mutex_unlock(&PO(o)->start_lock);
    kobj_put(o);
    return (uint64_t) (int64_t) r;
}

// The process behind handle h (H_INVALID: the caller's), started or not, with a
// reference: 0 or -errno
static int process_from_handle(int h, process_t **out) {
    process_t *me = get_cur_proc();
    kobject_t *o = NULL;
    if(h != H_INVALID) {
        int r = handle_get(me, h, H_TYPE_PROCESS, H_RIGHT_WRITE, &o, NULL);
        if(r < 0)
            return r;
    }
    uint64_t f = sched_lock_irqsave();
    process_t *p = o == NULL ? me : PO(o)->fresh ? PO(o)->fresh : PO(o)->p;
    if(p)
        __atomic_add_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    sched_unlock_irqrestore(f);
    kobj_put(o);
    *out = p;
    return p ? 0 : -EBADFD;
}

uint64_t sys_thread_create(uint64_t process) {
    process_t *me = get_cur_proc(), *p;
    int r = process_from_handle((int) process, &p);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    if(p == me)
        proc_reap_threads(p);       // exited ones go now (their kernel stacks)
    thread_t *t = thread_new(p);
    thread_obj_t *to = t ? thread_obj_new(t->pid, p->thread_list->pid) : NULL;
    if(to == NULL) {
        free_thread(t);
        proc_put(p);
        return (uint64_t) -ENOMEM;
    }
    t->hobj = kobj_get(&to->obj);
    to->fresh = t;
    r = handle_create(me, &to->obj, H_RIGHTS_THREAD | H_RIGHT_WRITE);
    if(r < 0)
        thread_obj_zero_handles(&to->obj);
    kobj_put(&to->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_thread_start(uint64_t h, uint64_t uregs) {
    h_thread_regs_t regs;
    int r = regs_from_user(uregs, &regs);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    kobject_t *o;
    r = handle_get(get_cur_proc(), (int) h, H_TYPE_THREAD, H_RIGHT_WRITE, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    process_t *p = NULL;
    uint64_t f = sched_lock_irqsave();
    thread_t *t = TO(o)->fresh;
    if(t) {
        set_regs(t, &regs);
        if(sched_add_thread(t)) {
            TO(o)->fresh = NULL;
            p = thread_proc(t);     // it has the thread now: our reference goes
        }
    }
    sched_unlock_irqrestore(f);
    if(p)
        proc_put(p);
    else
        r = -EBADFD;
    kobj_put(o);
    return (uint64_t) (int64_t) r;
}
