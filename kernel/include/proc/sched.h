/*
 * Scheduler (kernel/proc/sched.c)
 */

#ifndef SCHED_H
#define SCHED_H

#include <proc/proc.h>
#include <proc/spinlock.h>

process_t *get_cur_proc();
thread_t *get_cur_thread();     // the thread that runs this code
int proc_on_cpu(process_t *p);  // a thread of p runs on a CPU (or its stack is still in use)
/*
 * Finding a process by the id of one of its threads (a hash table, pid_lock):
 * - get_proc_by_id: with sched_lock held (the process can't be removed meanwhile)
 * - proc_get: without it; the process_t stays in memory until proc_put (a removed
 *   process is PROC_STOPPED, with no files nor address space: check the state)
 */
process_t *get_proc_by_id(int id);
process_t *proc_get(int id);
void proc_put(process_t *p);
// Another thread of this CPU's queue gets its turn (also with the interrupts off)
void sched_yield();
// force: the running thread gives the CPU away (sched_yield)
uint64_t schedule(uint64_t rsp, int force);
int sched_cpu_idle();           // the idle process runs on this CPU
void sched_start_idle();        // the idle process of this CPU
void sched_enter_cpu();         // an AP takes its idle thread (kernel/arch/x86_64/smp.c), never returns
process_t *sched_first();       // a process of the list (start of a walk, with sched_lock)
// The process list, the pid table, signals and alarms (not the run queues: each
// CPU has its own, under cpu_t.rq_lock). Order: sched_lock -> a wait queue's
// lock -> a run queue's lock
extern spinlock_t sched_lock;
uint64_t sched_lock_irqsave();
void sched_unlock_irqrestore(uint64_t flags);
void isr_after_switch();
/*
 * Sleeping (kernel/proc/waitq.c): the thread sets blocked = 1 itself. sched_unblock
 * ends the sleep (blocked 1 -> 0 under the thread's run queue lock) and queues
 * it: 1 if this call ended it, 0 if it wasn't sleeping (someone else won)
 */
int sched_unblock(thread_t *t);
void sched_sleep_timeout(thread_t *t);  // the current thread: its wake_at on this CPU's timer
void sched_signal_wake(process_t *p);   // signals for p (sched_lock held): sleepers that take them wake
void sched_thread_signal_wake(thread_t *t);     // the same for a signal sent to t alone
void sched_alarm_set(process_t *p);     // p->alarm_at changed (sched_lock held): this CPU fires it
int sched_need_resched();
void sched_add_proc(process_t *p);
void sched_remove_proc(process_t *p);       // sched_lock held
// Threads of a live process: sched_add_thread links t after the main thread and
// queues it (0: the process takes no threads now); sched_remove_thread (t ended,
// on_cpu < 0, not the main one) takes it out of the scheduler and of the process
// (the caller frees it). Both take sched_lock, which may be held already
int sched_add_thread(thread_t *t);
void sched_remove_thread(thread_t *t);
void sched_take_main(thread_t *t);          // sched_lock held (exec by another thread)
thread_t *sched_find_thread(int tid);       // sched_lock held
// CPU affinity (bit i: CPU i). tid 0: the calling thread. 0 or -errno
int sched_setaffinity(int tid, const cpu_set_t *mask);
int sched_getaffinity(int tid, cpu_set_t *mask);
size_t sched_affinity_size(void);
void sched_copy_affinity(thread_t *dst, thread_t *src);
void sched_init();
// Where the time of t went until now (sched_lock held)
void sched_thread_times(thread_t *t, mx_thread_times_record_t *r);
// If t sleeps and is off the CPU: fn(t, arg), while it can't wake up. What it waits
// for and its kernel stack are safe to read then. sched_lock held; fn takes no locks
void sched_with_sleeper(thread_t *t, void (*fn)(thread_t *t, void *arg), void *arg);
void sched_load_sample();                   // every 5 s, from a thread
void sched_load(uint32_t load[3]);          // as load of mx_system_info_t
int get_nproc();
int get_nthreads();
struct info_buf;
void sched_cpus_list(struct info_buf *b);   // MX_INFO_CPUS

#endif
