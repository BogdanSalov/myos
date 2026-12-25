/*
 * A test program built with musl (musl-gcc -static, and -static-pie) when
 * musl-gcc is installed: what a foreign C library needs from the kernel
 * (initial stack and auxv, TLS, stdio over readv/writev, signals, vfork,
 * threads...), and libsys (<libsys.h>) linked into a musl program. Run by
 * systest (test_musl) with stdin/stdout on pipes:
 *     musltest arg1            the whole test; reads "1 2\n3\nline two\nrest"
 *     musltest quick           argv, environment, auxv, stdout and libsys only
 *     musltest child           exits with 42 (posix_spawn)
 *     musltest tty             on a terminal: "ready 1", three scanf, "sum=... n=3"
 * Prints "ok ..." / "FAIL ..." lines, "musltest: N failed" and, with no
 * newline, "bye" (stdout must be flushed at exit)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <poll.h>
#include <pty.h>
#include <dirent.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <elf.h>
#include <libsys.h>

extern char **environ;

static int failed;
static __thread int tls_value = 1234;
static int constructed;

__attribute__((constructor)) static void ctor(void) {
    constructed = 1;
}

static void check(const char *what, int ok) {
    printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if(!ok)
        failed++;
}

// systest runs it with MUSLTEST=yes, argv[0] "musltest" and input on stdin;
// started by hand (no MUSLTEST) those checks are skipped
static int scripted;

static void startup(int argc, char **argv) {
    if(scripted) {
        check("argv", argc >= 2 && strcmp(argv[0], "musltest") == 0);
        check("environment", strcmp(getenv("MUSLTEST"), "yes") == 0);
    }
    // envp follows argv's NULL, auxv follows envp's NULL (SysV stack)
    char **envp = argv + argc + 1;
    check("envp after argv", envp == environ);
    check("AT_PAGESZ", getauxval(AT_PAGESZ) == 4096);
    Elf64_Phdr *ph = (Elf64_Phdr *) getauxval(AT_PHDR);
    unsigned long n = getauxval(AT_PHNUM);
    int has_load = 0;
    for(unsigned long i = 0; ph && i < n; i++)
        if(ph[i].p_type == PT_LOAD)
            has_load = 1;
    check("AT_PHDR, AT_PHNUM", has_load && getauxval(AT_PHENT) == sizeof(Elf64_Phdr));
    unsigned char *rnd = (unsigned char *) getauxval(AT_RANDOM);
    int nz = 0;
    for(int i = 0; rnd && i < 16; i++)
        nz |= rnd[i];
    check("AT_RANDOM", nz != 0);
    const char *fn = (const char *) getauxval(AT_EXECFN);
    check("AT_EXECFN", fn && strstr(fn, "musltest") != NULL);
    check("AT_HWCAP, AT_CLKTCK", getauxval(AT_HWCAP) != 0 && getauxval(AT_CLKTCK) == 100);
    check("TLS (__thread, errno)", tls_value == 1234 && (close(-1) < 0 && errno == EBADF));
    check("constructor (.init_array)", constructed);
}

static void test_stdin(void) {
    int a = 0, b = 0, c = 0;
    char line[64] = "";
    char rest[64] = "";
    int r1 = scanf("%d", &a);
    int r2 = scanf("%d", &b);
    int r3 = scanf("%d", &c);
    check("scanf x3 (read)", r1 == 1 && r2 == 1 && r3 == 1 && a == 1 && b == 2 && c == 3);
    getchar();      // the newline after 3
    check("fgets", fgets(line, sizeof(line), stdin) && strcmp(line, "line two\n") == 0);
    size_t k = fread(rest, 1, sizeof(rest) - 1, stdin);     // readv
    check("fread to the end (readv)", k == 4 && memcmp(rest, "rest", 4) == 0 && feof(stdin) && !ferror(stdin));
}

static void test_files(void) {
    FILE *f = fopen("/tmp/musl.txt", "w");
    int ok = f && fprintf(f, "hello %d\n", 42) > 0 && fclose(f) == 0;
    char buf[32] = "";
    f = fopen("/tmp/musl.txt", "r");
    ok = ok && f && fgets(buf, sizeof(buf), f) && strcmp(buf, "hello 42\n") == 0;
    if(f)
        fclose(f);
    f = fopen("/tmp/musl.txt", "a");
    ok = ok && f && fputs("more\n", f) >= 0 && fclose(f) == 0;
    struct stat st;
    check("fopen/fprintf/fgets/append, stat", ok && stat("/tmp/musl.txt", &st) == 0 && st.st_size == 14);

    int fd = open("/tmp/musl.txt", O_RDWR);
    struct iovec iov[2] = { { "ab", 2 }, { "cd", 2 } };
    ssize_t w = pwritev(fd, iov, 2, 0);
    char x[4], y[4];
    struct iovec rv[2] = { { x, 3 }, { y, 4 } };
    lseek(fd, 0, SEEK_SET);
    ssize_t r = readv(fd, rv, 2);
    char p[3] = "";
    check("readv/pwritev/pread", fd >= 0 && w == 4 && r == 7 && memcmp(x, "abc", 3) == 0 &&
          memcmp(y, "do 4", 4) == 0 && pread(fd, p, 2, 6) == 2 && memcmp(p, "42", 2) == 0);
    close(fd);
    unlink("/tmp/musl.txt");

    DIR *d = opendir("/system/tests");
    int found = 0;
    struct dirent *de;
    while(d && (de = readdir(d)))
        if(strcmp(de->d_name, "musltest") == 0)
            found = 1;
    if(d)
        closedir(d);
    check("opendir/readdir", found);
    int pp[2] = { -1, -1 };
    check("isatty on a pipe", pipe(pp) == 0 && !isatty(pp[1]) && errno == ENOTTY);
    close(pp[0]);
    close(pp[1]);
    // TIOCSPTLCK, then TIOCGPTN: bit 31 set, musl passes it sign-extended
    int pm = -1, ps = -1;
    char pn[20];
    check("openpty (TIOCSPTLCK, TIOCGPTN)", openpty(&pm, &ps, pn, NULL, NULL) == 0 &&
          strncmp(pn, "/dev/pts/", 9) == 0 && isatty(ps) && ptsname(pm) && strcmp(ptsname(pm), pn) == 0);
    close(pm);
    close(ps);
}

static void test_system(void) {
    struct utsname u;
    check("uname", uname(&u) == 0 && strcmp(u.machine, "x86_64") == 0 && u.sysname[0]);
    check("getuid/geteuid/getgid", getuid() == 0 && geteuid() == 0 && getgid() == 0);
    struct rlimit rl;
    check("getrlimit(RLIMIT_NOFILE)", getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur > 3);
    check("sysconf", sysconf(_SC_PAGESIZE) == 4096 && sysconf(_SC_CLK_TCK) == 100 &&
          sysconf(_SC_NPROCESSORS_ONLN) >= 1);
    unsigned char rb[32];
    check("getrandom", getrandom(rb, sizeof(rb), 0) == sizeof(rb));

    char *big = malloc(4 << 20);            // mmap
    char *small[100];
    int ok = big != NULL;
    for(int i = 0; i < 100; i++)
        ok &= (small[i] = malloc(100 + i)) != NULL;    // brk
    if(big)
        memset(big, 7, 4 << 20);
    for(int i = 0; i < 100; i++)
        free(small[i]);
    char *re = realloc(big, 8 << 20);       // mremap can't grow: a copy
    check("malloc, realloc, free", ok && re && re[(4 << 20) - 1] == 7);
    free(re);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    struct timespec ten = { 0, 10000000 };
    nanosleep(&ten, NULL);
    clock_nanosleep(CLOCK_MONOTONIC, 0, &ten, NULL);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    check("clock_gettime, nanosleep, clock_nanosleep", ms >= 19 && ms < 1000);
    struct timeval tv;
    check("gettimeofday, time", gettimeofday(&tv, NULL) == 0 && tv.tv_sec > 1600000000 && time(NULL) >= tv.tv_sec);
}

static volatile sig_atomic_t got;
static volatile int on_alt;
static char altstack[16384];

static void handler(int sig) {
    got = sig;
    char here;
    on_alt = &here >= altstack && &here < altstack + sizeof(altstack);
}

static void test_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handler;
    // Real-time signals (above 31)
    got = 0;
    check("sigaction(SIGRTMIN + 2), raise", sigaction(SIGRTMIN + 2, &sa, NULL) == 0 && raise(SIGRTMIN + 2) == 0 &&
          got == SIGRTMIN + 2);

    // sigaltstack + SA_ONSTACK
    stack_t ss = { .ss_sp = altstack, .ss_size = sizeof(altstack), .ss_flags = 0 };
    sa.sa_flags = SA_ONSTACK;
    got = on_alt = 0;
    int ok = sigaltstack(&ss, NULL) == 0 && sigaction(SIGUSR1, &sa, NULL) == 0 && raise(SIGUSR1) == 0;
    check("sigaltstack, SA_ONSTACK", ok && got == SIGUSR1 && on_alt);
    ss.ss_flags = SS_DISABLE;
    sigaltstack(&ss, NULL);

    // sigsuspend: SIGUSR1 blocked and pending, it runs during the call, then is blocked again
    sa.sa_flags = 0;
    sigaction(SIGUSR1, &sa, NULL);
    sigset_t block, old, empty, now, pend;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    sigprocmask(SIG_BLOCK, &block, &old);
    kill(getpid(), SIGUSR1);
    got = 0;
    sigpending(&pend);
    int pending = sigismember(&pend, SIGUSR1);
    sigemptyset(&empty);
    int r = sigsuspend(&empty);
    sigprocmask(SIG_SETMASK, NULL, &now);
    check("sigpending, sigsuspend", pending && r == -1 && errno == EINTR && got == SIGUSR1 && sigismember(&now, SIGUSR1));

    // sigtimedwait takes a blocked signal; a timeout is EAGAIN
    sigaddset(&block, SIGUSR2);
    sigprocmask(SIG_BLOCK, &block, NULL);
    kill(getpid(), SIGUSR2);
    siginfo_t si;
    struct timespec z = { 0, 0 }, t50 = { 0, 50000000 };
    int s1 = sigtimedwait(&block, &si, &z);
    int s2 = sigtimedwait(&block, &si, &t50);
    int e2 = errno;
    check("sigtimedwait", s1 == SIGUSR2 && si.si_signo == SIGUSR2 && s2 == -1 && e2 == EAGAIN);
    sigprocmask(SIG_SETMASK, &old, NULL);

    // SA_RESTART: a read from a pipe goes on after the handler; without it: EINTR
    for(int restart = 1; restart >= 0; restart--) {
        int p[2];
        pipe(p);
        sa.sa_flags = restart ? SA_RESTART : 0;
        sigaction(SIGALRM, &sa, NULL);
        pid_t c = fork();
        if(c == 0) {
            usleep(300000);
            write(p[1], "x", 1);
            _exit(0);
        }
        struct itimerval it = { { 0, 0 }, { 0, 50000 } };
        setitimer(ITIMER_REAL, &it, NULL);
        got = 0;
        char ch = 0;
        ssize_t n = read(p[0], &ch, 1);
        int e = errno;
        waitpid(c, NULL, 0);
        if(restart)
            check("SA_RESTART: read goes on after the handler", n == 1 && ch == 'x' && got == SIGALRM);
        else
            check("without SA_RESTART: read is EINTR", n == -1 && e == EINTR && got == SIGALRM);
        close(p[0]);
        close(p[1]);
    }
    signal(SIGALRM, SIG_DFL);
}

static void test_processes(char *self) {
    // posix_spawn: clone(CLONE_VM | CLONE_VFORK)
    pid_t pid;
    char *args[] = { "musltest", "child", NULL };
    int st = 0;
    int r = posix_spawn(&pid, self, NULL, NULL, args, environ);
    check("posix_spawn", r == 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 42);
    char *bad[] = { "nothing", NULL };
    check("posix_spawn of a missing file", posix_spawn(&pid, "/apps/no-such-program", NULL, NULL, bad, environ) == ENOENT);
    pid = vfork();
    if(pid == 0)
        _exit(7);
    check("vfork", pid > 0 && waitpid(pid, &st, 0) == pid && WEXITSTATUS(st) == 7);

    // system and popen: /system/bin/sh -c (no prompt or messages in the output)
    char out[64] = "";
    FILE *f = popen("echo 'a  b' | cat", "r");
    size_t got = f ? fread(out, 1, sizeof(out) - 1, f) : 0;
    int closed = f ? pclose(f) : -1;
    check("popen", closed == 0 && got == 5 && strcmp(out, "a  b\n") == 0);
    int st_ok = system("echo one > /tmp/musl-sh\necho two >> /tmp/musl-sh");
    int st_code = system("/system/tests/musltest child"), st_none = system("no-such-program 2> /dev/null");
    f = fopen("/tmp/musl-sh", "r");
    got = f ? fread(out, 1, sizeof(out) - 1, f) : 0;
    if(f)
        fclose(f);
    unlink("/tmp/musl-sh");
    check("system: output, exit status", st_ok == 0 && got == 8 && memcmp(out, "one\ntwo\n", 8) == 0 &&
          WEXITSTATUS(st_code) == 42 && WEXITSTATUS(st_none) == 127);

    // pipe2, dup3, select, poll
    int p[2];
    int ok = pipe2(p, O_CLOEXEC | O_NONBLOCK) == 0 && (fcntl(p[0], F_GETFD) & FD_CLOEXEC) &&
             (fcntl(p[1], F_GETFL) & O_NONBLOCK);
    char c;
    ok = ok && read(p[0], &c, 1) == -1 && errno == EAGAIN;
    int d = dup3(p[1], 20, O_CLOEXEC);
    ok = ok && d == 20 && (fcntl(20, F_GETFD) & FD_CLOEXEC);
    check("pipe2, dup3", ok);
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(p[0], &rd);
    struct timeval tv = { 0, 20000 };
    int n0 = select(p[0] + 1, &rd, NULL, NULL, &tv);
    write(20, "y", 1);
    FD_SET(p[0], &rd);
    tv.tv_sec = 1;
    int n1 = select(p[0] + 1, &rd, NULL, NULL, &tv);
    struct pollfd pf = { p[0], POLLIN, 0 };
    check("select, poll", n0 == 0 && n1 == 1 && FD_ISSET(p[0], &rd) && poll(&pf, 1, 0) == 1);
    close(20);
    close(p[0]);
    close(p[1]);
}

/*
 * libsys from a musl program: the same archive as MyOS's own programs use
 * (own system call stubs, status codes instead of errno)
 */
static void test_libsys(char *self) {
    mx_handle_t ev = 0, a = 0, b = 0, got[2] = { 0, 0 };
    mx_signals_t obs = 0;
    mx_object_info_t info;
    int ok = mx_event_create(0, &ev) == MX_OK && mx_object_signal(ev, 0, MX_SIGNAL_SIGNALED) == MX_OK &&
             mx_object_wait_one(ev, MX_SIGNAL_SIGNALED, 0, &obs) == MX_OK && obs == MX_SIGNAL_SIGNALED &&
             mx_object_get_info(ev, &info) == MX_OK && info.type == MX_OBJ_TYPE_EVENT &&
             info.rights == MX_RIGHTS_EVENT;
    check("libsys: event", ok);
    errno = 0;
    check("libsys: status codes, errno untouched",
          mx_handle_close(12345) == MX_ERR_BAD_HANDLE && errno == 0 &&
          strcmp(mx_status_str(MX_ERR_BAD_HANDLE), "MX_ERR_BAD_HANDLE") == 0 &&
          mx_handle_close(MX_HANDLE_INVALID) == MX_OK);

    // A message with the event in it
    char buf[16] = { 0 };
    uint32_t nb = 0, nh = 0;
    ok = mx_channel_create(0, &a, &b) == MX_OK && mx_channel_write(a, "hello", 5, &ev, 1) == MX_OK &&
         mx_object_get_info(ev, &info) == MX_ERR_BAD_HANDLE &&
         mx_channel_read(b, buf, sizeof(buf), got, 2, &nb, &nh) == MX_OK && nb == 5 && nh == 1 &&
         memcmp(buf, "hello", 5) == 0 && mx_object_get_info(got[0], &info) == MX_OK &&
         info.type == MX_OBJ_TYPE_EVENT && (info.signals & MX_SIGNAL_SIGNALED);
    check("libsys: channel moves a handle", ok);
    ok = mx_channel_read(b, buf, sizeof(buf), NULL, 0, &nb, &nh) == MX_ERR_SHOULD_WAIT &&
         mx_handle_close(a) == MX_OK &&
         mx_channel_read_wait(b, buf, sizeof(buf), NULL, 0, MX_SEC(1), &nb, &nh) == MX_ERR_PEER_CLOSED;
    check("libsys: channel empty, then peer closed", ok);
    mx_handle_close(b);
    mx_handle_close(got[0]);

    // Shared memory: written through the handle, seen through a mapping
    mx_handle_t vmo = 0;
    void *addr = NULL;
    uint64_t size = 0, n = 0;
    ok = mx_vmo_create(10000, 0, &vmo) == MX_OK && mx_vmo_get_size(vmo, &size) == MX_OK && size == 10000 &&
         mx_vmo_write(vmo, "musl+myos", 5000, 9, &n) == MX_OK && n == 9 &&
         mx_vmo_map(vmo, NULL, 0, 12288, MX_VM_PERM_READ | MX_VM_PERM_WRITE, &addr) == MX_OK &&
         memcmp((char *) addr + 5000, "musl+myos", 9) == 0;
    if(ok) {
        memcpy(addr, "back", 4);
        ok = mx_vmo_read(vmo, buf, 0, 4, &n) == MX_OK && n == 4 && memcmp(buf, "back", 4) == 0;
        munmap(addr, 12288);
    }
    check("libsys: VMO read, write, map", ok);
    mx_handle_close(vmo);

    // A timer and a pipe in one wait set
    mx_handle_t t = 0, pr = 0;
    int p[2];
    mx_waitset_t ws;
    mx_wait_result_t res[4];
    uint32_t cnt = 0;
    mx_waitset_init(&ws);
    ok = pipe(p) == 0 && mx_timer_create(0, &t) == MX_OK && mx_handle_from_fd(p[0], MX_RIGHT_SAME_RIGHTS, &pr) == MX_OK &&
         mx_waitset_add(&ws, t, MX_SIGNAL_SIGNALED, 1) == MX_OK &&
         mx_waitset_add(&ws, pr, MX_SIGNAL_READABLE, 2) == MX_OK &&
         mx_waitset_add(&ws, pr, MX_SIGNAL_READABLE, 3) == MX_ERR_ALREADY_EXISTS;
    mx_time_t t0 = mx_clock_get_monotonic();
    ok = ok && mx_timer_start_once(t, MX_MSEC(20)) == MX_OK &&
         mx_waitset_wait(&ws, MX_SEC(2), res, 4, &cnt) == MX_OK && cnt == 1 && res[0].cookie == 1 &&
         mx_clock_get_monotonic() - t0 >= MX_MSEC(19);
    uint64_t fired = 0;
    ok = ok && mx_timer_ack(t, &fired) == MX_OK && fired == 1 && write(p[1], "x", 1) == 1 &&
         mx_waitset_wait(&ws, MX_SEC(2), res, 4, &cnt) == MX_OK && cnt == 1 && res[0].cookie == 2 &&
         res[0].handle == pr;
    check("libsys: timer and pipe in a wait set", ok);
    mx_handle_close(t);
    mx_handle_close(pr);
    close(p[0]);
    close(p[1]);

    // Processes: spawn without fork, the exit code through the handle
    mx_handle_t me = 0, child = 0;
    mx_process_info_t pi;
    int32_t status = -1;
    char *args[] = { "musltest", "child", NULL };
    ok = mx_process_self(&me) == MX_OK && mx_process_get_info(me, &pi) == MX_OK && pi.pid == getpid() &&
         mx_process_spawn(self, args, NULL, NULL, 0, 0, &child) == MX_OK &&
         mx_process_wait(child, MX_SEC(5), &status) == MX_OK && MX_WAIT_EXITED(status) &&
         MX_WAIT_EXIT_CODE(status) == 42;
    check("libsys: process self, spawn, wait", ok);
    mx_handle_close(child);
    mx_handle_close(me);
    // Its own process group, started in /
    char *pargs[] = { "musltest", "pgroup", NULL };
    mx_spawn_t sp = { self, pargs, NULL, NULL, 0, MX_SPAWN_NEW_PGROUP, "/" };
    char before[256] = "", after[256] = "";
    ok = getcwd(before, sizeof(before)) && mx_spawn(&sp, &child) == MX_OK &&
         mx_process_wait(child, MX_SEC(5), &status) == MX_OK && MX_WAIT_EXITED(status) &&
         MX_WAIT_EXIT_CODE(status) == 0 && getcwd(after, sizeof(after)) && strcmp(before, after) == 0;
    check("libsys: spawn in a new process group and another directory", ok);
    mx_handle_close(child);
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static long counter;

static void *worker(void *arg) {
    for(int i = 0; i < 10000; i++) {
        pthread_mutex_lock(&lock);
        counter++;
        pthread_mutex_unlock(&lock);
    }
    tls_value = (int) (long) arg;
    return (void *) (long) tls_value;
}

static void test_threads(void) {
    pthread_t t[4];
    int ok = 1;
    for(long i = 0; i < 4; i++)
        ok &= pthread_create(&t[i], NULL, worker, (void *) (i + 1)) == 0;
    long sum = 0;
    for(int i = 0; i < 4; i++) {
        void *ret;
        if(pthread_join(t[i], &ret) == 0)
            sum += (long) ret;
    }
    check("pthread_create/join, mutex, own TLS", ok && counter == 40000 && sum == 10 && tls_value == 1234);
}

int main(int argc, char **argv) {
    if(argc > 1 && strcmp(argv[1], "child") == 0)
        return 42;
    if(argc > 1 && strcmp(argv[1], "pgroup") == 0) {
        // mx_spawn with MX_SPAWN_NEW_PGROUP and cwd "/"
        char cwd[256];
        return !(getpgrp() == getpid() && getcwd(cwd, sizeof(cwd)) && strcmp(cwd, "/") == 0);
    }
    if(argc > 1 && strcmp(argv[1], "tty") == 0) {
        // stdout on a terminal is line buffered (TIOCGWINSZ works): "ready" shows
        // at its newline; each scanf gets one line of the terminal
        printf("ready %d\n", isatty(0) && isatty(1));
        int a = 0, b = 0, c = 0;
        int n = scanf("%d", &a);
        n += scanf("%d", &b);
        n += scanf("%d", &c);
        printf("sum=%d n=%d\n", a + b + c, n);
        return 0;
    }
    scripted = getenv("MUSLTEST") != NULL;
    startup(argc, argv);
    char *self = argv[0][0] == '/' ? argv[0] : "/system/tests/musltest";
    test_libsys(self);
    if(argc > 1 && strcmp(argv[1], "quick") == 0) {
        printf("musltest quick: %d failed\n", failed);
        return failed != 0;
    }
    if(scripted)
        test_stdin();
    else
        printf("-- stdin checks skipped (systest gives them their input; `musltest tty` reads three numbers)\n");
    test_files();
    test_system();
    test_signals();
    test_processes(self);
    test_threads();
    printf("musltest: %d failed\n", failed);
    printf("bye");          // no newline: exit() must flush it
    return failed != 0;
}
