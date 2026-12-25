/*
 * Signals (kernel/include/shared/signal.h, include/proc/signal.h)
 *
 * Every process has a handler for each signal (SIG_DFL, SIG_IGN or an address in
 * the program) and a mask of signals sent to it; every thread has its own mask of
 * blocked signals and of signals sent to it alone (POSIX). A waiting signal is
 * handled by a thread that doesn't block it when it goes back to user mode (end
 * of a system call or of an interrupt):
 *   - default action: the process ends (killed, exit code EXIT_SIGNALED(sig))
 *   - handler: a frame with the registers (and the FPU/SSE state) is written on
 *     the user stack, below the red zone: the Linux x86_64 rt_sigframe (return
 *     address, ucontext_t, siginfo_t; kernel/include/shared/signal.h), so an SA_SIGINFO
 *     handler gets siginfo and ucontext like on Linux. The program continues in
 *     the handler with the signal (unless SA_NODEFER) and sa_mask blocked; the
 *     handler returns to the restorer of the C library, which calls
 *     rt_sigreturn: the registers and the mask come back from the ucontext
 */

#include <proc/signal.h>
#include <proc/sched.h>
#include <proc/init.h>
#include <proc/mutex.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/fpu.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <drivers/pit.h>
#include <arch/x86_64/percpu.h>
#include <shared/errno.h>
#include <proc/waitq.h>
#include <arch/x86_64/clock.h>
#include <proc/subject.h>

#define RED_ZONE        128
#define UNCATCHABLE     ksig(SIGKILL)

// Saved on the user stack by a signal (Linux struct rt_sigframe); the handler
// starts with rsp at "ret". The FPU/SSE state is above it (uc_mcontext.fpstate)
typedef struct {
    uint64_t ret;           // return address of the handler: the restorer
    ucontext_t uc;
    siginfo_t info;
} sigframe_t;

_Static_assert(sizeof(struct sigcontext) == 256, "Linux struct sigcontext");
_Static_assert(sizeof(ucontext_t) == 304, "Linux ucontext (8 byte sigmask)");
_Static_assert(sizeof(siginfo_t) == 128, "Linux siginfo_t");

static int default_ignored(int sig) {
    return sig == SIGCHLD || sig == SIGWINCH;
}

static int is_user(process_t *p) {
    return p && !proc_is_kernel(p) && p->state != PROC_STOPPED;
}

// Waiting for thread t: sent to it or to its process, and not blocked by it
static uint64_t waiting_for(thread_t *t) {
    process_t *p = thread_proc(t);
    return (p->sig_pending | t->sig_pending) & (~t->sig_mask | t->sig_wait);
}

int thread_sig_waiting(thread_t *t) {
    return waiting_for(t) != 0;
}

// t must leave user mode for good: its process ends, or another thread runs exec
int thread_must_exit(thread_t *t) {
    process_t *p = thread_proc(t);
    return p->killed || (p->exec_thread && p->exec_thread != t);
}

int thread_interrupted(thread_t *t) {
    return t && (thread_must_exit(t) || thread_sig_waiting(t));
}

int proc_interrupted(process_t *p) {
    if(p == NULL)
        return 0;
    if(p->killed)
        return 1;
    thread_t *t = (p == get_cur_proc()) ? get_cur_thread() : p->thread_list;
    return t && thread_sig_waiting(t);
}

// Every thread of p blocks sig (POSIX: then it stays pending for the process)
static int blocked_by_all(process_t *p, int sig) {
    thread_t *t = p->thread_list;
    for(int i = 0; t && i < p->threads; i++, t = t->next)
        if(t->state != PROC_STOPPED && !(t->sig_mask & ksig(sig)))
            return 0;
    return t != NULL;
}

/**
 * The threads of p that a signal or a kill concerns stop waiting now, and the
 * CPUs that run them schedule (a thread in user mode reaches its safe point
 * there). sched_lock held. only: one thread, NULL: all of them
 */
static void wake_threads(process_t *p, thread_t *only) {
    thread_t *t = p->thread_list;
    for(int i = 0; t && i < p->threads; i++, t = t->next) {
        if((only && t != only) || t->state == PROC_STOPPED)
            continue;
        if(t->blocked && thread_interrupted(t))
            sched_unblock(t);
        else if(t->on_cpu >= 0 && t != get_cur_thread())
            sched_kick(t->on_cpu);
    }
}

void proc_wake_threads(process_t *p) {
    uint64_t f = sched_lock_irqsave();
    wake_threads(p, NULL);
    sched_unlock_irqrestore(f);
}

static void terminate(process_t *p, int sig) {
    if(!p->killed) {
        p->kill_sig = sig;
        p->killed = 1;
        wake_threads(p, NULL);      // all of them stop (proc_exit_redirect)
    }
}

int proc_signal(process_t *p, int sig) {
    if(!is_user(p) || sig < 0 || sig >= KSIG_NSIG)
        return 0;
    if(sig == 0)
        return 1;       // only checks that the process exists
    uint64_t flags = sched_lock_irqsave();
    if(p->thread_list->pid == INIT_PID &&
       (sig == SIGKILL || p->sig_handler[sig] == (uint64_t) SIG_DFL)) {
        // Like Linux: init gets only the signals it catches (or blocks), a
        // signal can't end it (SIGKILL included). Its own faults still do
    } else if(sig == SIGKILL) {
        terminate(p, SIGKILL);
    } else {
        uint64_t h = p->sig_handler[sig];
        if(h == (uint64_t) SIG_IGN || (h == (uint64_t) SIG_DFL && default_ignored(sig))) {
            // Ignored: nothing happens
        } else if(h == (uint64_t) SIG_DFL && !blocked_by_all(p, sig)) {
            terminate(p, sig);      // default action: stop at the next safe point
        } else {
            p->sig_pending |= ksig(sig);
        }
    }
    sched_signal_wake(p);       // a sleeping thread that takes it (or all, if killed) wakes up
    sched_unlock_irqrestore(flags);
    return 1;
}

/**
 * tgkill / tkill: sig to thread tid (of process tgid if tgid > 0). The default
 * action of a deadly signal still ends the whole process. 0 or -errno
 */
int thread_signal_tid(int tgid, int tid, int sig) {
    if(sig < 0 || sig >= KSIG_NSIG)
        return -EINVAL;
    uint64_t flags = sched_lock_irqsave();
    thread_t *t = sched_find_thread(tid);
    process_t *p = t ? thread_proc(t) : NULL;
    int r = 0;
    if(t == NULL || t->state == PROC_STOPPED || !is_user(p) || (tgid > 0 && p->thread_list->pid != tgid)) {
        r = -ESRCH;
    } else if(!subject_controls(p)) {
        r = -EPERM;
    } else if(sig == 0) {
        // Only checks that the thread exists
    } else if(p->thread_list->pid == INIT_PID &&
              (sig == SIGKILL || p->sig_handler[sig] == (uint64_t) SIG_DFL)) {
        // init gets only the signals it catches
    } else if(sig == SIGKILL) {
        terminate(p, SIGKILL);
    } else {
        uint64_t h = p->sig_handler[sig];
        if(h == (uint64_t) SIG_IGN || (h == (uint64_t) SIG_DFL && default_ignored(sig))) {
            // Ignored
        } else if(h == (uint64_t) SIG_DFL && !(t->sig_mask & ksig(sig))) {
            terminate(p, sig);
        } else {
            __atomic_fetch_or(&t->sig_pending, ksig(sig), __ATOMIC_SEQ_CST);
            wake_threads(p, t);
        }
    }
    sched_unlock_irqrestore(flags);
    return r;
}

// To the group pgid; caller: only to the processes its subject controls.
// Returns how many got it, *found: how many there are
static int signal_group(int pgid, int sig, int caller, int *found) {
    int pids[64], n = 0, sent = 0;
    uint64_t flags = sched_lock_irqsave();
    process_t *p = get_cur_proc();
    int count = get_nproc();
    for(int i = 0; i < count && n < 64; i++, p = p->next)
        if(p->pgid == pgid && is_user(p) && p->thread_list)
            pids[n++] = p->thread_list->pid;
    sched_unlock_irqrestore(flags);
    for(int i = 0; i < n; i++) {
        process_t *q = proc_get(pids[i]);
        if(q && (!caller || subject_controls(q)))
            sent += proc_signal(q, sig);
        proc_put(q);
    }
    *found = n;
    return sent;
}

int proc_signal_pid(int pid, int sig) {
    int found;
    if(pid <= 0)
        return pid ? signal_group(-pid, sig, 0, &found) : 0;
    process_t *p = proc_get(pid);
    int r = proc_signal(p, sig);
    proc_put(p);
    return r;
}

int proc_signal_group(int pid, int sig) {
    int found = 0;
    if(pid && signal_group(-pid, sig, 1, &found) > 0)
        return 0;
    return found ? -EPERM : -ESRCH;
}

/**
 * Writes the frame and enters the handler. 0 if the stack can't take the frame
 */
// The thread runs on its alternate signal stack now
static int on_alt_stack(thread_t *t, uint64_t rsp) {
    return t->alt_size && rsp > t->alt_sp && rsp - t->alt_sp <= t->alt_size;
}

static int enter_handler(process_t *p, thread_t *t, struct regs *r, int sig, int code) {
    uint64_t sp = r->rsp - RED_ZONE;
    int alt = (p->sig_flags[sig] & SA_ONSTACK) && t->alt_size && !on_alt_stack(t, r->rsp);
    if(alt)
        sp = t->alt_sp + t->alt_size;
    sp = (sp - FPU_STATE_SIZE) & ~63ULL;
    uint64_t fpu = sp;
    sp = ((sp - sizeof(sigframe_t)) & ~15ULL) - 8;     // rsp % 16 == 8 at the entry, like after a call
    uint64_t top = alt ? t->alt_sp + t->alt_size : r->rsp;
    uint64_t size = top - sp;
    if(sp >= top || (alt && sp < t->alt_sp) || !vmm_user_ok(p->pdir, sp, size, 1))
        return 0;
    
    // The FPU/SSE registers of the running process are in the CPU
    // On the stack (one per CPU at a time; 32: gcc aligns it whatever the rsp)
    uint8_t state[FPU_STATE_SIZE] __attribute__((aligned(32)));
    fpu_save(state);
    memcpy((void *) fpu, state, FPU_STATE_SIZE);
    
    sigframe_t *f = (sigframe_t *) sp;
    memset(f, 0, sizeof(*f));
    f->ret = p->sig_restorer[sig];
    if(t->alt_size) {
        f->uc.uc_stack.ss_sp = (void *) t->alt_sp;
        f->uc.uc_stack.ss_size = t->alt_size;
        f->uc.uc_stack.ss_flags = on_alt_stack(t, r->rsp) ? SS_ONSTACK : 0;
    } else {
        f->uc.uc_stack.ss_flags = SS_DISABLE;
    }
    // After rt_sigsuspend the handler returns to the mask from before the call
    uint64_t old_mask = t->sig_restore_mask ? t->sig_saved_mask : t->sig_mask;
    t->sig_restore_mask = 0;
    struct sigcontext *m = &f->uc.uc_mcontext;
    m->r8 = r->r8;   m->r9 = r->r9;   m->r10 = r->r10; m->r11 = r->r11;
    m->r12 = r->r12; m->r13 = r->r13; m->r14 = r->r14; m->r15 = r->r15;
    m->rdi = r->rdi; m->rsi = r->rsi; m->rbp = r->rbp; m->rbx = r->rbx;
    m->rdx = r->rdx; m->rax = r->rax; m->rcx = r->rcx; m->rsp = r->rsp;
    m->rip = r->rip; m->eflags = r->rflags;
    m->cs = (uint16_t) r->cs;
    m->ss = (uint16_t) r->ss;
    m->trapno = r->int_no < 32 ? r->int_no : 0;
    m->err = r->int_no < 32 ? r->error : 0;
    m->oldmask = old_mask;
    m->fpstate = (void *) fpu;
    f->uc.uc_sigmask = old_mask;
    f->info.si_signo = sig;
    f->info.si_code = code;
    
    uint32_t flags = p->sig_flags[sig];
    t->sig_mask |= p->sig_act_mask[sig] | ((flags & SA_NODEFER) ? 0 : ksig(sig));
    t->sig_mask &= ~UNCATCHABLE;
    r->rip = p->sig_handler[sig];
    if(flags & SA_RESETHAND) {
        p->sig_handler[sig] = (uint64_t) SIG_DFL;
        p->sig_flags[sig] = 0;
    }
    r->rsp = sp;
    r->rdi = sig;
    r->rsi = (uint64_t) &f->info;
    r->rdx = (uint64_t) &f->uc;
    r->rax = 0;
    r->rflags &= ~((1 << 10) | (1 << 8));      // DF and TF off, like after a call
    return 1;
}

/*
 * System calls that start again after a handler with SA_RESTART (Linux
 * ERESTARTSYS): the waits for data, space or a child. Others (nanosleep, poll,
 * futex, sigsuspend...) end with EINTR like on Linux
 */
static int restart_back(struct regs *r, int restart) {
    if(restart < 0)
        return 0;
    r->rax = (uint64_t) restart;
    r->rip -= 2;            // the syscall instruction again (the arguments are kept)
    return 1;
}

void proc_deliver_signals_restart(struct regs *r, int restart) {
    process_t *p = get_cur_proc();
    thread_t *t = get_cur_thread();
    if((r->cs & 3) != 3 || !is_user(p) || p->killed)
        return;
    uint64_t w = waiting_for(t) & ~t->sig_wait;
    for(int sig = 1; w && sig < KSIG_NSIG; sig++) {
        if(!(w & ksig(sig)))
            continue;
        // This thread takes it (from its own set, or the process's)
        __atomic_fetch_and(&t->sig_pending, ~ksig(sig), __ATOMIC_SEQ_CST);
        __atomic_fetch_and(&p->sig_pending, ~ksig(sig), __ATOMIC_SEQ_CST);
        w &= ~ksig(sig);
        uint64_t h = p->sig_handler[sig];
        if(h == (uint64_t) SIG_IGN)
            continue;
        if(h == (uint64_t) SIG_DFL) {
            if(default_ignored(sig))
                continue;
            terminate(p, sig);
            return;
        }
        // The interrupted call: again after the handler (SA_RESTART), else EINTR
        if(p->sig_flags[sig] & SA_RESTART)
            restart_back(r, restart);
        if(!enter_handler(p, t, r, sig, SI_USER))
            terminate(p, SIGSEGV);  // no room on the stack for the frame
        return;     // one handler at a time (the others after sigreturn)
    }
    // No handler ran (the signal was ignored, or another thread took it): the
    // call starts again like on Linux; rt_sigsuspend's mask comes back now
    restart_back(r, restart);
    if(t->sig_restore_mask) {
        t->sig_mask = t->sig_saved_mask;
        t->sig_restore_mask = 0;
    }
}

void proc_deliver_signals(struct regs *r) {
    proc_deliver_signals_restart(r, -1);
}

// Sleeps until a signal interrupts the thread (timeout_ns 0: no limit): < 0
// interrupted, 1 timed out
static int sleep_signal(uint64_t timeout_ns) {
    uint64_t end = timeout_ns ? clock_ns() + timeout_ns : 0;
    uint64_t f = irq_save();
    int r;
    while(1) {
        uint64_t left = 0;
        if(end) {
            uint64_t now = clock_ns();
            if(now >= end) {
                r = 1;
                break;
            }
            left = end - now;
        }
        waitq_reason("signal");
        if((r = waitq_sleep_ns(NULL, left)) < 0)
            break;
    }
    irq_restore(f);
    return r;
}

int proc_sigsuspend(uint64_t mask) {
    thread_t *t = get_cur_thread();
    uint64_t f = sched_lock_irqsave();
    t->sig_saved_mask = t->sig_mask;
    t->sig_restore_mask = 1;
    t->sig_mask = mask & ~UNCATCHABLE;
    sched_unlock_irqrestore(f);
    sleep_signal(0);
    return -EINTR;
}

int proc_pause() {
    sleep_signal(0);
    return -EINTR;
}

int proc_sigtimedwait(uint64_t set, int64_t timeout_ns) {
    process_t *p = get_cur_proc();
    thread_t *t = get_cur_thread();
    set &= ~UNCATCHABLE;
    uint64_t end = timeout_ns > 0 ? clock_ns() + (uint64_t) timeout_ns : 0;
    int r;
    while(1) {
        // The lowest signal of set sent to this thread or its process
        uint64_t f = sched_lock_irqsave();
        uint64_t got = (t->sig_pending | p->sig_pending) & set;
        if(got) {
            int sig = __builtin_ctzll(got) + 1;
            if(t->sig_pending & ksig(sig))
                __atomic_fetch_and(&t->sig_pending, ~ksig(sig), __ATOMIC_SEQ_CST);
            else
                __atomic_fetch_and(&p->sig_pending, ~ksig(sig), __ATOMIC_SEQ_CST);
            t->sig_wait = 0;
            sched_unlock_irqrestore(f);
            return sig;
        }
        t->sig_wait = set;      // their arrival wakes the thread (waiting_for)
        sched_unlock_irqrestore(f);
        if(thread_must_exit(t) || (waiting_for(t) & ~set)) {
            r = -EINTR;         // another signal, handled when the call returns
            break;
        }
        uint64_t left = 0;
        if(timeout_ns < 0) {
            r = -EAGAIN;
            break;
        }
        if(end) {
            uint64_t now = clock_ns();
            if(now >= end) {
                r = -EAGAIN;
                break;
            }
            left = end - now;
        }
        f = irq_save();
        waitq_reason("signal");
        waitq_sleep_ns(NULL, left);
        irq_restore(f);
    }
    t->sig_wait = 0;
    return r;
}

uint64_t proc_sigpending() {
    process_t *p = get_cur_proc();
    thread_t *t = get_cur_thread();
    return (p->sig_pending | t->sig_pending) & t->sig_mask;
}

int proc_sigaltstack(uint64_t ss, uint64_t old, uint64_t user_rsp) {
    process_t *p = get_cur_proc();
    thread_t *t = get_cur_thread();
    stack_t n;
    if(ss) {
        if(!vmm_user_ok(p->pdir, ss, sizeof(stack_t), 0))
            return -EFAULT;
        memcpy(&n, (void *) ss, sizeof(n));
    }
    if(old && !vmm_user_ok(p->pdir, old, sizeof(stack_t), 1))
        return -EFAULT;
    int on = on_alt_stack(t, user_rsp);
    stack_t o;
    o.ss_sp = (void *) t->alt_sp;
    o.ss_size = t->alt_size;
    o.ss_flags = t->alt_size ? (on ? SS_ONSTACK : 0) : SS_DISABLE;
    if(ss) {
        if(on)
            return -EPERM;      // can't change the stack the handler runs on
        if(n.ss_flags & ~SS_DISABLE)
            return -EINVAL;
        if(n.ss_flags & SS_DISABLE) {
            t->alt_sp = t->alt_size = 0;
        } else {
            uint64_t sp = (uint64_t) n.ss_sp;
            if(n.ss_size < MINSIGSTKSZ)
                return -ENOMEM;
            if(sp + n.ss_size < sp || sp + n.ss_size > USER_SPACE_END)
                return -EINVAL;
            t->alt_sp = sp;
            t->alt_size = n.ss_size;
        }
    }
    if(old)
        memcpy((void *) old, &o, sizeof(o));
    return 0;
}

void proc_sigreturn(struct regs *r) {
    process_t *p = get_cur_proc();
    if(!is_user(p))
        return;
    // The handler's ret popped the restorer address: the frame is 8 bytes below
    // (Linux: the ucontext is at rsp + 0, after ret)
    uint64_t sp = r->rsp - 8;
    sigframe_t f;
    if(!vmm_user_ok(p->pdir, sp, sizeof(sigframe_t), 0)) {
        terminate(p, SIGSEGV);
        return;
    }
    memcpy(&f, (void *) sp, sizeof(f));
    struct sigcontext *m = &f.uc.uc_mcontext;
    uint64_t fpu = (uint64_t) m->fpstate;
    if(m->rip >= USER_SPACE_END || m->rsp >= USER_SPACE_END ||
       (fpu && ((fpu & 15) || !vmm_user_ok(p->pdir, fpu, FPU_STATE_SIZE, 0)))) {
        terminate(p, SIGSEGV);
        return;
    }
    if(fpu) {
        // On the stack (one per CPU at a time; 32: gcc aligns it whatever the rsp)
        uint8_t state[FPU_STATE_SIZE] __attribute__((aligned(32)));
        memcpy(state, (void *) fpu, FPU_STATE_SIZE);
        *(uint32_t *) (state + 24) &= 0xFFBF;       // MXCSR: only valid bits (no DAZ)
        *(uint32_t *) (state + 28) = 0;             // MXCSR mask (ignored by fxrstor)
        fpu_restore(state);
    }
    
    // The program can change the frame: only the flags it may set, its own segments
    uint64_t flags = (r->rflags & ~0xCD5ULL) | (m->eflags & 0xCD5ULL);
    r->r8 = m->r8;   r->r9 = m->r9;   r->r10 = m->r10; r->r11 = m->r11;
    r->r12 = m->r12; r->r13 = m->r13; r->r14 = m->r14; r->r15 = m->r15;
    r->rdi = m->rdi; r->rsi = m->rsi; r->rbp = m->rbp; r->rbx = m->rbx;
    r->rdx = m->rdx; r->rax = m->rax; r->rcx = m->rcx; r->rsp = m->rsp;
    r->rip = m->rip;
    r->rflags = flags | (1 << 9);
    r->cs = GDT_USER_CODE | 3;
    r->ss = GDT_USER_DATA | 3;
    get_cur_thread()->sig_mask = f.uc.uc_sigmask & ~UNCATCHABLE;
}

int proc_fault_signal(struct regs *r, int sig) {
    process_t *p = get_cur_proc();
    if((r->cs & 3) != 3 || !is_user(p) || p->killed)
        return 0;
    uint64_t h = p->sig_handler[sig];
    // Not caught, or caught but blocked (a fault in its own handler): the program ends
    thread_t *t = get_cur_thread();
    if(h == (uint64_t) SIG_DFL || h == (uint64_t) SIG_IGN || (t->sig_mask & ksig(sig))) {
        terminate(p, sig);
        return 0;
    }
    if(!enter_handler(p, t, r, sig, SI_KERNEL)) {
        terminate(p, sig);
        return 0;
    }
    return 1;
}

void proc_check_alarm(process_t *p, uint64_t now) {
    if(p->alarm_at && now >= p->alarm_at) {
        if(p->alarm_interval) {
            p->alarm_at += p->alarm_interval;
            if(p->alarm_at <= now)      // late (the timer was off): from now on
                p->alarm_at = now + p->alarm_interval;
        } else {
            p->alarm_at = 0;
        }
        proc_signal(p, SIGALRM);
    }
}
