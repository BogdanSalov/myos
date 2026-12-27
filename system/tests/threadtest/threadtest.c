/*
 * Threads: clone, pthread, futex, the thread pointer and the auxiliary vector
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <system_calls.h>
#include <signal.h>
#include <time.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <futex.h>
#include <myos.h>
#include "../common/test.h"

int arch_prctl(int code, unsigned long addr);   // in musl, without a prototype
void test_threads(void);

static volatile int got_sig;
static void on_signal(int sig) {
    got_sig = sig;
}

static long futex(int *uaddr, int op, int val, const struct timespec *timeout, int *uaddr2, int val3) {
    return syscall6(SYS_FUTEX, uaddr, op, val, timeout, uaddr2, val3);
}

static unsigned long fs_read0(void) {
    unsigned long v;
    asm volatile("mov %%fs:0, %0" : "=r" (v));
    return v;
}

// Run after execve: a new program gets its own TLS block from crt0
static int mode_exectls(int argc, char **argv) {
    (void) argc;
    (void) argv;
    unsigned long fs = 0;
    if(arch_prctl(ARCH_GET_FS, (unsigned long) &fs) != 0 || fs == 0 || fs_read0() != fs)
        return 1;
    errno = 0;
    return open("/no/such/file", O_RDONLY) < 0 && errno == ENOENT ? 0 : 1;
}

static long fwait(int *w, int val, long ms, int priv) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    return futex(w, FUTEX_WAIT | (priv ? FUTEX_PRIVATE_FLAG : 0), val, ms >= 0 ? &ts : NULL, NULL, 0);
}

static void test_tls(void) {
    // The thread pointer: %fs:0 points to itself
    unsigned long fs = 0;
    int r = arch_prctl(ARCH_GET_FS, (unsigned long) &fs);
    check("tls: the thread pointer is set, %fs:0 = itself", r == 0 && fs != 0 && fs_read0() == fs);
    check("gettid: the main thread's id is the pid", gettid() == getpid());

    // Another base survives a task switch. The block starts like the real one (%fs:0,
    // the stack protector's canary at 0x28), the rest is room for the C library
    static unsigned long block[512];
    unsigned long tp = (unsigned long) block;
    memcpy(block, (void *) fs, 0x30);
    block[0] = tp;
    struct timespec nap = { 0, 30 * 1000000L };
    r = arch_prctl(ARCH_SET_FS, tp);
    r |= (int) syscall(SYS_NANOSLEEP, &nap, NULL);
    int kept = fs_read0() == tp;
    r |= arch_prctl(ARCH_SET_FS, fs);
    check("tls: arch_prctl(ARCH_SET_FS) kept across a switch", r == 0 && kept);
    check("arch_prctl: a kernel address is refused", arch_prctl(ARCH_SET_FS, 0xFFFF800000000000UL) == -1 && errno == EPERM);
    check("arch_prctl: an unknown code is EINVAL", arch_prctl(0x1234, 0) == -1 && errno == EINVAL);

    // fork: the same thread pointer (the memory is a copy); exec: a new one
    int pid = fork();
    if(pid == 0) {
        unsigned long cfs = 0;
        arch_prctl(ARCH_GET_FS, (unsigned long) &cfs);
        exit(cfs == fs && fs_read0() == fs ? 0 : 1);
    }
    check("tls: fork keeps the thread pointer", fork_wait(pid) == 0);
    pid = fork();
    if(pid == 0) {
        char *a[] = { test_self, "exectls", NULL };
        execve(test_self, a, environ);
        exit(99);
    }
    check("tls: exec starts with a TLS block of its own", fork_wait(pid) == 0);

    // The auxiliary vector after envp
    extern void _start();
    unsigned long phdr = getauxval(3), phnum = getauxval(5), rnd = getauxval(25);
    int has_tls = 0;
    for(unsigned long i = 0; phdr && i < phnum; i++)
        if(*(unsigned int *) (phdr + i * getauxval(4)) == 7)
            has_tls = 1;
    check("auxv: AT_PAGESZ, AT_ENTRY, AT_RANDOM, AT_PHDR with PT_TLS",
          getauxval(6) == 4096 && getauxval(9) == (unsigned long) &_start && rnd != 0 &&
          (((unsigned long *) rnd)[0] | ((unsigned long *) rnd)[1]) != 0 && has_tls);
}

static void test_futex(void) {
    // futex: the value differs, a timeout, a signal
    static int word = 5;
    check("futex: WAIT with another value is EAGAIN", fwait(&word, 4, -1, 1) == -1 && errno == EAGAIN);
    unsigned long t0 = ticks();
    long fr = fwait(&word, 5, 60, 1);
    unsigned long dt = ticks() - t0;
    check("futex: WAIT times out (ETIMEDOUT)", fr == -1 && errno == ETIMEDOUT && dt >= 50 && dt < 300);
    signal(SIGALRM, on_signal);
    got_sig = 0;
    alarm_ms(50);
    fr = fwait(&word, 5, -1, 1);
    check("futex: a signal ends WAIT (EINTR)", fr == -1 && errno == EINTR && got_sig == SIGALRM);
    signal(SIGALRM, SIG_DFL);
    check("futex: WAKE without sleepers wakes 0", futex(&word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0) == 0);
    check("futex: a bad address is EFAULT", futex((int *) 0x10, FUTEX_WAKE, 1, NULL, NULL, 0) == -1 && errno == EFAULT);
    check("futex: an unknown operation is ENOSYS", futex(&word, 9, 0, NULL, NULL, 0) == -1 && errno == ENOSYS);

    // Shared memory: a child sleeps on a word, the parent wakes it
    int *sh = (int *) mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if(sh == MAP_FAILED) {
        check("futex: shared page", 0);
        return;
    }
    sh[0] = sh[1] = sh[2] = 0;
    int pid = fork();
    if(pid == 0) {
        __atomic_store_n(&sh[2], 1, __ATOMIC_SEQ_CST);     // about to wait
        exit(fwait(&sh[0], 0, 3000, 0) == 0 ? 0 : 1);
    }
    int woke = 0;
    t0 = ticks();
    while(woke == 0 && ticks() - t0 < 2000) {
        if(__atomic_load_n(&sh[2], __ATOMIC_SEQ_CST))
            woke = (int) futex(&sh[0], FUTEX_WAKE, 1, NULL, NULL, 0);
        if(woke == 0)
            msleep(10);
    }
    check("futex: WAKE across processes on a MAP_SHARED word", woke == 1 && fork_wait(pid) == 0);

    // Private after fork: the child's copy is another word (no wake reaches it)
    static int priv = 0;
    int fds[2];
    pipe(fds);
    pid = fork();
    if(pid == 0) {
        write(fds[1], "r", 1);
        exit(fwait(&priv, 0, 200, 1) == -1 && errno == ETIMEDOUT ? 0 : 1);
    }
    char c;
    read(fds[0], &c, 1);
    msleep(30);
    int n = (int) futex(&priv, FUTEX_WAKE_PRIVATE, 10, NULL, NULL, 0);
    check("futex: a private word is not shared with a forked child", n == 0 && fork_wait(pid) == 0);
    close(fds[0]);
    close(fds[1]);

    // CMP_REQUEUE: two sleepers on sh[0]: one woken, one moved to sh[1], then woken there
    sh[2] = 0;
    int kids[2];
    for(int i = 0; i < 2; i++) {
        kids[i] = fork();
        if(kids[i] == 0) {
            __atomic_add_fetch(&sh[2], 1, __ATOMIC_SEQ_CST);
            exit(fwait(&sh[0], 0, 3000, 0) == 0 ? 0 : 1);
        }
    }
    t0 = ticks();
    while(__atomic_load_n(&sh[2], __ATOMIC_SEQ_CST) < 2 && ticks() - t0 < 2000)
        msleep(10);
    msleep(100);        // both are in FUTEX_WAIT by now
    long rq = futex(&sh[0], FUTEX_CMP_REQUEUE, 1, (struct timespec *) 1L, &sh[1], 7);
    int bad_cmp = rq == -1 && errno == EAGAIN;
    rq = futex(&sh[0], FUTEX_CMP_REQUEUE, 1, (struct timespec *) 1L, &sh[1], 0);
    msleep(30);
    long left0 = futex(&sh[0], FUTEX_WAKE, 10, NULL, NULL, 0);
    long left1 = futex(&sh[1], FUTEX_WAKE, 10, NULL, NULL, 0);
    int s0 = fork_wait(kids[0]), s1 = fork_wait(kids[1]);
    check("futex: CMP_REQUEUE checks the value, wakes 1 and moves 1",
          bad_cmp && rq == 2 && left0 == 0 && left1 == 1 && s0 == 0 && s1 == 0);
    munmap(sh, 4096);
}

const test_group_t test_groups[] = {
    { "tls", test_tls, 0 },
    { "futex", test_futex, 0 },
    { "threads", test_threads, 0 },
    { 0 }
};

const test_mode_t test_modes[] = {
    { "exectls", mode_exectls },
    { 0 }
};
