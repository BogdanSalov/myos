/*
 * Process and thread objects behind handles (kernel/include/proc/task.h,
 * kernel/include/shared/handle.h): TERMINATED when they end, the exit status kept in
 * the object, h_process_kill, and the kernel side of h_process_spawn.
 *
 * A process_t / thread_t holds one reference to its object (hobj). The
 * object reaches its process only through po->p, set while the process is
 * in the process list and read under sched_lock (a listed process holds the
 * list's reference, so a proc ref taken there is safe). A thread object has
 * no pointer back: it only needs its signals, set when the thread stops.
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
#include <mm/kheap.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <panic.h>

typedef struct proc_obj {
    kobject_t obj;              // first: the handle code sees a kobject_t
    process_t *p;               // while it is listed (sched_lock), else NULL
    int pid;
    int autoreap;               // started by h_process_spawn
    volatile uint32_t flags;    // H_TASK_EXITED
    volatile int status;        // wait status, once exited
} proc_obj_t;

typedef struct thread_obj {
    kobject_t obj;
    volatile int tid;           // sched_lock (exec may swap ids)
    int pid;
    volatile uint32_t flags;
} thread_obj_t;

#define PO(o)   ((proc_obj_t *) (o))
#define TO(o)   ((thread_obj_t *) (o))

static void task_obj_destroy(kobject_t *o) {
    kfree(o);
}

static void proc_obj_zero_handles(kobject_t *o);

// "pid=12", "pid=12 exit=0", "pid=12 signal=9"
static void proc_obj_describe(kobject_t *o, kobj_desc_t *d) {
    proc_obj_t *po = PO(o);
    int n = snprintf(d->info, sizeof(d->info), "pid=%d", po->pid);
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
    .describe = thread_obj_describe,
};

static proc_obj_t *proc_obj_new(int pid, int autoreap) {
    proc_obj_t *po = kmalloc(sizeof(proc_obj_t));
    if(po == NULL)
        return NULL;
    memset(po, 0, sizeof(proc_obj_t));
    kobj_init(&po->obj, H_TYPE_PROCESS, &proc_obj_ops, 0);
    po->pid = pid;
    po->autoreap = autoreap;
    return po;
}

// p with a new reference if it ended and may be reaped by us (sched_lock held)
static process_t *reapable_locked(proc_obj_t *po) {
    process_t *p = po->p;
    if(p == NULL || p->state != PROC_STOPPED || p->reaped)
        return NULL;
    __atomic_add_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    return p;
}

// The last handle went: a spawned process that ended goes now
static void proc_obj_zero_handles(kobject_t *o) {
    proc_obj_t *po = PO(o);
    if(!po->autoreap)
        return;
    uint64_t f = sched_lock_irqsave();
    process_t *p = reapable_locked(po);
    sched_unlock_irqrestore(f);
    if(p)
        proc_remove(p);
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

// Gives taken handles back to the caller (a failed spawn)
static void handles_restore(process_t *p, task_spawn_t *s) {
    for(uint32_t i = 0; i < s->n; i++)
        if(handle_install(p, s->objs[i], s->rights[i]) < 0)
            handle_drop(s->objs[i]);        // no room: closed
    s->n = 0;
}

int task_spawn_begin(task_spawn_t *s, const int32_t *hv, uint32_t n, int flags) {
    process_t *me = get_cur_proc();
    memset(s, 0, sizeof(*s));
    if(n > H_SPAWN_MAX_HANDLES)
        return -EINVAL;
    // Check them all before taking any: present, with TRANSFER, not twice
    int r = 0;
    for(uint32_t i = 0; i < n && r == 0; i++) {
        for(uint32_t j = 0; j < i; j++)
            if(hv[j] == hv[i])
                r = -EINVAL;
        kobject_t *x;
        if(r == 0 && (r = handle_get(me, hv[i], 0, H_RIGHT_TRANSFER, &x, NULL)) == 0)
            kobj_put(x);
    }
    if(r < 0)
        return r;
    // spawn (1000) children are reaped by waitpid, and the caller gets no handle
    int waitpid_only = flags & TASK_SPAWN_NO_HANDLE;
    proc_obj_t *po = proc_obj_new(0, !waitpid_only);
    if(po == NULL)
        return -ENOMEM;
    s->obj = &po->obj;
    for(; s->n < n; s->n++)
        if((r = handle_take(me, hv[s->n], &s->objs[s->n], &s->rights[s->n])) < 0)
            break;      // another thread closed it meanwhile
    if(r == 0 && !waitpid_only)
        r = s->handle = handle_create(me, s->obj, H_RIGHTS_PROCESS);
    if(r < 0) {
        handles_restore(me, s);
        kobj_put(s->obj);
        s->obj = NULL;
        return r;
    }
    return 0;
}

/*
 * The child is built but not listed yet: its handles go in. Every step that
 * can fail comes first; installing into its new, empty table can't fail
 * (n <= 64 of 1024 entries), but is undone if it ever did
 */
int task_spawn_setup(process_t *child, void *ctx) {
    task_spawn_t *s = ctx;
    int32_t *vals = NULL;
    if(s->n && (vals = kmalloc(s->n * sizeof(int32_t))) == NULL)
        return -ENOMEM;
    if(handle_table_prepare(child) < 0) {
        kfree(vals);
        return -ENOMEM;
    }
    for(uint32_t i = 0; i < s->n; i++) {
        int v = handle_install(child, s->objs[i], s->rights[i]);
        if(v < 0) {
            for(uint32_t j = 0; j < i; j++)
                handle_take(child, vals[j], &s->objs[j], &s->rights[j]);
            kfree(vals);
            return v;
        }
        vals[i] = v;
    }
    child->h_startup = vals;
    child->h_startup_n = (int) s->n;
    s->n = 0;                       // the child owns them now
    PO(s->obj)->pid = child->thread_list->pid;
    child->hobj = kobj_get(s->obj);
    return 0;
}

void task_spawn_abort(task_spawn_t *s) {
    process_t *me = get_cur_proc();
    handles_restore(me, s);
    if(s->handle > 0)
        handle_close(me, s->handle);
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
    return vmm_user_ok(get_cur_proc()->pdir, addr, len, write);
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
        thread_obj_t *to = kmalloc(sizeof(thread_obj_t));
        if(to == NULL)
            return (uint64_t) -ENOMEM;
        memset(to, 0, sizeof(thread_obj_t));
        kobj_init(&to->obj, H_TYPE_THREAD, &thread_obj_ops, 0);
        uint64_t f = sched_lock_irqsave();
        to->tid = t->pid;
        to->pid = me->thread_list->pid;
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
