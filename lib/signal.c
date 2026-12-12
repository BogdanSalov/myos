/*
 * Signals for the programs (include/lib/signal.h)
 */

#include <lib/signal.h>
#include <lib/system_calls.h>
#include <lib/unistd.h>
#include <lib/errno.h>
#include <lib/time.h>

// The handlers return here: rt_sigreturn puts back the registers saved by the kernel
void __myos_sigreturn();
asm(".section .text\n"
    ".global __myos_sigreturn\n"
    "__myos_sigreturn:\n"
    "    movq $" "15" ", %rax\n"        // SYS_RT_SIGRETURN
    "    syscall\n"
    "    ud2\n");

_Static_assert(SYS_RT_SIGRETURN == 15, "the restorer uses the number 15");

// Our sigset_t: bit sig; the kernel's: bit sig - 1
int sigaction(int sig, const struct sigaction *act, struct sigaction *old) {
    struct k_sigaction k, ko;
    if(act) {
        k.handler = (void *) act->sa_handler;
        k.flags = (unsigned long) (unsigned int) act->sa_flags | SA_RESTORER;
        k.restorer = __myos_sigreturn;
        k.mask = act->sa_mask >> 1;
    }
    if(syscall(SYS_RT_SIGACTION, sig, act ? (long) &k : 0, old ? (long) &ko : 0, 8, 0) < 0)
        return -1;
    if(old) {
        old->sa_handler = (sighandler_t) ko.handler;
        old->sa_flags = (int) ko.flags;
        old->sa_restorer = ko.restorer;
        old->sa_mask = (sigset_t) (ko.mask << 1);
    }
    return 0;
}

sighandler_t signal(int sig, sighandler_t handler) {
    struct sigaction sa, old;
    sa.sa_handler = handler;
    sa.sa_mask = 0;
    // No SA_RESTART: a wait cut by the signal ends with EINTR (what the programs
    // of MyOS expect: they check their flags after it). sigaction gives SA_RESTART
    sa.sa_flags = 0;
    if(sigaction(sig, &sa, &old) < 0)
        return SIG_ERR;
    return old.sa_handler;
}

int sigemptyset(sigset_t *set) {
    *set = 0;
    return 0;
}

int sigfillset(sigset_t *set) {
    *set = ~1u;
    return 0;
}

int sigaddset(sigset_t *set, int sig) {
    if(sig <= 0 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    *set |= sigmask(sig);
    return 0;
}

int sigdelset(sigset_t *set, int sig) {
    if(sig <= 0 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    *set &= ~sigmask(sig);
    return 0;
}

int sigismember(const sigset_t *set, int sig) {
    if(sig <= 0 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    return (*set & sigmask(sig)) != 0;
}

int kill(int pid, int sig) {
    return (int) syscall(SYS_KILL, pid, sig, 0, 0, 0);
}

int raise(int sig) {
    return kill(getpid(), sig);
}

int sigprocmask(int how, const sigset_t *set, sigset_t *old) {
    unsigned long kset = set ? (unsigned long) (*set >> 1) : 0, kold = 0;
    if(syscall(SYS_RT_SIGPROCMASK, how, set ? (long) &kset : 0, (long) &kold, 8, 0) < 0)
        return -1;
    if(old)
        *old = (sigset_t) (kold << 1);
    return 0;
}

// SIGALRM after ms (setitimer ITIMER_REAL, the timer of alarm): ms left of the old one
unsigned long alarm_ms(unsigned long ms) {
    struct itimerval v = { { 0, 0 }, { (time_t) (ms / 1000), (long) (ms % 1000) * 1000 } }, old;
    if(setitimer(ITIMER_REAL, &v, &old) < 0)
        return 0;
    return (unsigned long) old.it_value.tv_sec * 1000 + ((unsigned long) old.it_value.tv_usec + 999) / 1000;
}

unsigned int alarm(unsigned int seconds) {
    return (unsigned int) syscall(SYS_ALARM, seconds, 0, 0, 0, 0);
}

const char *strsignal(int sig) {
    switch(sig) {
        case SIGHUP:  return "Hangup";
        case SIGINT:  return "Interrupt";
        case SIGQUIT: return "Quit";
        case SIGILL:  return "Illegal instruction";
        case SIGTRAP: return "Trace/breakpoint trap";
        case SIGABRT: return "Aborted";
        case SIGBUS:  return "Bus error";
        case SIGFPE:  return "Floating point exception";
        case SIGKILL: return "Killed";
        case SIGUSR1: return "User signal 1";
        case SIGSEGV: return "Segmentation fault";
        case SIGUSR2: return "User signal 2";
        case SIGPIPE: return "Broken pipe";
        case SIGALRM: return "Alarm clock";
        case SIGTERM: return "Terminated";
        case SIGCHLD: return "Child exited";
        default:      return "Unknown signal";
    }
}
