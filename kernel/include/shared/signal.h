#ifndef SIGNAL_H
#define SIGNAL_H

/*
 * Signals, shared by the kernel (kernel/proc/signal.c) and the C library (lib/signal.c).
 *
 * A signal is sent with kill(pid, sig) (pid < 0: the process group -pid), by
 * Ctrl+C (SIGINT to the foreground group), by the kernel (SIGSEGV, SIGFPE,
 * SIGILL for a program error, SIGPIPE when nobody reads a pipe, SIGALRM after
 * alarm(), SIGCHLD when a child ends). A program can catch it with signal(), or
 * ignore it; otherwise it ends the program (SIGCHLD is ignored).
 * SIGKILL can't be caught, ignored or blocked.
 * A system call that waits returns EINTR when a caught signal arrives.
 */
#define SIGHUP      1
#define SIGINT      2
#define SIGQUIT     3
#define SIGILL      4
#define SIGTRAP     5
#define SIGABRT     6
#define SIGBUS      7
#define SIGFPE      8
#define SIGKILL     9
#define SIGUSR1     10
#define SIGSEGV     11
#define SIGUSR2     12
#define SIGPIPE     13
#define SIGALRM     14
#define SIGTERM     15
#define SIGCHLD     17
#define SIGWINCH    28      // the terminal changed its size (ignored by default)
#define NSIG        32

#define SIG_DFL     ((sighandler_t) 0)
#define SIG_IGN     ((sighandler_t) 1)
#define SIG_ERR     ((sighandler_t) -1)

// sigprocmask
#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

typedef void (*sighandler_t)(int);
typedef unsigned int sigset_t;      // bit n: signal n

#define sigmask(sig)    (1u << (sig))

// sa_flags (Linux values)
#define SA_NOCLDSTOP    0x00000001  // accepted (no stopped children)
#define SA_NOCLDWAIT    0x00000002  // accepted, not acted on
#define SA_SIGINFO      0x00000004  // handler(sig, siginfo_t *, ucontext_t *)
#define SA_ONSTACK      0x08000000  // on the sigaltstack stack, if one is set
#define SA_RESTART      0x10000000  // read/write/wait4/... start again after the handler
#define SA_NODEFER      0x40000000  // the signal isn't blocked in its own handler
#define SA_RESETHAND    0x80000000  // back to SIG_DFL when the handler starts
#define SA_RESTORER     0x04000000  // sa_restorer is set (required: it calls rt_sigreturn)

/*
 * The argument of rt_sigaction (the kernel's struct, Linux x86_64): the mask is
 * 8 bytes (sigsetsize 8): signals 1..64 in the kernel (this library uses 1..31)
 */
struct k_sigaction {
    void *handler;                  // SIG_DFL, SIG_IGN or the function
    unsigned long flags;            // SA_*
    void (*restorer)(void);         // the handler returns there: calls rt_sigreturn
    unsigned long mask;             // blocked while the handler runs (bit sig - 1)
};

// si_code
#define SI_USER         0           // kill()
#define SI_KERNEL       0x80        // sent by the kernel (a program error, SIGPIPE, SIGALRM...)

// Second argument of an SA_SIGINFO handler (Linux layout, 128 bytes)
typedef struct {
    int si_signo;
    int si_errno;
    int si_code;
    int __pad0;
    union {
        struct {
            int pid;
            unsigned int uid;
            int status;
        } kill;
        void *addr;
        char __pad[112];
    } __si;
} siginfo_t;
#define si_pid      __si.kill.pid
#define si_uid      __si.kill.uid
#define si_status   __si.kill.status
#define si_addr     __si.addr

/*
 * Third argument of an SA_SIGINFO handler: the registers when the signal came
 * (the Linux x86_64 ucontext). The handler may change them: rt_sigreturn puts
 * them back (and uc_sigmask as the thread's mask)
 */
typedef struct {
    void *ss_sp;
    int ss_flags;                   // SS_DISABLE: no alternate stack
    unsigned long ss_size;
} stack_t;
#define SS_ONSTACK      1           // sigaltstack: running on it now
#define SS_DISABLE      2
#define MINSIGSTKSZ     2048
#define SIGSTKSZ        8192

struct sigcontext {
    unsigned long r8, r9, r10, r11, r12, r13, r14, r15;
    unsigned long rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
    unsigned short cs, gs, fs, ss;
    unsigned long err, trapno, oldmask, cr2;
    void *fpstate;                  // fxsave area (512 bytes, 16 byte aligned)
    unsigned long reserved1[8];
};

typedef struct ucontext {
    unsigned long uc_flags;
    struct ucontext *uc_link;
    stack_t uc_stack;
    struct sigcontext uc_mcontext;
    unsigned long uc_sigmask;       // the kernel's 8 byte set (bit sig - 1)
} ucontext_t;

#ifndef __MYOS_KERNEL__
/*
 * sigaction(): sa_handler or sa_sigaction (SA_SIGINFO), sa_mask blocked while it
 * runs (and the signal itself without SA_NODEFER), SA_RESETHAND
 */
struct sigaction {
    union {
        sighandler_t sa_handler;
        void (*sa_sigaction)(int, siginfo_t *, void *);
    };
    sigset_t sa_mask;
    int sa_flags;
    void (*sa_restorer)(void);      // set by the library
};
int sigaction(int sig, const struct sigaction *act, struct sigaction *old);
int sigemptyset(sigset_t *set);
int sigfillset(sigset_t *set);
int sigaddset(sigset_t *set, int sig);
int sigdelset(sigset_t *set, int sig);
int sigismember(const sigset_t *set, int sig);
sighandler_t signal(int sig, sighandler_t handler);    // the old handler
int raise(int sig);
int sigprocmask(int how, const sigset_t *set, sigset_t *old);
unsigned int alarm(unsigned int seconds);   // 0: cancel; returns the seconds left
unsigned long alarm_ms(unsigned long ms);
const char *strsignal(int sig);
int kill(int pid, int sig);
#endif

#endif
