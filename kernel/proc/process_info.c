/*
 * What a process and its threads are doing, as records (kernel/include/proc/info.h).
 * Its handles are in handle.c, its memory in kernel/mm/mmap.c
 */

#include <arch/x86_64/clock.h>
#include <fs/tty.h>
#include <fs/vfs.h>
#include <mm/memory.h>
#include <mm/mmap.h>
#include <proc/fd.h>
#include <proc/handle.h>
#include <proc/info.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/subject.h>
#include <proc/thread.h>
#include <proc/waitq.h>
#include <shared/errno.h>
#include <shared/string.h>

_Static_assert(MX_TTY_SERIAL == TTY_SERIAL, "shared/object_info.h names the serial terminal");

// sched_lock held: the list changes when programs start and end
static void fill_status(process_t *p, mx_process_record_t *o) {
    thread_t *t = p->thread_list;
    o->pid = t->pid;
    o->ppid = p->parent_pid;
    o->pgid = p->pgid;
    o->sid = p->sid;
    o->tty = tty_ctty_peek(p);
    o->cpu = t->last_cpu;
    o->state = p->state == PROC_STOPPED ? MX_PROCESS_STOPPED : p->state == PROC_NEW ? MX_PROCESS_NEW :
               MX_PROCESS_RUNNING;
    o->flags = (proc_is_kernel(p) ? MX_PROCESS_KERNEL : 0) | (p->background ? MX_PROCESS_BACKGROUND : 0) |
               (p->killed ? MX_PROCESS_KILLED : 0) | (tty_is_fg(p) ? MX_PROCESS_FOREGROUND : 0);
    o->threads = (uint32_t) p->live_threads;
    thread_t *x = t;
    for(int i = 0; i < p->threads; i++, x = x->next)
        if(x->state != PROC_STOPPED && !x->blocked)
            o->active_threads++;
    for(int f = 0; f < PROC_MAX_FILES; f++)
        if(p->files[f])
            o->files++;
    o->handles = (uint32_t) handle_count(p);
    strlcpy(o->name, p->name, sizeof(o->name));
    strlcpy(o->cwd, p->cwd[0] ? p->cwd : "/", sizeof(o->cwd));
    o->start_ms = p->start_ticks;
    o->cpu_ms = p->cpu_ns / NSEC_PER_MSEC;
    o->user_ms = p->user_ns / NSEC_PER_MSEC;
    o->sys_ms = p->sys_ns / NSEC_PER_MSEC;
    o->kernel_stack_kb = KERNEL_STACK_SIZE / 1024;
    if(!proc_is_kernel(p)) {
        mmap_usage_t u;
        mmap_usage(p->as, &u);      // order sched_lock -> mmap_lock
        o->image_kb = u.image_kb;
        o->stack_kb = u.stack_kb;
        o->heap_kb = u.heap_kb;
        o->mapped_kb = u.mapped_kb;
    }
    o->sig_pending = p->sig_pending | t->sig_pending;
    o->sig_blocked = t->sig_mask;
    for(int s = 1; s < KSIG_NSIG; s++) {
        if(p->sig_handler[s] == 1)              // SIG_IGN
            o->sig_ignored |= 1ULL << (s - 1);
        else if(p->sig_handler[s] > 1)
            o->sig_caught |= 1ULL << (s - 1);
    }
    subject_status(p->subject, o);
}

void processes_list(info_buf_t *b) {
    uint64_t f = sched_lock_irqsave();
    process_t *p = sched_first();
    int n = get_nproc();
    for(int i = 0; i < n; i++, p = p->next) {       // the oldest first
        mx_process_record_t *o = info_next(b);
        if(o)
            fill_status(p, o);
    }
    sched_unlock_irqrestore(f);
}

int process_next_pid(int from) {
    int best = -1;
    uint64_t f = sched_lock_irqsave();
    process_t *p = sched_first();
    for(int i = 0; i < get_nproc(); i++, p = p->next) {
        int pid = p->thread_list->pid;
        if(pid >= from && (best < 0 || pid < best))
            best = pid;
    }
    sched_unlock_irqrestore(f);
    return best;
}

// Still in the list (sched_lock held): its memory goes after it left
static int listed(process_t *p) {
    return p->thread_list && get_proc_by_id(p->thread_list->pid) == p;
}

int process_status(process_t *p, info_buf_t *b) {
    mx_process_record_t *o = info_next(b);
    uint64_t f = sched_lock_irqsave();
    int ok = listed(p);
    if(ok && o)
        fill_status(p, o);
    sched_unlock_irqrestore(f);
    return ok ? 0 : -EBADFD;
}

// What a sleeping thread waits for: the reason its sleep was given (waitq_reason)
const char *thread_wait_name(thread_t *t) {
    const char *what = t->wait_what;
    if(what)
        return what;
    if(t->wait_on == &thread_proc(t)->child_wq)
        return "waitpid";
    return (t->wait_on == NULL && t->wait_timeout) ? "sleep" : "wait";
}

static void fill_thread(process_t *p, thread_t *t, uint64_t now, mx_thread_record_t *o) {
    o->tid = t->pid;
    int on_cpu = t->on_cpu;
    o->cpu = on_cpu >= 0 ? on_cpu : t->last_cpu;
    const char *wait = "-";
    o->timeout_ms = -1;
    if(t->state == PROC_STOPPED) {
        o->state = MX_THREAD_EXITED;
    } else if(t->blocked) {
        o->state = MX_THREAD_SLEEPING;
        wait = thread_wait_name(t);
        if(t->wait_timeout)
            o->timeout_ms = t->wake_at > now ? (int64_t) ((t->wake_at - now) / NSEC_PER_MSEC) : 0;
    } else if(on_cpu >= 0 && !t->on_rq) {
        o->state = MX_THREAD_RUNNING;
    } else {
        o->state = MX_THREAD_READY;
    }
    strlcpy(o->wait, wait, sizeof(o->wait));
    o->cpu_ms = (t->times.user_ns + t->times.sys_ns) / NSEC_PER_MSEC;
    o->user_ms = t->times.user_ns / NSEC_PER_MSEC;
    o->sys_ms = t->times.sys_ns / NSEC_PER_MSEC;
    o->voluntary_switches = t->nvcsw;
    o->involuntary_switches = t->nivcsw;
    o->start_ms = t->start_ticks;
    if(!proc_is_kernel(p) && t->main) {         // the others' are mmap memory
        mmap_usage_t u;
        mmap_usage(p->as, &u);
        o->stack_kb = u.stack_kb;
    }
    o->sig_pending = t->sig_pending;
    o->sig_blocked = t->sig_mask;
    o->affinity = t->affinity.bits[0];
    o->tls = t->fs_base;
}

int process_threads(process_t *p, info_buf_t *b) {
    uint64_t now = clock_ns();
    uint64_t f = sched_lock_irqsave();
    int ok = listed(p);
    thread_t *t = p->thread_list;
    for(int i = 0; ok && i < p->threads; i++, t = t->next) {
        mx_thread_record_t *o = info_next(b);
        if(o)
            fill_thread(p, t, now, o);
    }
    sched_unlock_irqrestore(f);
    return ok ? 0 : -EBADFD;
}

int process_times(process_t *p, info_buf_t *b) {
    uint64_t f = sched_lock_irqsave();
    int ok = listed(p);
    thread_t *t = p->thread_list;
    for(int i = 0; ok && i < p->threads; i++, t = t->next) {
        mx_thread_times_record_t *o = info_next(b);
        if(o)
            sched_thread_times(t, o);
    }
    mx_thread_times_record_t *o = ok ? info_next(b) : NULL;
    if(o)
        *o = p->ended_times;
    sched_unlock_irqrestore(f);
    return ok ? 0 : -EBADFD;
}

int process_maps(process_t *p, info_buf_t *b) {
    uint64_t f = sched_lock_irqsave();
    int ok = listed(p);
    if(ok && p->as)             // (a kernel thread has none)
        mmap_list(p->as, b);
    sched_unlock_irqrestore(f);
    return ok ? 0 : -EBADFD;
}

// Text of how the program was started: the path or the arguments
static int start_text(process_t *p, info_buf_t *b, int args) {
    uint64_t f = sched_lock_irqsave();
    int ok = listed(p);
    const proc_start_t *s = ok && p->as ? p->as->start : NULL;
    if(s) {
        b->count = args ? s->args_len : s->path_len;
        memcpy(b->rec, s->text + (args ? s->path_len : 0), info_stored(b));
    }
    sched_unlock_irqrestore(f);
    return ok ? 0 : -EBADFD;
}

int process_path(process_t *p, info_buf_t *b) {
    return start_text(p, b, 0);
}

int process_args(process_t *p, info_buf_t *b) {
    return start_text(p, b, 1);
}

int process_files(process_t *p, info_buf_t *b) {
    for(int i = 0; i < PROC_MAX_FILES; i++) {
        vfile_t *v = fd_get(p, i);
        if(v == NULL)
            continue;
        mx_file_record_t *o = info_next(b);
        if(o) {
            o->fd = i;
            o->mode = ((v->mode & VFS_READ) ? MX_FILE_READ : 0) | ((v->mode & VFS_WRITE) ? MX_FILE_WRITE : 0);
            o->ino = v->vn->ino;
            strlcpy(o->fs, v->vn->mnt->fsname, sizeof(o->fs));
            strlcpy(o->path, v->path ? v->path : "", sizeof(o->path));
        }
        fd_put(v);
    }
    return 0;
}
