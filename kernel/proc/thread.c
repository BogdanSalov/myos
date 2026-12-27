/*
 * Threads: making and freeing them, clone
 */

#include <proc/task.h>
#include <proc/proc.h>
#include <proc/thread.h>
#include <proc/sched.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <arch/x86_64/fpu.h>
#include <mm/kstack.h>
#include <panic.h>
#include <proc/signal.h>
#include <mm/paging.h>
#include <mm/memory.h>
#include <mm/uaccess.h>
#include <shared/errno.h>
#include <shared/sched.h>
#include <arch/x86_64/idt.h>

// The next thread id: taken with one atomic add (two CPUs that fork at the same
// time get different ids). Ids are never reused
static int next_pid = 2;

int thread_last_id() {
    return __atomic_load_n(&next_pid, __ATOMIC_RELAXED) - 1;
}

// A time slice: what a thread runs before others of its CPU get their turn
#define SLICE_MS    10

/**
 * A thread of p with its kernel stack and FPU area, not in any list yet
 */
thread_t *thread_new(process_t *p) {
    thread_t *t = kmalloc(sizeof(thread_t));
    if(t == NULL)
        return NULL;
    memset(t, 0, sizeof(*t));
    t->kernel_stack = kstack_alloc();
    t->fpu = fpu_alloc();
    if(t->kernel_stack == NULL || t->fpu == NULL) {
        free_thread(t);
        return NULL;
    }
    t->kernel_stack_top = ((uintptr_t) t->kernel_stack + KERNEL_STACK_SIZE) & ~0xFUL;
    t->pid = __atomic_fetch_add(&next_pid, 1, __ATOMIC_RELAXED);
    ASSERT(t->pid > 0);             // 2^31 threads: the counter wrapped
    t->proc = p;
    t->state = PROC_NEW;
    t->slice_ms = SLICE_MS;
    t->on_cpu = -1;
    t->start_ticks = get_total_ticks();
    memset(&t->affinity, 0xff, sizeof(t->affinity));    // any CPU
    t->next = t->prev = t;
    return t;
}

void free_thread(thread_t *t) {
    if(t == NULL)
        return;
    task_thread_free(t);
    kstack_free(t->kernel_stack);
    fpu_free(t->fpu);
    kfree(t);
}

void thread_copy_context(thread_t *t, const struct regs *r, uint64_t stack) {
    thread_t *me = get_cur_thread();
    t->slice_ms = me->slice_ms;
    t->sig_mask = me->sig_mask;
    t->fs_base = me->fs_base;
    sched_copy_affinity(t, me);
    // The caller's FPU/SSE/AVX registers are in the CPU (the kernel doesn't use them)
    fpu_save(t->fpu);
    struct regs *cr = (struct regs *) (t->kernel_stack_top - sizeof(struct regs));
    *cr = *r;
    cr->rax = 0;
    if(stack)
        cr->rsp = stack;
    t->kernel_rsp = (uint64_t) cr;
}

/**
 * clone(flags, stack, ptid, ctid, tls) (Linux argument order and flags,
 * kernel/include/shared/sched.h). r is the caller's system call frame: the new thread
 * "returns" from the same call with 0 in rax, on the stack given.
 *
 * A thread (CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD)
 * shares everything in process_t; it gets the caller's signal mask, FPU state
 * and %fs base (or tls with CLONE_SETTLS). Without CLONE_VM it is fork.
 * Returns the new tid / pid, or -errno
 */
int proc_clone(struct regs *r, uint64_t flags, uint64_t stack, uint64_t ptid, uint64_t ctid, uint64_t tls) {
    process_t *p = get_cur_proc();
    thread_t *me = get_cur_thread();
    if(p == NULL || me == NULL || proc_is_kernel(p))
        return -EPERM;
    uint64_t known = CSIGNAL | CLONE_THREAD_FLAGS | CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID |
                     CLONE_CHILD_CLEARTID | CLONE_DETACHED | CLONE_CHILD_SETTID | CLONE_VFORK;
    if(flags & ~known)
        return -EINVAL;
    if((flags & CLONE_PARENT_SETTID) && ((ptid & 3) || !user_ok((void *) ptid, sizeof(int), 1)))
        return -EFAULT;
    if(stack >= USER_SPACE_END)
        return -EINVAL;
    
    // vfork (posix_spawn: CLONE_VM | CLONE_VFORK | SIGCHLD with a stack): a fork on
    // that stack whose parent waits until the child runs exec or ends. The
    // memory is a copy-on-write copy, not shared: what the child writes before
    // exec stays its own (the C libraries report exec errors through a pipe)
    if(flags & CLONE_VFORK) {
        if(flags & ((CLONE_THREAD_FLAGS & ~CLONE_VM) | CLONE_SETTLS | CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID))
            return -EINVAL;
        if((flags & CSIGNAL) != 0 && (flags & CSIGNAL) != SIGCHLD)
            return -EINVAL;
        int pid = proc_fork(r, stack, 1);
        if(pid > 0 && (flags & CLONE_PARENT_SETTID))
            copy_to_user_int((int *) ptid, pid);
        if(pid > 0)
            proc_vfork_wait(pid);
        return pid;
    }
    if(!(flags & CLONE_VM)) {
        // fork: nothing else may be shared, the child's ids live in its own memory
        if(flags & (CLONE_THREAD_FLAGS | CLONE_SETTLS | CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID))
            return -EINVAL;
        if((flags & CSIGNAL) != 0 && (flags & CSIGNAL) != SIGCHLD)
            return -EINVAL;
        int pid = proc_fork(r, stack, 0);
        if(pid > 0 && (flags & CLONE_PARENT_SETTID))
            copy_to_user_int((int *) ptid, pid);
        return pid;
    }
    
    // A thread: the address space, files, directory and signal handlers are the
    // process's, so all of them are shared or none
    if((flags & CLONE_THREAD_FLAGS) != CLONE_THREAD_FLAGS)
        return -EINVAL;
    if(stack == 0)
        return -EINVAL;
    if((flags & CLONE_SETTLS) && tls >= USER_SPACE_END)
        return -EPERM;
    if((flags & CLONE_CHILD_SETTID) && ((ctid & 3) || !user_ok((void *) ctid, sizeof(int), 1)))
        return -EFAULT;
    
    // Exited threads of this process go now (their kernel stacks)
    proc_reap_threads(p);
    thread_t *t = thread_new(p);
    if(t == NULL)
        return -EAGAIN;
    thread_copy_context(t, r, stack);
    if(flags & CLONE_SETTLS)
        t->fs_base = tls;
    t->clear_tid = (flags & CLONE_CHILD_CLEARTID) ? ctid : 0;
    if(flags & CLONE_PARENT_SETTID)
        copy_to_user_int((int *) ptid, t->pid);
    if(flags & CLONE_CHILD_SETTID)
        copy_to_user_int((int *) ctid, t->pid);
    
    int tid = t->pid;
    if(!sched_add_thread(t)) {
        free_thread(t);
        return -EINTR;      // killed or exec: this thread stops at the end of the call
    }
    return tid;
}
