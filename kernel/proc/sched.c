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


#include <proc/sched.h>
#include <proc/task.h>
#include <mm/memory.h>
#include <arch/x86_64/hal.h>
#include <shared/string.h>
#include <drivers/io.h>
#include <panic.h>
#include <drivers/pit.h>
#include <arch/x86_64/fpu.h>
#include <proc/signal.h>
#include <arch/x86_64/timer.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/percpu.h>
#include <proc/spinlock.h>
#include <proc/atomic.h>
#include <proc/init.h>
#include <drivers/serial.h>
#include <drivers/cpu.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/tss.h>
#include <kmsg.h>
#include <net/net.h>
#include <drivers/usb.h>

#include <shared/errno.h>
#include <fs/textbuf.h>
#include <proc/subject.h>

/*
 * The scheduler runs threads. Each CPU has its own run queue (cpu_t.rq_first,
 * a FIFO of ready threads under cpu_t.rq_lock) and runs its current thread
 * (cpu_t.current) or its idle thread. A thread belongs to the queue of one CPU
 * (thread_t.cpu): the CPU that runs it, or the one whose queue it waits in.
 *
 * Locks, in the order they are taken:
 *   sched_lock (the process list, the pid table, signals, alarms; never in the
 *   path of a switch) -> a wait queue's lock (kernel/proc/waitq.c) -> one rq_lock.
 * Two rq_locks are held together only with a trylock (stealing work), so no
 * order between them is needed.
 *
 * Sleeping: the thread sets blocked = 1 itself; whoever ends the sleep (a wake
 * of its wait queue, its timeout, a signal) turns blocked 1 -> 0 under the
 * rq_lock of the thread's CPU (sched_unblock) and puts it in a run queue. Only
 * one of them can win, and while it holds that lock the thread can't switch,
 * so it is either still running (nothing to do: its CPU sees blocked == 0 and
 * keeps it) or off the CPU (queued now). A thread is never in a queue while
 * another CPU runs it; a CPU that switched away from a thread marks it free
 * (on_cpu = -1) only after leaving its kernel stack (isr_after_switch, called
 * by kernel/arch/x86_64/isr.asm), and nobody else takes it before that.
 *
 * Where a thread goes when it wakes up or starts (select_cpu): an idle CPU,
 * first the one it ran on last if its whole core is idle, then one on a core
 * with all its hardware threads idle, then any idle one; with no idle CPU the
 * CPU that woke it (it runs the thread at its next scheduling, like before) or
 * a clearly less busy one. Only CPUs in the thread's affinity mask.
 *
 * Balancing: a CPU with nothing to run takes a waiting thread from the busiest
 * queue (pull); a CPU whose time slice ended takes one from a queue at least two
 * threads longer than its own every BALANCE_NS; a CPU that switches away while
 * threads wait in its queue wakes an idle CPU to pull one. Hyper-threading: a
 * thread whose slice ended on a core whose other thread is busy moves to a core
 * that has nothing to do (push, isr_after_switch).
 *
 * Timeouts and alarms: each CPU keeps the threads that sleep with a timeout on
 * it (cpu_t.tm_first, sorted) and the alarms set on it (process_t.alarm_cpu);
 * its timer covers them, the end of its time slice and nothing else (an idle
 * CPU with nothing to wait for gets no interrupt).
 */
spinlock_t sched_lock = RSPINLOCK_INIT("scheduler");
static process_t *proc_list = NULL;     // a process of the list (where the walks start)
static int n_proc = 1;
static volatile int n_threads = 0;

#define BALANCE_NS  (20 * NSEC_PER_MSEC)    // periodic balancing of a busy CPU

thread_t *get_cur_thread() {
    return this_cpu_read(current);      // one instruction: right on any CPU
}

process_t *get_cur_proc() {
    thread_t *t = this_cpu_read(current);
    return t ? thread_proc(t) : NULL;   // our own thread: the same on any CPU
}

process_t *sched_first() {
    return proc_list;
}

uint64_t sched_lock_irqsave() {
    return spin_lock_irqsave(&sched_lock);
}

void sched_unlock_irqrestore(uint64_t flags) {
    spin_unlock_irqrestore(&sched_lock, flags);
}

int proc_on_cpu(process_t *p) {
    thread_t *t = p->thread_list;
    for(int i = 0; t && i < p->threads; i++, t = t->next)
        if(t->on_cpu >= 0)
            return 1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Thread ids                                                                */
/* ------------------------------------------------------------------------- */

/*
 * Thread id -> thread (-> its process): PID_HASH chains of thread_t.hash_next.
 * Changed with sched_lock and pid_lock held (sched_add_proc, sched_remove_proc),
 * so either lock is enough to read it. pid_lock is taken last: nothing else is
 * taken while holding it
 */
#define PID_HASH 256
static thread_t *pid_hash[PID_HASH];
static spinlock_t pid_lock = SPINLOCK_INIT("pid table");

static inline unsigned pid_bucket(int id) {
    return (unsigned) id % PID_HASH;
}

static void pid_hash_add_thread(thread_t *t) {
    uint64_t f = spin_lock_irqsave(&pid_lock);
    unsigned b = pid_bucket(t->pid);
    t->hash_next = pid_hash[b];
    pid_hash[b] = t;
    spin_unlock_irqrestore(&pid_lock, f);
}

static void pid_hash_del_thread(thread_t *t) {
    uint64_t f = spin_lock_irqsave(&pid_lock);
    thread_t **pp = &pid_hash[pid_bucket(t->pid)];
    while(*pp && *pp != t)
        pp = &(*pp)->hash_next;
    if(*pp)
        *pp = t->hash_next;
    t->hash_next = NULL;
    spin_unlock_irqrestore(&pid_lock, f);
}

// pid_lock or sched_lock held
static thread_t *tid_lookup(int id) {
    for(thread_t *t = pid_hash[pid_bucket(id)]; t; t = t->hash_next)
        if(t->pid == id)
            return t;
    return NULL;
}

thread_t *sched_find_thread(int tid) {
    return tid_lookup(tid);
}

static process_t *pid_lookup(int id) {
    thread_t *t = tid_lookup(id);
    return t ? (process_t *) t->parent : NULL;
}

process_t *get_proc_by_id(int id) {
    ASSERT(spin_held(&sched_lock) || panic_cpu >= 0);
    return pid_lookup(id);
}

process_t *proc_get(int id) {
    uint64_t f = spin_lock_irqsave(&pid_lock);
    process_t *p = pid_lookup(id);
    if(p)
        __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
    spin_unlock_irqrestore(&pid_lock, f);
    return p;
}

/* ------------------------------------------------------------------------- */
/* Run queues (the rq_lock of the CPU held)                                  */
/* ------------------------------------------------------------------------- */

static cpu_set_t idle_cpus, queued_cpus, sched_cpus;

static int cpu_mask_words(void) {
    return (cpu_count() + 63) / 64;
}

static void set_cpu_bit(cpu_set_t *mask, int id, int set) {
    unsigned long *word = &mask->bits[id / 64];
    unsigned long bit = 1UL << (id % 64);
    /* Run queues update only their own bit, but share the word. */
    unsigned long current = __atomic_load_n(word, __ATOMIC_RELAXED);
    if(set && !(current & bit))
        __atomic_fetch_or(word, bit, __ATOMIC_RELEASE);
    else if(!set && (current & bit))
        __atomic_fetch_and(word, ~bit, __ATOMIC_RELEASE);
}

static unsigned long cpu_mask_word(const cpu_set_t *mask, int word) {
    return __atomic_load_n(&mask->bits[word], __ATOMIC_ACQUIRE);
}

static void rq_push(cpu_t *c, thread_t *t) {
    t->run_next = NULL;
    t->run_prev = c->rq_last;
    if(c->rq_last)
        c->rq_last->run_next = t;
    else
        c->rq_first = t;
    c->rq_last = t;
    t->on_rq = 1;
    t->cpu = c->id;
    if(c->rq_len++ == 0) {
        set_cpu_bit(&idle_cpus, c->id, 0);
        set_cpu_bit(&queued_cpus, c->id, 1);
    }
}

static void rq_del(cpu_t *c, thread_t *t) {
    if(t->run_prev)
        t->run_prev->run_next = t->run_next;
    else
        c->rq_first = t->run_next;
    if(t->run_next)
        t->run_next->run_prev = t->run_prev;
    else
        c->rq_last = t->run_prev;
    t->run_next = t->run_prev = NULL;
    t->on_rq = 0;
    if(--c->rq_len == 0)
        set_cpu_bit(&queued_cpus, c->id, 0);
}

// The timed list: sleepers with a timeout, the soonest first
static void tm_add(cpu_t *c, thread_t *t) {
    thread_t *prev = NULL, *q = c->tm_first;
    while(q && q->wake_at <= t->wake_at) {
        prev = q;
        q = q->tm_next;
    }
    t->tm_prev = prev;
    t->tm_next = q;
    if(prev)
        prev->tm_next = t;
    else
        c->tm_first = t;
    if(q)
        q->tm_prev = t;
    t->on_timed = 1;
}

static void tm_del(cpu_t *c, thread_t *t) {
    if(t->tm_prev)
        t->tm_prev->tm_next = t->tm_next;
    else
        c->tm_first = t->tm_next;
    if(t->tm_next)
        t->tm_next->tm_prev = t->tm_prev;
    t->tm_next = t->tm_prev = NULL;
    t->on_timed = 0;
}

static inline uint64_t rq_lock(cpu_t *c) {
    return spin_lock_irqsave(&c->rq_lock);
}

static inline void rq_unlock(cpu_t *c, uint64_t f) {
    spin_unlock_irqrestore(&c->rq_lock, f);
}

/**
 * Locks the run queue of t: its cpu may change until the lock is taken (only
 * with the old CPU's lock held, or while nobody else can reach the thread)
 */
static cpu_t *task_rq_lock(thread_t *t, uint64_t *f) {
    for(;;) {
        cpu_t *c = get_cpu(t->cpu);
        *f = rq_lock(c);
        if(t->cpu == c->id)
            return c;
        rq_unlock(c, *f);
    }
}

/* Each word is also sampled outside the owner's run queue lock. */
static unsigned long affinity_word(const thread_t *t, int word) {
    return __atomic_load_n(&t->affinity.bits[word], __ATOMIC_RELAXED);
}

static inline int allowed(thread_t *t, cpu_t *c) {
    return (affinity_word(t, c->id / 64) >> (c->id % 64)) & 1UL;
}

// Threads that want this CPU: waiting in its queue and the one running (not idle)
static inline int cpu_load(cpu_t *c) {
    return c->rq_len + (c->current != c->idle);
}

/* ------------------------------------------------------------------------- */
/* Idle threads, the CPUs entering the scheduler                             */
/* ------------------------------------------------------------------------- */

// Runs when every other thread sleeps (never blocked): one per CPU
static void idle_main() {
    for(;;)
        asm volatile("sti; hlt");
}

/**
 * Creates the idle process of CPU c (marked idle before any CPU can see it)
 */
static thread_t *start_idle(cpu_t *c) {
    char name[16];
    if(c->id)
        snprintf(name, sizeof(name), "idle%d", c->id);
    else
        strcpy(name, "idle");
    int idle = start_kernel_proc_ex(name, &idle_main, c->id);
    process_t *p = proc_get(idle);
    if(p == NULL)
        panic("no memory for the idle process of CPU %d", c->id);
    thread_t *t = p->thread_list;
    proc_put(p);
    return t;
}

void sched_start_idle() {
    preempt_disable();
    cpu_t *c = this_cpu();
    preempt_enable();
    this_cpu_write(idle, start_idle(c));
}

/**
 * The other CPUs that started (kernel/arch/x86_64/smp.c) get their idle thread and enter the
 * scheduler: each one waits in hlt for c->idle, then runs sched_enter_cpu
 */
static void sched_start_cpus() {
    int n = 0;
    for(int i = 1; i < cpu_count(); i++) {
        cpu_t *c = get_cpu(i);
        if(!c->online || c->idle)
            continue;
        thread_t *t = start_idle(c);
        smp_mb();
        c->idle = t;
        lapic_send_ipi(c->apic_id, IRQ_IPI_RESCHED);
        n++;
    }
    uint64_t deadline = clock_ns() + NSEC_PER_SEC;
    int ready = 1;
    for(int i = 1; i < cpu_count(); i++) {
        cpu_t *c = get_cpu(i);
        if(!c->idle)
            continue;
        while(!__atomic_load_n(&c->sched_ready, __ATOMIC_ACQUIRE) && clock_ns() < deadline)
            cpu_relax();
        if(c->sched_ready)
            ready++;
        else
            printk(KERN_ERR "SMP: CPU %d did not enter the scheduler\n", c->id);
    }
    if(n)
        printk("SMP: the scheduler runs on %d CPUs (a run queue each)\n", ready);
}

/**
 * An AP enters the scheduler (from its wait loop in kernel/arch/x86_64/smp.c, interrupts off):
 * it becomes its idle thread and never returns
 */
void sched_enter_cpu() {
    cpu_t *c = this_cpu();
    thread_t *t = c->idle;
    uint64_t f = rq_lock(c);
    t->on_cpu = c->id;
    t->last_cpu = c->id;
    t->cpu = c->id;
    c->current = t;
    c->slice_start = c->last_account = clock_ns();
    smp_mb();
    set_cpu_bit(&sched_cpus, c->id, 1);
    __atomic_store_n(&c->sched_ready, 1, __ATOMIC_RELEASE);
    set_cpu_bit(&idle_cpus, c->id, 1);
    rq_unlock(c, f);
    set_rsp0(t->stack_kernel_limit);
    change_page_directory(proc_pdir(thread_proc(t)));
    timer_set_next(0);
    isr_enter_frame(t->esp_kernel);
}

/**
 * pid 1: starts the programs (system/core/init)
 */
void main_proc() {
    sched_start_idle();
    sched_start_cpus();
    irq_balance();          // the device interrupts go to all the CPUs now (kernel/arch/x86_64/apic.c)
    serial_start();
    net_start();            // the "net" thread (devices and protocol timers)
    vfs_sync_start();       // the "sync" thread (filesystems that write later)
    usb_start();            // the "usb" thread (devices plugged in later)
    proc_reaper_start();    // the "reaper" thread (files of zombies)
    init_main();
}

/* ------------------------------------------------------------------------- */
/* Choosing a CPU                                                            */
/* ------------------------------------------------------------------------- */

/*
 * Lock-free reads of other CPUs' state: a hint, the queues stay right anyway.
 * A CPU already told to look for work (kick_pending) counts as busy
 */
static int cpu_is_free(cpu_t *c) {
    return c->online && c->sched_ready && c->current == c->idle && c->rq_len == 0 &&
           !__atomic_load_n(&c->kick_pending, __ATOMIC_ACQUIRE);
}

// The other hardware threads of c's core run something (or are about to)
static int sibling_busy(cpu_t *c) {
    for(cpu_t *s = c->smt_next; s && s != c; s = s->smt_next)
        if(s->sched_ready && !cpu_is_free(s))
            return 1;
    return 0;
}

static void refresh_idle(cpu_t *c) {
    set_cpu_bit(&idle_cpus, c->id, cpu_is_free(c));
}

/* Prefer a whole core. Within that class prefer the previous CPU, then
 * another in its package. Keep an allowed SMT thread as the fallback. */
static int pick_idle_cpu_but(thread_t *t, cpu_t *not) {
    cpu_t *last = t ? get_cpu(t->last_cpu) : NULL;
    cpu_t *home = last ? last : this_cpu_raw();
    if(last && (last == not || !allowed(t, last)))
        last = NULL;
    if(last && cpu_is_free(last) && !sibling_busy(last))
        return last->id;
    int remote_core = -1, local_thread = -1, remote_thread = -1;
    int words = cpu_mask_words();
    for(int word = 0; word < words; word++) {
        unsigned long candidates = cpu_mask_word(&idle_cpus, word);
        if(t)
            candidates &= affinity_word(t, word);
        while(candidates) {
            int id = word * 64 + __builtin_ctzl(candidates);
            candidates &= candidates - 1;
            cpu_t *c = get_cpu(id);
            if(c == not || !cpu_is_free(c))
                continue;
            if(!sibling_busy(c)) {
                if(c->package_id == home->package_id)
                    return id;
                if(remote_core < 0)
                    remote_core = id;
            } else if(c->package_id == home->package_id) {
                if(local_thread < 0)
                    local_thread = id;
            } else if(remote_thread < 0) {
                remote_thread = id;
            }
        }
    }
    if(remote_core >= 0)
        return remote_core;
    if(last && cpu_is_free(last))
        return last->id;
    return local_thread >= 0 ? local_thread : remote_thread;
}

static int free_core_but(cpu_t *c, thread_t *t) {
    int words = cpu_mask_words();
    for(int word = 0; word < words; word++) {
        unsigned long candidates = cpu_mask_word(&idle_cpus, word);
        if(t)
            candidates &= affinity_word(t, word);
        while(candidates) {
            int id = word * 64 + __builtin_ctzl(candidates);
            candidates &= candidates - 1;
            cpu_t *other = get_cpu(id);
            if(other != c && !cpu_smt_siblings(c, other) && cpu_is_free(other) && !sibling_busy(other))
                return 1;
        }
    }
    return 0;
}

static cpu_t *least_loaded_cpu(thread_t *t, int limit) {
    cpu_t *best = NULL;
    int words = cpu_mask_words();
    for(int word = 0; word < words; word++) {
        unsigned long candidates = cpu_mask_word(&sched_cpus, word) & affinity_word(t, word);
        while(candidates) {
            int id = word * 64 + __builtin_ctzl(candidates);
            candidates &= candidates - 1;
            cpu_t *c = get_cpu(id);
            if(!c->sched_ready)
                continue;
            int load = cpu_load(c);
            if(load < limit) {
                best = c;
                limit = load;
            }
        }
    }
    return best;
}

/**
 * Where a ready thread should wait (interrupts off): an idle CPU, else the CPU
 * running this code (it gives the thread the CPU at its next scheduling) or
 * home (its cache), else one clearly less busy. Only CPUs it may run on
 */
static cpu_t *select_cpu(thread_t *t, cpu_t *home) {
    // h_signal_wait: this CPU is free in a moment, and has what the two share in its cache
    cpu_t *here = this_cpu_raw();
    if(here->current && here->current->wake_here && here->rq_len == 0 && allowed(t, here))
        return here;
    int i = pick_idle_cpu_but(t, NULL);
    if(i >= 0)
        return get_cpu(i);
    cpu_t *cand[2] = { this_cpu_raw(), home };
    cpu_t *best = NULL;
    int best_load = 0x7FFFFFFF;
    for(int k = 0; k < 2; k++) {
        cpu_t *c = cand[k];
        if(c && c->sched_ready && allowed(t, c) && cpu_load(c) < best_load) {
            best = c;
            best_load = cpu_load(c);
        }
    }
    cpu_t *less_loaded = least_loaded_cpu(t, best ? best_load - 1 : best_load);
    if(less_loaded)
        return less_loaded;
    if(best == NULL) {
        // No allowed CPU schedules yet (boot): any that does
        best = (home && home->sched_ready) ? home : get_cpu(0);
    }
    return best;
}

/**
 * Tells CPU c to look at its queue: an IPI if it is idle and another CPU (this
 * one schedules on the way out of the interrupt or the call anyway)
 */
static void kick(cpu_t *c) {
    if(c == this_cpu_raw() || !c->online || !c->sched_ready)
        return;
    if(!__atomic_exchange_n(&c->kick_pending, 1, __ATOMIC_ACQ_REL))
        sched_kick(c->id);
}

// Threads wait in c's queue: an idle CPU takes one (it pulls, see pull_work)
static void kick_idle_for(cpu_t *c) {
    if(c->rq_len == 0 || cpu_count() < 2)
        return;
    int i = pick_idle_cpu_but(NULL, c);
    if(i >= 0)
        kick(get_cpu(i));
}

/**
 * t was put in c's queue (c's lock held): make sure somebody runs it soon
 */
static void queued(cpu_t *c, thread_t *t) {
    if(c->current == c->idle) {
        kick(c);
    } else if(c == this_cpu_raw()) {
        if(c->woken == NULL)
            c->woken = t;       // runs at this CPU's next scheduling (sched_need_resched)
    }
    // A busy CPU elsewhere: at the end of its slice (or another one pulls it)
}

/**
 * t can run (the lock of its CPU c held, released here): into a run queue,
 * unless it runs already, is queued or has ended
 */
static void activate(cpu_t *c, thread_t *t, uint64_t f) {
    process_t *p = thread_proc(t);
    if(t->on_rq || c->current == t || p->idle || t->state == PROC_STOPPED || p->state == PROC_STOPPED) {
        rq_unlock(c, f);
        return;
    }
    if(t->on_cpu >= 0) {
        // c switched away from it a moment ago and is still on its stack: c
        // runs it again, or another CPU pulls it once c let it go
        rq_push(c, t);
        queued(c, t);
        rq_unlock(c, f);
        return;
    }
    cpu_t *d = select_cpu(t, c);
    if(d != c) {
        // Nobody else can reach t meanwhile: not blocked, not queued, not running
        t->cpu = d->id;
        rq_unlock(c, f);
        f = rq_lock(d);
    }
    rq_push(d, t);
    queued(d, t);
    rq_unlock(d, f);
}

/* ------------------------------------------------------------------------- */
/* Sleeping and waking (kernel/proc/waitq.c)                                        */
/* ------------------------------------------------------------------------- */

int sched_unblock(thread_t *t) {
    uint64_t f;
    cpu_t *c = task_rq_lock(t, &f);
    int one = 1;
    if(!__atomic_compare_exchange_n((int *) &t->blocked, &one, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        rq_unlock(c, f);
        return 0;
    }
    if(t->on_timed)
        tm_del(c, t);
    c->nr_wakeups++;
    activate(c, t, f);
    return 1;
}

void sched_sleep_timeout(thread_t *t) {
    uint64_t f = rq_lock(this_cpu_raw());
    cpu_t *c = this_cpu_raw();
    ASSERT(t->cpu == c->id && t == c->current);
    if(t->on_timed)
        tm_del(c, t);
    tm_add(c, t);
    rq_unlock(c, f);
}

/**
 * Signals were sent to p (sched_lock held): its sleeping threads that must
 * handle them (or stop: killed) wake up
 */
void sched_signal_wake(process_t *p) {
    smp_mb();       // the pending bits before the blocked flags (do_sleep: the reverse)
    thread_t *t = p->thread_list;
    for(int i = 0; t && i < p->threads; i++, t = t->next) {
        if(!t->blocked)
            continue;
        if(proc_is_kernel(p) ? p->killed : thread_interrupted(t))
            sched_unblock(t);
    }
}

void sched_thread_signal_wake(thread_t *t) {
    smp_mb();
    if(t->blocked && thread_interrupted(t))
        sched_unblock(t);
}

int sched_need_resched() {
    cpu_t *c = this_cpu();
    return c->need_resched || (c->woken != NULL && c->woken != c->current);
}

int sched_cpu_idle() {
    cpu_t *c = this_cpu();
    return c->current == c->idle;
}

/* ------------------------------------------------------------------------- */
/* Timers and alarms                                                         */
/* ------------------------------------------------------------------------- */

/**
 * The next timer interrupt of c (its lock held): the first timeout or alarm on
 * it, and the end of the time slice if a thread (not idle) runs. An idle CPU
 * with nothing to wait for gets no interrupt (tickless)
 */
static void program_timer(cpu_t *c) {
    uint64_t next = c->tm_first ? c->tm_first->wake_at : 0;
    uint64_t alarm = c->alarm_next;
    if(alarm && (next == 0 || alarm < next))
        next = alarm;
    if(c->current != c->idle) {
        uint64_t end = c->slice_start + (uint64_t) c->current->time * NSEC_PER_MSEC;
        if(next == 0 || end < next)
            next = end;
    }
    timer_set_next(next);
}

void sched_alarm_set(process_t *p) {
    cpu_t *c = this_cpu();
    p->alarm_cpu = c->id;
    if(c->alarm_next == 0 || p->alarm_at < c->alarm_next)
        c->alarm_next = p->alarm_at;
    uint64_t f = rq_lock(c);
    program_timer(c);
    rq_unlock(c, f);
}

// Alarms of this CPU that are due: SIGALRM (sched_lock taken here)
static void run_alarms(cpu_t *c) {
    uint64_t f = sched_lock_irqsave();
    uint64_t now = clock_ns(), next = 0;
    process_t *p = proc_list;
    for(int i = 0; p && i < n_proc; i++, p = p->next) {
        if(p->alarm_cpu != c->id || !p->alarm_at || p->state == PROC_STOPPED || proc_is_kernel(p))
            continue;
        proc_check_alarm(p, now);
        if(p->alarm_at && (next == 0 || p->alarm_at < next))
            next = p->alarm_at;
    }
    c->alarm_next = next;
    sched_unlock_irqrestore(f);
    f = rq_lock(c);
    program_timer(c);
    rq_unlock(c, f);
}

// Sleepers of c whose timeout ended (c's lock held): ready again
static void expire_sleeps(cpu_t *c, thread_t *cur) {
    thread_t *t;
    while((t = c->tm_first) != NULL && t->wake_at <= c->sched_now) {
        tm_del(c, t);
        int one = 1;
        if(!__atomic_compare_exchange_n((int *) &t->blocked, &one, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            continue;
        t->timed_out = 1;
        c->nr_wakeups++;
        process_t *p = thread_proc(t);
        if(t != cur && !t->on_rq && t->state != PROC_STOPPED && p->state != PROC_STOPPED)
            rq_push(c, t);
    }
}

/* ------------------------------------------------------------------------- */
/* Balancing                                                                 */
/* ------------------------------------------------------------------------- */

/**
 * Takes a waiting thread from src's queue into c's (c's lock held; src's only
 * if free right now: no lock order between run queues). The last one in the
 * queue (it would wait the longest), not one src is still leaving
 */
static int steal_one(cpu_t *c, cpu_t *src) {
    uint64_t f;
    if(src->rq_len == 0 || !spin_trylock_irqsave(&src->rq_lock, &f))
        return 0;
    int got = 0;
    for(thread_t *t = src->rq_last; t; t = t->run_prev) {
        if(t->on_cpu >= 0 || !allowed(t, c) || t == src->woken)
            continue;
        rq_del(src, t);
        rq_push(c, t);
        c->nr_pulled++;
        got = 1;
        break;
    }
    int more = src->rq_len > 0;
    spin_unlock_irqrestore(&src->rq_lock, f);
    if(got && more)
        kick_idle_for(src);     // still more waiting there: another idle CPU helps
    return got;
}

/**
 * idle: c has nothing to run, takes a thread from the longest queue.
 * Otherwise (its slice ended): only from a queue whose CPU has at least two
 * threads more than c
 */
static void pull_work(cpu_t *c, int idle) {
    if(cpu_count() < 2)
        return;
    // Hyper-threading: a core with nothing to do is a better place
    if(idle && sibling_busy(c) && free_core_but(c, NULL))
        return;
    int mine = c->rq_len + (idle ? 0 : 1);
    cpu_t *best[2] = {NULL, NULL};
    int score[2] = {0, 0};
    int words = cpu_mask_words();
    for(int word = 0; word < words; word++) {
        unsigned long candidates = cpu_mask_word(&queued_cpus, word);
        while(candidates) {
            int id = word * 64 + __builtin_ctzl(candidates);
            candidates &= candidates - 1;
            cpu_t *src = get_cpu(id);
            if(src == c || !src->sched_ready || (!idle && cpu_load(src) < mine + 2))
                continue;
            int len = src->rq_len;
            if(len == 0)
                continue;
            /* Prefer the same package when queue lengths are equal. */
            int rank = 2 * len + (src->package_id == c->package_id);
            if(rank > score[0]) {
                best[1] = best[0];
                score[1] = score[0];
                best[0] = src;
                score[0] = rank;
            } else if(rank > score[1]) {
                best[1] = src;
                score[1] = rank;
            }
        }
    }
    if(best[0] && !steal_one(c, best[0]) && best[1])
        steal_one(c, best[1]);
}

/* ------------------------------------------------------------------------- */
/* Switching                                                                 */
/* ------------------------------------------------------------------------- */

/**
 * The CPU time since the last accounting goes to the process of t (to the
 * program or to the kernel, from where the interrupt found it), or to the idle time
 */
static void account(cpu_t *c, thread_t *t, int user) {
    uint64_t d = c->sched_now - c->last_account;
    c->last_account = c->sched_now;
    if(t == c->idle) {
        c->idle_ns += d;
        return;
    }
    process_t *p = thread_proc(t);
    p->cpu_ns += d;
    t->cpu_ns += d;
    if(user) {
        p->user_ns += d;
        t->user_ns += d;
    } else {
        p->sys_ns += d;
        t->sys_ns += d;
    }
}

/**
 * Sends t (off every CPU, but on_cpu still set by c: nobody else touches it)
 * to the queue of a CPU it may run on: an idle one, else c if allowed, else
 * the least busy one. on_cpu is released under the lock of that queue
 */
static void push_thread(cpu_t *c, thread_t *t) {
    cpu_t *d = NULL;
    int i = pick_idle_cpu_but(t, c);
    if(i >= 0)
        d = get_cpu(i);
    else if(allowed(t, c))
        d = c;
    else
        d = least_loaded_cpu(t, 0x7FFFFFFF);
    if(d == NULL)
        d = c;
    uint64_t f = rq_lock(d);
    process_t *p = thread_proc(t);
    int alive = t->state != PROC_STOPPED && p->state != PROC_STOPPED;
    if(alive)
        rq_push(d, t);
    smp_mb();
    t->on_cpu = -1;
    if(d != c)
        c->nr_pushed++;
    if(alive && d == c && c->current == c->idle)
        lapic_send_self_ipi(IRQ_IPI_RESCHED);   // the free core got busy: run it here again
    else if(alive)
        kick(d);
    rq_unlock(d, f);
}

/**
 * Work of schedule() done without the run queue lock: threads to move to an
 * allowed CPU
 */
static void after_schedule(cpu_t *c, int clean) {
    thread_t *t;
    while((t = c->limbo) != NULL) {
        c->limbo = t->run_next;
        t->run_next = NULL;
        push_thread(c, t);
    }
    if(!clean)
        return;
    // Something became ready here while this CPU goes idle: schedule again
    // as soon as the interrupts are on
    if(c->current == c->idle && c->rq_len > 0 && apic_enabled())
        lapic_send_self_ipi(IRQ_IPI_RESCHED);
}

/**
 * Takes the next thread to run from c's queue (c's lock held), NULL if none.
 * Threads that ended are dropped; ones that may not run on c go to c->limbo;
 * killed programs interrupted in user mode run their exit (proc_exit_redirect)
 */
static thread_t *pick_next(cpu_t *c) {
    thread_t *w = c->woken;
    c->woken = NULL;
    for(;;) {
        thread_t *t;
        if(w && w->on_rq && w->cpu == c->id)
            t = w;          // the thread that woke up first
        else
            t = c->rq_first;
        w = NULL;
        if(t == NULL)
            return NULL;
        rq_del(c, t);
        process_t *p = thread_proc(t);
        if(t->state == PROC_STOPPED || p->state == PROC_STOPPED)
            continue;       // ended: never runs again
        if(!allowed(t, c)) {
            if(t->on_cpu < 0)
                t->on_cpu = c->id;      // this CPU holds it until it is queued elsewhere
            t->run_next = c->limbo;
            c->limbo = t;
            continue;
        }
        // Killed (or another thread runs exec) while in its program: it runs
        // its exit in the kernel instead, in its own context
        if(!proc_is_kernel(p) && thread_must_exit(t) && (((struct regs *) t->esp_kernel)->cs & 3) == 3)
            proc_exit_redirect(t);
        return t;
    }
}

/**
 * Called by the timer interrupt (and by other interrupts and sched_yield) with the
 * stack pointer of the interrupted thread. Returns the stack pointer of the thread to run
 */
uint64_t schedule(uint64_t rsp, int force) {
    cpu_t *c = this_cpu();
    int clean = c->locks_held == 0;
    // Alarms that are due first (sched_lock): the SIGALRM may wake a sleeping
    // thread, which must be in the queue before this CPU decides what to run
    // (else an idle CPU would stay idle with it queued, its timer unset)
    if(clean && c->alarm_next && clock_ns() >= c->alarm_next)
        run_alarms(c);
    uint64_t lock = rq_lock(c);
    thread_t *cur = c->current;
    process_t *cp = thread_proc(cur);
    __atomic_store_n(&c->kick_pending, 0, __ATOMIC_RELEASE);
    c->sched_now = clock_ns();
    account(c, cur, (((struct regs *) rsp)->cs & 3) == 3);
    // Sleepers whose time came wake up now (one of them may take the CPU)
    expire_sleeps(c, cur);
    if(c->need_resched) {
        c->need_resched = 0;
        force = 1;
    }
    if(sched_need_resched() && cur != c->idle)
        force = 1;
    // Check if the time slice ended (the idle thread and a sleeping one give the CPU away
    // as soon as someone else can run). No switch while preemption is off
    int expired = c->sched_now - c->slice_start >= (uint64_t) cur->time * NSEC_PER_MSEC;
    int alive = !cur->blocked && cp->state != PROC_STOPPED && cur->state != PROC_STOPPED;
    int here = allowed(cur, c);
    int stay = 0;
    if(c->preempt_count > 0 && alive) {
        stay = 1;
    } else if(cur == c->idle) {
        if(c->rq_len == 0)
            pull_work(c, 1);
        stay = c->rq_len == 0;
    } else if(!force && alive && !expired && here) {
        stay = 1;
    }
    // A busy CPU whose slice ended: is another one much busier?
    if(!stay && expired && cur != c->idle && c->sched_now - c->last_balance >= BALANCE_NS) {
        c->last_balance = c->sched_now;
        pull_work(c, 0);
    }
    // A thread that may not run here any more (affinity) moves; with hyper-
    // threading, a thread whose time slice ended on a core shared with another
    // busy thread moves to a core that has nothing to do (isr_after_switch
    // sends it there once this CPU left its stack)
    int push = 0;
    if(!stay && alive && cur != c->idle) {
        if(!here)
            push = 1;
        else if(expired && !force && sibling_busy(c) && free_core_but(c, cur))
            push = 1;
    }
    if(stay) {
        if(cur == c->idle)
            c->woken = NULL;
        program_timer(c);
        refresh_idle(c);
        rq_unlock(c, lock);
        kick_idle_for(c);
        after_schedule(c, clean);
        return rsp;
    }
    c->slice_start = c->sched_now;
    
    // Save the stack pointer and the FPU/SSE/AVX registers
    cur->esp_kernel = rsp;
    if(cur->fpu)
        fpu_save_switch(cur->fpu);
    // Still ready: back in the queue (behind the others)
    if(alive && cur != c->idle && !push)
        rq_push(c, cur);
    if(c->rq_len == 0)
        pull_work(c, 1);
    thread_t *next = pick_next(c);
    if(next == NULL)
        next = c->idle;
    
    if(next != cur) {
        c->prev = cur;      // free once this CPU leaves its stack (isr_after_switch)
        c->push_prev = push;
        c->nr_switches++;
        if(cur != c->idle) {
            if(alive)
                cur->nivcsw++;
            else
                cur->nvcsw++;
        }
    }
    next->on_cpu = c->id;
    next->last_cpu = c->id;
    c->current = next;
    if(next->fpu)
        fpu_restore(next->fpu);
    // The MSR holds the base of the thread that ran (arch_prctl writes both)
    if(next->fs_base != cur->fs_base)
        msr_write(MSR_FS_BASE, next->fs_base);
    set_rsp0(next->stack_kernel_limit);
    page_dir_t *pd = proc_pdir(thread_proc(next));
    if(pd != get_page_directory())
        change_page_directory(pd);
    program_timer(c);
    refresh_idle(c);
    rq_unlock(c, lock);
    after_schedule(c, clean);
    
    return next->esp_kernel;
}

/**
 * kernel/arch/x86_64/isr.asm, after the switch to the stack of the next thread: the previous one
 * may run on another CPU now. Once on_cpu = -1 is written, a thread that ended
 * may be freed by another CPU: everything needed is read before
 */
void isr_after_switch() {
    cpu_t *c = this_cpu();
    thread_t *t = c->prev;
    if(t == NULL)
        return;
    c->prev = NULL;
    int push = c->push_prev;
    c->push_prev = 0;
    process_t *p = thread_proc(t);
    int dead = t->state == PROC_STOPPED || p->state == PROC_STOPPED || p->idle;
    if(push && !dead) {
        push_thread(c, t);
        return;
    }
    smp_mb();
    t->on_cpu = -1;
    if(dead)
        return;
    // Threads wait in this queue (maybe the one just left) while a CPU idles
    kick_idle_for(c);
}

/* ------------------------------------------------------------------------- */
/* Processes and threads in and out                                          */
/* ------------------------------------------------------------------------- */

// A new thread (not idle): into the queue of the CPU select_cpu chooses
static void enqueue_new(thread_t *t) {
    cpu_t *home = get_cpu(t->last_cpu);
    cpu_t *d = select_cpu(t, home);
    uint64_t f = rq_lock(d);
    t->cpu = d->id;
    rq_push(d, t);
    queued(d, t);
    rq_unlock(d, f);
}

void sched_add_proc(process_t *proc) {
    uint64_t f = spin_lock_irqsave(&sched_lock);
    // (the maker's reference is the list's now: dropped by remove_proc)
    proc->state = PROC_ACTIVE;
    n_proc++;
    proc->prec = proc_list;
    proc->next = proc_list->next;
    proc->next->prec = proc;
    proc_list->next = proc;
    thread_t *t = proc->thread_list;
    for(int i = 0; t && i < proc->threads; i++, t = t->next) {
        t->state = PROC_ACTIVE;
        pid_hash_add_thread(t);
        __atomic_add_fetch(&n_threads, 1, __ATOMIC_RELAXED);
        if(proc->idle)
            t->cpu = t->on_cpu;     // its CPU's idle thread: never queued
        else
            enqueue_new(t);         // a new thread: an idle CPU starts it
    }
    spin_unlock_irqrestore(&sched_lock, f);
}

/**
 * A new thread of a running process: into its thread list after the main thread,
 * the id table and a run queue. 0 (not added): the process hasn't started, ends
 * or runs exec, which waits for its threads
 */
int sched_add_thread(thread_t *t) {
    uint64_t f = spin_lock_irqsave(&sched_lock);
    process_t *p = thread_proc(t);
    if(p->state != PROC_ACTIVE || p->killed || p->ending || p->exec_thread) {
        spin_unlock_irqrestore(&sched_lock, f);
        return 0;
    }
    p->live_threads++;
    t->state = PROC_ACTIVE;
    thread_t *m = p->thread_list;
    t->prec = m;
    t->next = m->next;
    m->next->prec = t;
    m->next = t;
    p->threads++;
    pid_hash_add_thread(t);
    __atomic_add_fetch(&n_threads, 1, __ATOMIC_RELAXED);
    enqueue_new(t);
    spin_unlock_irqrestore(&sched_lock, f);
    return 1;
}

/**
 * t leaves the scheduler (its process or itself ended, no CPU runs it;
 * sched_lock held): out of its wait queue, timed list, run queue
 */
static void detach_thread(thread_t *t) {
    waitq_detach(t);
    uint64_t f;
    cpu_t *c = task_rq_lock(t, &f);
    t->blocked = 0;
    if(t->on_timed)
        tm_del(c, t);
    if(t->on_rq)
        rq_del(c, t);
    rq_unlock(c, f);
    for(int k = 0; k < cpu_count(); k++) {
        cpu_t *o = get_cpu(k);
        if(o->woken != t)
            continue;
        f = rq_lock(o);
        if(o->woken == t)
            o->woken = NULL;
        rq_unlock(o, f);
    }
    pid_hash_del_thread(t);
    __atomic_sub_fetch(&n_threads, 1, __ATOMIC_RELAXED);
}

/**
 * A thread that ended (state PROC_STOPPED, on_cpu < 0), not the main one: out
 * of the scheduler and of its process. The caller frees it
 */
void sched_remove_thread(thread_t *t) {
    uint64_t f = spin_lock_irqsave(&sched_lock);
    process_t *p = thread_proc(t);
    detach_thread(t);
    t->prec->next = t->next;
    t->next->prec = t->prec;
    t->next = t->prec = t;
    p->threads--;
    spin_unlock_irqrestore(&sched_lock, f);
}

/**
 * exec called by a thread that isn't the main one (the others ended): t takes
 * the place and the id of the main thread, so the pid stays. sched_lock held
 */
void sched_take_main(thread_t *t) {
    process_t *p = thread_proc(t);
    thread_t *m = p->thread_list;
    ASSERT(spin_held(&sched_lock));
    if(m == t)
        return;
    pid_hash_del_thread(m);
    pid_hash_del_thread(t);
    pid_t id = m->pid;
    m->pid = t->pid;
    t->pid = id;
    pid_hash_add_thread(t);
    pid_hash_add_thread(m);
    task_thread_renamed(t);
    task_thread_renamed(m);
    m->main = 0;
    t->main = 1;
    p->thread_list = t;
}

/**
 * Takes a process out of the list (it ended: no CPU runs it)
 */
void sched_remove_proc(int id) {
    uint64_t f = spin_lock_irqsave(&sched_lock);
    process_t *app = get_proc_by_id(id);
    if(app != NULL) {
        thread_t *t = app->thread_list;
        for(int i = 0; t && i < app->threads; i++, t = t->next)
            detach_thread(t);
        app->prec->next = app->next;
        app->next->prec = app->prec;
        n_proc--;
        if(proc_list == app)
            proc_list = app->next;
    }
    spin_unlock_irqrestore(&sched_lock, f);
}

/* ------------------------------------------------------------------------- */
/* Affinity                                                                  */
/* ------------------------------------------------------------------------- */

size_t sched_affinity_size(void) {
    return (size_t) cpu_mask_words() * sizeof(unsigned long);
}

void sched_copy_affinity(thread_t *dst, thread_t *src) {
    uint64_t flags = sched_lock_irqsave();
    dst->affinity = src->affinity;
    sched_unlock_irqrestore(flags);
}

int sched_setaffinity(int tid, const cpu_set_t *mask) {
    if(tid < 0)
        return -ESRCH;
    int words = cpu_mask_words(), usable = 0;
    for(int word = 0; word < words; word++)
        usable |= (mask->bits[word] & cpu_mask_word(&sched_cpus, word)) != 0;
    if(!usable)
        return -EINVAL;
    uint64_t f = sched_lock_irqsave();
    thread_t *t = tid ? tid_lookup(tid) : get_cur_thread();
    if(t == NULL || thread_proc(t)->state == PROC_STOPPED) {
        sched_unlock_irqrestore(f);
        return -ESRCH;
    }
    if(thread_proc(t)->idle) {
        sched_unlock_irqrestore(f);
        return -EINVAL;
    }
    if(!subject_controls(thread_proc(t))) {
        sched_unlock_irqrestore(f);
        return -EPERM;
    }

    uint64_t rq_flags;
    cpu_t *c = task_rq_lock(t, &rq_flags);
    for(int word = 0; word < words; word++)
        __atomic_store_n(&t->affinity.bits[word], mask->bits[word], __ATOMIC_RELAXED);
    smp_mb();
    int self = t == get_cur_thread();
    if(!self && !allowed(t, c)) {
        if(c->current == t) {
            c->need_resched = 1;
            if(c != this_cpu_raw())
                sched_kick(c->id);
        } else if(t->on_rq) {
            kick(c);
        }
    }
    rq_unlock(c, rq_flags);
    sched_unlock_irqrestore(f);
    if(self && !allowed(t, get_cpu(this_cpu_read(id))))
        sched_yield();
    return 0;
}

int sched_getaffinity(int tid, cpu_set_t *mask) {
    if(tid < 0)
        return -ESRCH;
    uint64_t f = sched_lock_irqsave();
    thread_t *t = tid ? tid_lookup(tid) : get_cur_thread();
    if(t == NULL) {
        sched_unlock_irqrestore(f);
        return -ESRCH;
    }
    int words = cpu_mask_words();
    CPU_ZERO(mask);
    for(int word = 0; word < words; word++)
        mask->bits[word] = affinity_word(t, word) & cpu_mask_word(&sched_cpus, word);
    sched_unlock_irqrestore(f);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Start, information                                                        */
/* ------------------------------------------------------------------------- */

/**
 * Creates the console process and starts multitasking (never returns)
 */
void sched_init() {
    set_cpu_bit(&sched_cpus, 0, 1);
    for(int i = 0; i < cpu_count(); i++)
        spinlock_init(&get_cpu(i)->rq_lock, "run queue");
    process_t *proc = (process_t *) kmalloc(sizeof(process_t));
    thread_t *main_thread = create_thread();
    if(proc == NULL || main_thread == NULL) {
        panic("sched_init: out of memory");
    }
    proc_init_struct(proc);
    strcpy(proc->name, "init");
    proc->thread_list = main_thread;
    proc->threads = 1;
    main_thread->pid = 1;
    main_thread->main = 1;
    main_thread->state = PROC_ACTIVE;
    main_thread->parent = (void *) proc;
    main_thread->eip = (uintptr_t) &main_proc;
    main_thread->esp = main_thread->stack_kernel_limit - 8;
    main_thread->esp_kernel = build_thread_frame(main_thread, main_thread->eip, main_thread->esp, 0, 0, 0);
    
    proc->next = proc;
    proc->prec = proc;
    proc->state = PROC_ACTIVE;
    cpu_t *c = this_cpu();
    main_thread->on_cpu = c->id;
    main_thread->last_cpu = c->id;
    main_thread->cpu = c->id;
    proc_list = proc;
    pid_hash_add_thread(main_thread);
    n_threads = 1;
    c->current = main_thread;
    
    disable_int();
    c->slice_start = clock_ns();
    c->last_account = c->slice_start;
    sched_state(1);
    change_page_directory(proc_pdir(proc));
    set_rsp0(main_thread->stack_kernel_limit);
    
    // Jump into the console thread
    isr_enter_frame(main_thread->esp_kernel);
}

int get_nproc() {
    return n_proc;
}

int get_nthreads() {
    return n_threads;
}

// The numbers other CPUs change are read without locks: a snapshot that is good enough
void sched_cpus_list(info_buf_t *b) {
    uint64_t f = spin_lock_irqsave(&sched_lock);    // the processes stay
    uint64_t now = clock_ns();
    for(int i = 0; i < cpu_count(); i++) {
        cpu_t *c = get_cpu(i);
        mx_cpu_record_t *r = info_next(b);
        if(r == NULL)
            continue;
        r->id = (uint32_t) c->id;
        r->flags = (c->online ? MX_CPU_ONLINE : 0) | (c->online && c->sched_ready ? MX_CPU_SCHEDULING : 0);
        r->apic_id = c->apic_id;
        r->x2apic_id = c->x2apic_id;
        r->package_id = c->package_id;
        r->core_id = c->core_id;
        r->smt_id = c->smt_id;
        r->smt_threads = c->smt_threads ? (uint32_t) c->smt_threads : 1;
        thread_t *cur = c->current;
        if(cur && cur != c->idle)
            strncpy(r->running, thread_proc(cur)->name, sizeof(r->running) - 1);
        r->queued = (uint32_t) c->rq_len;
        r->load = (uint32_t) cpu_load(c);
        r->switches = c->nr_switches;
        r->wakeups = c->nr_wakeups;
        r->pulled = c->nr_pulled;
        r->pushed = c->nr_pushed;
        r->idle_ms = c->idle_ns / NSEC_PER_MSEC;
        r->interrupts = c->irqs;
        r->timer_interrupts = c->timer_irqs;
        uint64_t next = c->next_event;
        r->next_event_us = next > now ? (next - now) / 1000 : 0;
        r->preempt_count = c->preempt_count;
        r->locks_held = c->locks_held;
        r->tsc_sync = (uint32_t) c->tsc_sync;
        r->tsc_adjusted = c->tsc_adjusted;
        r->tsc_skew = c->tsc_skew;
        r->tsc_round_trip = c->tsc_rtt;
    }
    spin_unlock_irqrestore(&sched_lock, f);
}
