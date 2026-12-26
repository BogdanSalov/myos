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


#ifndef THREAD_H
#define THREAD_H

#include <types.h>
#include <proc/ksig.h>
#include <shared/sched.h>

#define KERNEL_STACK_SIZE   (16 * 1024)     // KSTACK_PAGES in mm/kstack.h

struct waitq;
struct proc;
struct regs;

/*
 * A thread is what the scheduler runs (kernel/proc/sched.c): its own kernel stack,
 * registers, FPU state, sleep state, CPU and signal mask. What the threads of a
 * program share (address space, files, signal handlers, process-directed
 * signals, heap) is in its process_t (parent). clone(CLONE_THREAD) adds threads
 * (kernel/proc/thread.c); exit ends one, exit_group all of them.
 */
typedef struct thread {
    pid_t pid;                      // thread id (the main thread's is the process id)
    int time;                       // thread's time slice in ms
    int main;                       // if it's the main thread
    int state;                      // thread's state
    void *parent;                   // pointer to proc
    uintptr_t eip;                  // start instruction pointer
    uintptr_t esp;                  // start stack pointer (user stack for programs)
    uintptr_t esp_kernel;           // saved kernel stack pointer (struct regs frame)
    uintptr_t stack_kernel_limit;   // top of the kernel stack
    void *kernel_stack;             // kernel stack (with a guard page below it)
    int wake_here;                  // about to sleep: a thread it wakes should run on its CPU
    void *fpu;                      // FPU/SSE/AVX registers while it doesn't run (kernel/include/arch/x86_64/fpu.h)
    struct thread *next;            // the threads of the same process (circular)
    struct thread *prec;
    struct thread *hash_next;       // in the id table (kernel/proc/sched.c, pid_lock)
    // Scheduling (kernel/proc/sched.c): the run queue of CPU `cpu`, under its rq_lock
    struct thread *run_next;        // in that run queue (on_rq)
    struct thread *run_prev;
    volatile int cpu;               // the CPU whose run queue it belongs to (= the one running it)
    int on_rq;                      // waiting in that run queue
    struct thread *tm_next;         // sleeping with a timeout: in the timed list of `cpu`
    struct thread *tm_prev;
    int on_timed;
    cpu_set_t affinity;     // CPUs it may run on (bit i: CPU i; sched_setaffinity)
    // Wait queues (kernel/proc/waitq.c): a blocked thread is not run until woken. The
    // one who ends the sleep turns blocked 1 -> 0 (sched_try_unblock) and queues it
    volatile int blocked;
    struct waitq *volatile wait_on; // the queue whose list it is in (NULL: none)
    struct thread *wq_next;         // in the list of wait_on (under its lock)
    struct thread *wq_prev;
    uint64_t wake_at;               // clock_ns() when the timeout ends
    int wait_timeout;               // wake_at is valid
    volatile int timed_out;
    // CPUs
    volatile int on_cpu;            // the CPU that runs it, -1: none
    int last_cpu;                   // where it ran last
    // Signals (kernel/proc/signal.c): the handlers and process-directed ones are in process_t
    volatile uint64_t sig_pending;  // sent to this thread (a fault, tgkill); bit sig - 1
    uint64_t sig_mask;              // blocked by this thread
    uint64_t sig_wait;              // rt_sigtimedwait: these blocked ones end the wait too
    uint64_t sig_saved_mask;        // rt_sigsuspend: the mask to restore (sig_restore_mask)
    int sig_restore_mask;           // after the handler (in its frame) or at the end of the call
    // sigaltstack: the stack of handlers with SA_ONSTACK (alt_size 0: none)
    uint64_t alt_sp, alt_size;
    // The thread pointer of the program (%fs base, MSR_FS_BASE): its TLS block.
    // Set by arch_prctl(ARCH_SET_FS); loaded by the scheduler when it changes
    uint64_t fs_base;
    // Futex it waits on (kernel/proc/futex.c): the key
    uint64_t futex_space;           // private: the address space; shared: 0
    uint64_t futex_addr;            // private: the user address; shared: the physical one
    // CLONE_CHILD_CLEARTID / set_tid_address: when the thread exits, 0 is written
    // there and one futex waiter is woken (pthread_join)
    uint64_t clear_tid;
    // Files a system call uses (kernel/arch/x86_64/syscall.c get_file): each holds a reference,
    // dropped at the end of the call, so another thread's close can't free them
    int n_borrowed;
    void *borrowed[32];
    // Its handle object (kernel/proc/task.c h_thread_self): made on first use, one
    // reference dropped by free_thread
    struct kobject *hobj;
    // Accounting for /proc/<pid>/threads (kernel/proc/sched.c account, schedule)
    uint64_t cpu_ns, user_ns, sys_ns;   // like process_t's, for this thread only
    uint64_t nvcsw;                 // switched out because it went to sleep
    uint64_t nivcsw;                // switched out while still ready (preempted)
    uint64_t start_ticks;           // uptime when it was made
    const char *wait_what;          // what its current sleep is for (waitq_reason), NULL: unnamed
} thread_t;

#define thread_proc(t)  ((struct proc *) (t)->parent)

thread_t *create_thread();
void free_thread(thread_t *thread);
// The new thread t goes on where the calling one is (fork, clone): it returns from the
// system call with frame r with 0, on stack (0: the address the caller has)
void thread_copy_context(thread_t *t, const struct regs *r, uint64_t stack);

#endif
