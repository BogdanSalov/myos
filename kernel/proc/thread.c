/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */


#include <proc/proc.h>
#include <proc/thread.h>
#include <proc/sched.h>
#include <arch/x86_64/hal.h>
#include <shared/string.h>
#include <arch/x86_64/fpu.h>
#include <mm/kstack.h>
#include <panic.h>
#include <proc/signal.h>
#include <mm/paging.h>
#include <mm/memory.h>
#include <shared/errno.h>
#include <shared/sched.h>
#include <drivers/pit.h>
#include <arch/x86_64/idt.h>

// The next thread id: taken with one atomic add (two CPUs that fork at the same
// time get different ids). Ids are never reused
static int next_pid = 2;

/**
 * Allocates a new thread with its kernel stack
 */
thread_t *create_thread() {
    thread_t *thread = (thread_t *) kmalloc(sizeof(thread_t));
    if(thread == NULL)
        return NULL;
    memset(thread, 0, sizeof(thread_t));
    
    thread->kernel_stack = kstack_alloc();
    thread->fpu = fpu_alloc();
    if(thread->kernel_stack == NULL || thread->fpu == NULL) {
        kstack_free(thread->kernel_stack);
        fpu_free(thread->fpu);
        kfree(thread);
        return NULL;
    }
    thread->stack_kernel_limit = ((uintptr_t) thread->kernel_stack + KERNEL_STACK_SIZE) & ~0xFUL;
    
    thread->pid = __atomic_fetch_add(&next_pid, 1, __ATOMIC_RELAXED);
    ASSERT(thread->pid > 0);        // 2^31 threads: the counter wrapped
    thread->main = 0;
    thread->time = 10;
    thread->state = PROC_NEW;
    thread->on_cpu = -1;
    thread->start_ticks = get_total_ticks();
    memset(&thread->affinity, 0xff, sizeof(thread->affinity)); // any CPU
    thread->next = thread;
    thread->prec = thread;
    return thread;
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
    if((flags & CLONE_PARENT_SETTID) && ((ptid & 3) || !vmm_user_ok(p->pdir, ptid, sizeof(int), 1)))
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
        int pid = proc_fork_vfork(r, stack ? stack : r->rsp);
        if(pid > 0 && (flags & CLONE_PARENT_SETTID))
            *(int *) ptid = pid;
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
        uint64_t sp = r->rsp;
        if(stack)
            r->rsp = stack;     // proc_fork copies the frame: the child's stack
        int pid = proc_fork(r);
        r->rsp = sp;
        if(pid > 0 && (flags & CLONE_PARENT_SETTID))
            *(int *) ptid = pid;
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
    if((flags & CLONE_CHILD_SETTID) && ((ctid & 3) || !vmm_user_ok(p->pdir, ctid, sizeof(int), 1)))
        return -EFAULT;
    
    // Exited threads of this process go now (their kernel stacks)
    proc_reap_threads(p);
    thread_t *t = create_thread();
    if(t == NULL)
        return -EAGAIN;
    t->parent = (void *) p;
    t->time = me->time;
    t->sig_mask = me->sig_mask;
    sched_copy_affinity(t, me);
    t->fs_base = (flags & CLONE_SETTLS) ? tls : me->fs_base;
    t->clear_tid = (flags & CLONE_CHILD_CLEARTID) ? ctid : 0;
    // The caller's FPU/SSE/AVX registers are in the CPU (the kernel doesn't use them)
    fpu_save(t->fpu);
    struct regs *cr = (struct regs *) (t->stack_kernel_limit - sizeof(struct regs));
    *cr = *r;
    cr->rax = 0;
    cr->rsp = stack;
    t->esp_kernel = (uint64_t) cr;
    t->eip = r->rip;
    t->esp = stack;
    if(flags & CLONE_PARENT_SETTID)
        *(int *) ptid = t->pid;
    if(flags & CLONE_CHILD_SETTID)
        *(int *) ctid = t->pid;
    t->state = PROC_ACTIVE;
    
    // Not while the process ends or runs exec (it would wait for this one)
    uint64_t f = sched_lock_irqsave();
    if(thread_must_exit(me) || p->state == PROC_STOPPED) {
        sched_unlock_irqrestore(f);
        free_thread(t);
        return -EINTR;      // this thread stops at the end of the call
    }
    p->live_threads++;
    sched_unlock_irqrestore(f);
    int tid = t->pid;
    sched_add_thread(t);
    return tid;
}
