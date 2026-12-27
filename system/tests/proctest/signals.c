/*
 * Signals: handlers, ignored and blocked signals, alarms, program errors. The x86_64 Linux
 * system call ABI: the syscall instruction, Linux numbers and arguments (brk, rt_sigaction with
 * siginfo/ucontext, wait4, getcwd, reboot...)
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <system_calls.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/utsname.h>
#include <sys/resource.h>
#include <sys/random.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <myos.h>
#include <libsys.h>
#include "proctest.h"

/*
 * Signals: handlers, ignored and blocked signals, alarms, program errors
 */
static volatile int got_sig = 0, got_count = 0;
static void on_signal(int sig) {
    got_sig = sig;
    got_count++;
    // The handler uses the FPU/SSE registers too: the program's must come back
    volatile double x = (double) sig * 3.5;
    (void) x;
    if(__builtin_cpu_supports("avx2"))
        asm volatile("vpxor %%ymm6, %%ymm6, %%ymm6" : : : "xmm6");
    else
        asm volatile("xorpd %%xmm6, %%xmm6" : : : "xmm6");
}

// xmm6 holds a value while the signal comes (kill as a direct system call):
// the handler clears xmm6, rt_sigreturn must put it back
static int xmm_across_signal(void) {
    double v = 6.25, out;
    long ret;
    register long a1 asm("rdi") = getpid();
    register long a2 asm("rsi") = SIGUSR1;
    asm volatile("movsd %[v], %%xmm6\n\t"
                 "syscall\n\t"
                 "movsd %%xmm6, %[out]"
                 : [out] "=x" (out), "=a" (ret), "+r" (a1), "+r" (a2)
                 : [v] "x" (v), "a" ((long) SYS_KILL)
                 : "xmm6", "rcx", "r11", "rdx", "r10", "r8", "memory");
    return ret == 0 && out == 6.25;
}

// What the kernel must not load as it is: the CPU faults on these bits
static void break_fpu_frame(int sig, siginfo_t *info, void *context) {
    (void) sig;
    (void) info;
    uint8_t *state = (uint8_t *) ((ucontext_t *) context)->uc_mcontext.fpregs;
    memset(state + 24, 0xFF, 8);        // MXCSR and its mask
    memset(state + 512, 0xFF, 64);      // the XSAVE header
    got_count++;
}

static void test_avx_signals(void) {
    long ret;
    got_count = 0;
    check("AVX registers kept across a handler",
          ymm_across_syscall(SYS_KILL, getpid(), SIGUSR1, &ret) && ret == 0 && got_count == 1);

    struct sigaction sa, old;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = break_fpu_frame;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, &old);
    uint32_t mxcsr;
    asm volatile("stmxcsr %0" : "=m" (mxcsr));
    got_count = 0;
    int kept = ymm_across_syscall(SYS_KILL, getpid(), SIGUSR1, &ret);
    asm volatile("ldmxcsr %0" : : "m" (mxcsr));
    check("broken XSAVE header in a signal frame", kept && ret == 0 && got_count == 1);
    sigaction(SIGUSR1, &old, NULL);
}

void test_signals(void) {
    got_count = 0;
    check("signal handler", signal(SIGUSR1, on_signal) == SIG_DFL && raise(SIGUSR1) == 0 &&
          got_sig == SIGUSR1 && got_count == 1);
    got_count = 0;
    check("SSE registers kept across a handler", xmm_across_signal() && got_count == 1);
    if(__builtin_cpu_supports("avx2"))
        test_avx_signals();
    check("ignored signal", signal(SIGUSR2, SIG_IGN) == SIG_DFL && raise(SIGUSR2) == 0);
    sigset_t set = sigmask(SIGUSR1), old;
    got_count = 0;
    sigprocmask(SIG_BLOCK, &set, &old);
    raise(SIGUSR1);
    int blocked_ok = (got_count == 0);
    sigprocmask(SIG_SETMASK, &old, NULL);
    check("blocked signal waits until unblocked", blocked_ok && got_count == 1);
    check("SIGKILL can't be caught", signal(SIGKILL, on_signal) == SIG_ERR && errno == EINVAL);

    // alarm interrupts a sleep (EINTR) and runs the handler
    signal(SIGALRM, on_signal);
    got_sig = 0;
    unsigned long t0 = ticks();
    alarm_ms(100);
    msleep(3000);
    unsigned long dt = ticks() - t0;
    check("alarm interrupts a sleep", got_sig == SIGALRM && dt >= 100 && dt < 1000);

    // SIGCHLD when a child ends
    signal(SIGCHLD, on_signal);
    got_sig = 0;
    int status = 0;
    int pid = spawn(test_self, "code 3", SPAWN_BACKGROUND);
    waitpid(pid, &status, 0);
    check("SIGCHLD", got_sig == SIGCHLD && WIFEXITED(status) && WEXITSTATUS(status) == 3);
    signal(SIGCHLD, SIG_DFL);

    // Other programs: a caught SIGTERM, a caught SIGSEGV, an uncaught SIGFPE, Ctrl+C ignored
    pid = spawn(test_self, "catch", SPAWN_BACKGROUND);
    msleep(100);
    check("caught SIGTERM", pid > 0 && kill(pid, SIGTERM) == 0 && waitpid(pid, &status, 0) == pid &&
          WIFEXITED(status) && WEXITSTATUS(status) == 40 + SIGTERM);
    pid = spawn(test_self, "segv", SPAWN_BACKGROUND);
    check("caught SIGSEGV", pid > 0 && waitpid(pid, &status, 0) == pid && WEXITSTATUS(status) == 40 + SIGSEGV);
    pid = spawn(test_self, "fpe", SPAWN_BACKGROUND);
    check("division by zero is SIGFPE", pid > 0 && waitpid(pid, &status, 0) == pid &&
          WIFSIGNALED(status) && WTERMSIG(status) == SIGFPE);
    pid = spawn(test_self, "noint", SPAWN_BACKGROUND);
    msleep(100);
    kill(pid, SIGINT);
    msleep(100);
    check("ignored SIGINT", kill(pid, 0) == 0);
    check("kill to a process group", kill(-pid, SIGKILL) == 0 && waitpid(pid, &status, 0) == pid &&
          WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
}

static volatile int abi_sig, abi_code, abi_pending_in_handler, abi_order;
static volatile unsigned long abi_rip;
static void abi_info_handler(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = (ucontext_t *) ctx;
    abi_sig = si->si_signo;
    abi_code = si->si_code;
    abi_rip = uc->uc_mcontext.gregs[REG_RIP];
    // The signal itself and sa_mask are blocked in the handler
    sigset_t now;
    sigprocmask(SIG_BLOCK, NULL, &now);
    abi_pending_in_handler = sigismember(&now, sig) && sigismember(&now, SIGUSR2) &&
                             !sigismember(&uc->uc_sigmask, SIGUSR2);
    raise(SIGUSR2);                     // blocked: runs after this handler
    abi_order = abi_order * 10 + 1;
}

static void abi_usr2(int sig) {
    (void) sig;
    abi_order = abi_order * 10 + 2;
}

static volatile int abi_reset_count;
static void abi_reset_handler(int sig) {
    (void) sig;
    abi_reset_count++;
}

// The handler moves the program on: rt_sigreturn takes rip and rax from the ucontext
static void abi_skip_handler(int sig, siginfo_t *si, void *ctx) {
    (void) sig;
    (void) si;
    ucontext_t *uc = (ucontext_t *) ctx;
    uc->uc_mcontext.gregs[REG_RIP] += 2;           // over the "ud2" below
    uc->uc_mcontext.gregs[REG_RAX] = 1234;
}

void test_abi(void) {
    // Every register but rcx and r11 is kept by the syscall instruction
    long out[8];
    long ret;
    asm volatile("mov $0x1111, %%rbx\n\t"
                 "mov $0x2222, %%rdx\n\t"
                 "mov $0x3333, %%rsi\n\t"
                 "mov $0x4444, %%rdi\n\t"
                 "mov $0x5555, %%r8\n\t"
                 "mov $0x6666, %%r9\n\t"
                 "mov $0x7777, %%r10\n\t"
                 "mov $0x8888, %%r12\n\t"
                 "mov $39, %%eax\n\t"         // getpid
                 "syscall\n\t"
                 "mov %%rbx, 0(%1)\n\t"
                 "mov %%rdx, 8(%1)\n\t"
                 "mov %%rsi, 16(%1)\n\t"
                 "mov %%rdi, 24(%1)\n\t"
                 "mov %%r8, 32(%1)\n\t"
                 "mov %%r9, 40(%1)\n\t"
                 "mov %%r10, 48(%1)\n\t"
                 "mov %%r12, 56(%1)"
                 : "=&a" (ret) : "r" (out)
                 : "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "memory");
    check("syscall: rax = result, other registers kept", ret == getpid() && out[0] == 0x1111 &&
          out[1] == 0x2222 && out[2] == 0x3333 && out[3] == 0x4444 && out[4] == 0x5555 &&
          out[5] == 0x6666 && out[6] == 0x7777 && out[7] == 0x8888);
    check("Linux numbers: write 1, getpid 39, gettid 186",
          syscall(1, 1, (long) "", 0, 0, 0) == 0 && syscall(39, 0, 0, 0, 0, 0) == getpid() &&
          syscall(186, 0, 0, 0, 0, 0) == gettid());

    // int $0x72 is no system call any more: the program gets SIGSEGV (#GP)
    int pid = fork();
    if(pid == 0) {
        asm volatile("int $0x72" : : "a" (39L) : "memory");
        exit(0);
    }
    check("int $0x72 from a program: SIGSEGV", fork_wait(pid) == -1000 - SIGSEGV);

    // brk: 0 gives the break; a new one is mapped; one too far is refused
    char *b0 = (char *) syscall(SYS_BRK, 0, 0, 0, 0, 0);
    char *b1 = (char *) syscall(SYS_BRK, (long) (b0 + 8192), 0, 0, 0, 0);
    int brk_ok = (b1 == b0 + 8192);
    if(brk_ok) {
        b0[0] = 1;
        b0[8191] = 2;
        brk_ok = b0[0] + b0[8191] == 3;
    }
    char *b2 = (char *) syscall(SYS_BRK, (long) 0x7FFFFFFFF000, 0, 0, 0, 0);
    char *b3 = (char *) syscall(SYS_BRK, (long) b0, 0, 0, 0, 0);
    check("brk: grows, refuses too far (old break), shrinks", brk_ok && b2 == b1 && b3 == b0 &&
          raw_sbrk(0) != (void *) -1);

    // getcwd: the length with the final 0
    char cwd[256];
    long n = syscall(SYS_GETCWD, (long) cwd, sizeof(cwd), 0, 0, 0);
    check("getcwd returns the length with the 0, ERANGE if short", n == (long) strlen(cwd) + 1 &&
          syscall(SYS_GETCWD, (long) cwd, 1, 0, 0, 0) == -1 && errno == ERANGE);

    // getppid in a child
    int me = getpid();
    pid = fork();
    if(pid == 0)
        exit(getppid() == me ? 0 : 1);
    check("getppid", fork_wait(pid) == 0 && getpgrp() == getpgid(0));

    // wait4: the Linux status and the child's rusage
    pid = fork();
    if(pid == 0)
        exit(0x1234);
    int st = 0;
    struct rusage ru;
    memset(&ru, 0xFF, sizeof(ru));
    check("wait4: status (code << 8) and rusage", syscall(SYS_WAIT4, pid, (long) &st, 0, (long) &ru, 0) == pid &&
          st == 0x3400 && WIFEXITED(st) && WEXITSTATUS(st) == 0x34 && ru.ru_utime.tv_sec == 0 &&
          ru.ru_maxrss == 0);
    pid = fork();
    if(pid == 0) {
        while(1)
            msleep(10);
    }
    kill(pid, SIGTERM);
    st = 0;
    check("wait4: killed by a signal", waitpid(pid, &st, 0) == pid && st == SIGTERM && WIFSIGNALED(st) &&
          !WIFEXITED(st));

    // reboot needs the magic numbers
    check("reboot: wrong magic EINVAL", syscall(SYS_REBOOT, 1, 2, LINUX_REBOOT_CMD_POWER_OFF, 0, 0) == -1 &&
          errno == EINVAL);

    // alarm in seconds
    check("alarm(seconds) returns the seconds left", alarm(5) == 0 && alarm(0) == 5);

    // rt_sigaction: SA_SIGINFO, sa_mask, the old action
    struct sigaction sa, old;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = abi_info_handler;
    sa.sa_flags = SA_SIGINFO;
    sa.sa_mask = sigmask(SIGUSR2);
    signal(SIGUSR2, abi_usr2);
    abi_order = 0;
    signal(SIGUSR1, SIG_DFL);
    check("sigaction with SA_SIGINFO", sigaction(SIGUSR1, &sa, &old) == 0 && old.sa_handler == SIG_DFL);
    kill(getpid(), SIGUSR1);            // raise is tkill: SI_TKILL
    check("SA_SIGINFO handler: siginfo, ucontext", abi_sig == SIGUSR1 && abi_code == SI_USER && abi_rip != 0);
    check("sa_mask blocks in the handler, pending runs after it", abi_pending_in_handler && abi_order == 12);
    check("sigaction gives the old action", sigaction(SIGUSR1, NULL, &old) == 0 &&
          old.sa_sigaction == abi_info_handler && (old.sa_flags & SA_SIGINFO) && sigismember(&old.sa_mask, SIGUSR2));
    signal(SIGUSR2, SIG_DFL);
    // SA_RESETHAND: the second signal takes the default action (SIGUSR1 ends a child)
    pid = fork();
    if(pid == 0) {
        struct sigaction r;
        memset(&r, 0, sizeof(r));
        r.sa_handler = abi_reset_handler;
        r.sa_flags = SA_RESETHAND;
        sigaction(SIGUSR1, &r, NULL);
        raise(SIGUSR1);
        if(abi_reset_count != 1)
            exit(2);
        raise(SIGUSR1);
        exit(3);
    }
    check("SA_RESETHAND", fork_wait(pid) == -1000 - SIGUSR1);
    // A handler that changes the ucontext: rt_sigreturn uses it
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = abi_skip_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGILL, &sa, NULL);
    long rax = 0;
    asm volatile("ud2" : "=a" (rax) : "a" (0L));
    check("rt_sigreturn: the registers of the ucontext", rax == 1234);
    signal(SIGILL, SIG_DFL);
    signal(SIGUSR1, SIG_DFL);
    // The kernel's struct: handler, flags, restorer, mask
    unsigned long k[4] = { (unsigned long) abi_reset_handler, 0, 0, 0 };
    check("rt_sigaction: a handler without SA_RESTORER refused, sigsetsize 8",
          syscall(SYS_RT_SIGACTION, SIGUSR1, (long) k, 0, 8, 0) == -1 && errno == EFAULT &&
          syscall(SYS_RT_SIGACTION, SIGUSR1, 0, 0, 4, 0) == -1 && errno == EINVAL);
    check("a call the kernel doesn't have is ENOSYS", syscall(999, 0, 0, 0, 0, 0) == -1 && errno == ENOSYS &&
          syscall(1999, 0, 0, 0, 0, 0) == -1 && errno == ENOSYS && syscall(-1, 0, 0, 0, 0, 0) == -1);
}

// The calls that tell about the system: uname, ids, limits, random numbers
void test_sysinfo(void) {
    struct utsname u;
    check("uname", uname(&u) == 0 && strcmp(u.sysname, "MyOS") == 0 && strcmp(u.machine, "x86_64") == 0);
    check("getuid/geteuid/getgid/getegid are 0", getuid() == 0 && geteuid() == 0 && getgid() == 0 && getegid() == 0);
    struct rlimit rl;
    int ok = getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur == 64 && rl.rlim_max == 64;
    check("getrlimit/setrlimit (fixed limits)", ok && setrlimit(RLIMIT_NOFILE, &rl) == 0 &&
          (rl.rlim_cur = rl.rlim_max = 1000, setrlimit(RLIMIT_NOFILE, &rl) == -1 && errno == EPERM) &&
          (rl.rlim_max = 10, setrlimit(RLIMIT_NOFILE, &rl) == -1 && errno == EINVAL));
    unsigned char rnd[40];
    memset(rnd, 0, sizeof(rnd));
    long g = getrandom(rnd, sizeof(rnd), 0);
    int nz = 0;
    for(int i = 32; i < 40; i++)
        nz |= rnd[i];
    check("getrandom fills the buffer", g == 40 && nz);
    // The CRNG is seeded at boot (RDSEED/RDRAND or CPU jitter): nothing waits
    // after that, and no two draws are the same
    unsigned char rb[32], rc[32];
    int ufd = open("/dev/urandom", O_RDWR);
    check("CRNG: getrandom(GRND_NONBLOCK), /dev/urandom, mx_cprng_draw give fresh bytes",
          getrandom(rb, 32, GRND_NONBLOCK) == 32 && ufd >= 0 && read(ufd, rc, 32) == 32 &&
          memcmp(rb, rc, 32) != 0 && memcmp(rb, rnd, 32) != 0 &&
          mx_cprng_draw(rnd, 32) == MX_OK && memcmp(rnd, rc, 32) != 0);
    check("CRNG: writes to /dev/urandom and mx_cprng_add_entropy mix (at most 256 bytes)",
          write(ufd, rb, 32) == 32 && mx_cprng_add_entropy(rb, 32) == MX_OK &&
          mx_cprng_add_entropy(rb, 257) == MX_ERR_INVALID_ARGS && getrandom(rb, 8, 6) == -1 && errno == EINVAL);
    close(ufd);
}

// No system calls at all: only a signal ends it
int mode_spin(int argc, char **argv) {
    (void) argc;
    (void) argv;
    while(1);
}

int mode_catch(int argc, char **argv) {
    (void) argc;
    (void) argv;
    signal(SIGTERM, exit_on_signal);
    while(1)
        msleep(1000);
}

int mode_segv(int argc, char **argv) {
    (void) argc;
    (void) argv;
    signal(SIGSEGV, exit_on_signal);
    *(volatile int *) 0x100000 = 1;
    return 0;
}

int mode_fpe(int argc, char **argv) {
    (void) argc;
    (void) argv;
    volatile int zero = 0;
    return 10 / zero;
}

int mode_noint(int argc, char **argv) {
    (void) argc;
    (void) argv;
    signal(SIGINT, SIG_IGN);
    while(1)
        msleep(1000);
}
