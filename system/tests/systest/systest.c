#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <pty.h>
#include <system_calls.h>
#include <signal.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <fb.h>
#include <input.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <netinet/ip_icmp.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <termios.h>
#include <gui.h>
#include <keymap.h>
#include <vtscreen.h>
#include <seat.h>
#include <futex.h>
#include <sched.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/random.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <pthread.h>
#include <handle.h>
#include <myos.h>
#include <myos_paths.h>
#include <libsys.h>

/*
 * Tests and demos of the system calls
 *   start systest            all the tests
 *   start systest NAME,NAME  only these groups (test_groups below), -NAME,NAME: all the
 *                            others; the kernel parameter systest= does the same for init
 *   start systest loop       counts forever (Ctrl+C, kill, background: start systest loop &)
 *   start systest ls [dir]   lists a directory
 *   start systest crash      writes to a kernel address (the program is stopped)
 *   start systest code N     ends with the exit code N (used by the spawn test)
 *   (exec* modes: run by the exec test after fork + execve)
 */

static int failed = 0;
// system/tests/systest/threads.c: clone, pthread
void test_threads(char *self, void (*check)(char *what, int ok));
void test_kobjects(char *self, void (*check)(char *what, int ok));
void test_tasks(char *self, void (*check)(char *what, int ok));
int task_child(int argc, char **argv);
void test_subjects(char *self, void (*check)(char *what, int ok));
void test_drivers(void (*check)(char *what, int ok));
void test_audio(void (*check)(char *what, int ok));
void test_ports(void (*check)(char *what, int ok));
int driver_bench(const char *self, const char *mode);
int subject_child(int argc, char **argv);
void test_wpa2(void (*check)(char *what, int ok));

// A file of /proc into buf, "" if it can't be read
static void read_text(const char *path, char *buf, int max) {
    int fd = open(path, O_RDONLY), len = 0;
    long n;
    while(fd >= 0 && len < max - 1 && (n = read(fd, buf + len, max - 1 - len)) > 0)
        len += (int) n;
    if(fd >= 0)
        close(fd);
    buf[len] = 0;
}

static int strstr_simple(char *text, char *word) {
    int n = strlen(word);
    for(; *text; text++)
        if(strncmp(text, word, n) == 0)
            return 1;
    return 0;
}

// The break moved with the bare system call: musl's sbrk refuses to, and its malloc
// has its own idea of the break, so it goes back before anything is allocated
static void *raw_sbrk(long increment) {
    char *old = (char *) syscall(SYS_BRK, 0);
    if(increment && (char *) syscall(SYS_BRK, old + increment) != old + increment)
        return (void *) -1;
    return old;
}

static long futex(int *uaddr, int op, int val, const struct timespec *timeout, int *uaddr2, int val3) {
    return syscall6(SYS_FUTEX, uaddr, op, val, timeout, uaddr2, val3);
}

static sigset_t sigmask(int sig) {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, sig);
    return set;
}

static void alarm_ms(long ms) {
    struct itimerval v = { { 0, 0 }, { ms / 1000, ms % 1000 * 1000 } };
    setitimer(ITIMER_REAL, &v, NULL);
}

int arch_prctl(int code, unsigned long addr);   // in musl, without a prototype

/*
 * Free memory and the used kernel heap, for the checks that nothing is lost.
 * Without malloc or stdio: the C library's heap is made of mappings, and one more
 * of them would count as a loss
 */
static void mem_info(mx_memory_info_t *s) {
    mx_handle_t system = MX_HANDLE_INVALID;
    memset(s, 0, sizeof(*s));
    mx_system_open(&system);
    mx_object_query(system, MX_INFO_MEMORY, s, sizeof(*s), NULL, NULL);
    mx_handle_close(system);
}

// The heap is given in whole KB: a few bytes of another program can turn the last one
static int nothing_lost(const mx_memory_info_t *before, const mx_memory_info_t *after) {
    return after->free_kb >= before->free_kb && after->kernel_heap_used_kb <= before->kernel_heap_used_kb + 1;
}

/*
 * The memory of the test itself comes on the first touch too: its zeroed data and
 * some of the stack now, so that they don't count as a loss later
 */
static void __attribute__((noinline)) touch_own_memory() {
    extern char __bss_start[], _end[];
    volatile char stack[64 * 1024];
    for(volatile char *p = __bss_start; p < _end; p += 4096)
        (void) *p;
    for(unsigned i = 0; i < sizeof(stack); i += 4096)
        stack[i] = 0;
}

// The kernel frees the last program that ended a moment later: waits for that
static void mem_settled(const mx_memory_info_t *before, mx_memory_info_t *after) {
    for(int i = 0; i < 20; i++) {
        mem_info(after);
        if(nothing_lost(before, after))
            return;
        msleep(10);
    }
    printf("memory: %ld KB free, before %ld; kernel heap %ld KB, before %ld\n", (long) after->free_kb,
           (long) before->free_kb, (long) after->kernel_heap_used_kb, (long) before->kernel_heap_used_kb);
}

static int poll1(int fd, int events, int timeout);
static void check(char *what, int ok) {
    printf("%s: %s\n", what, ok ? "ok" : "FAILED");
    if(!ok)
        failed++;
}

static int deep(int n) {
    // About 1KB of stack per call
    volatile char buf[1000];
    buf[0] = (char) n;
    if(n == 0)
        return buf[0];
    return deep(n - 1) + buf[0];
}

// The type of a path: STAT_NONE missing, STAT_DIR a directory, STAT_FILE anything else
#define STAT_NONE   0
#define STAT_FILE   1
#define STAT_DIR    2
static int path_type(const char *path) {
    struct stat st;
    if(stat(path, &st) < 0)
        return STAT_NONE;
    return S_ISDIR(st.st_mode) ? STAT_DIR : STAT_FILE;
}

static void list(char *path) {
    DIR *d = opendir(path);
    struct dirent *e;
    int i = 0;
    while(d && (e = readdir(d)) != NULL) {
        struct stat st;
        if(e->d_name[0] == '.' || fstatat(dirfd(d), e->d_name, &st, 0) < 0)
            continue;
        printf("%s%s  %d\n", e->d_name, e->d_type == DT_DIR ? "/" : "", (int) st.st_size);
        i++;
    }
    if(d)
        closedir(d);
    if(i == 0)
        printf("(empty or not found)\n");
}

/**
 * Entry name of directory dir: its type (DT_*), -1 if it is not listed
 */
static int dir_type_of(char *dir, char *name) {
    DIR *d = opendir(dir);
    struct dirent *e;
    int r = -1;
    while(d && r < 0 && (e = readdir(d)) != NULL)
        if(strcmp(e->d_name, name) == 0)
            r = e->d_type;
    if(d)
        closedir(d);
    return r;
}

// Entries of a directory without "." and "..", -1 if it can't be opened
static int dir_count(char *dir) {
    DIR *d = opendir(dir);
    if(d == NULL)
        return -1;
    struct dirent *e;
    int n = 0;
    while((e = readdir(d)) != NULL)
        if(strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
            n++;
    closedir(d);
    return n;
}

static void test_files() {
    char *dir = "systest.dir";
    remove("systest.dir/a.txt");
    remove(dir);
    check("mkdir", mkdir(dir, 0755) == 0);
    check("chdir", chdir(dir) == 0);
    char cwd[256];
    printf("cwd: %s\n", getcwd(cwd, sizeof(cwd)) ? cwd : "?");

    FILE *f = fopen("a.txt", "w+");
    check("fopen w+", f != NULL);
    if(!f)
        return;
    for(int i = 0; i < 100; i++)
        fprintf(f, "line %d\n", i);
    fflush(f);
    long size = fsize(f);
    check("fprintf 100 lines", size == 790);
    rewind(f);
    char line[64];
    int n = 0;
    while(fgets(line, sizeof(line), f))
        n++;
    check("fgets reads 100 lines", n == 100);
    check("fseek", fseek(f, 7 * 10, SEEK_SET) == 0 && fgets(line, sizeof(line), f) && strcmp(line, "line 10\n") == 0);
    fseek(f, 0, SEEK_SET);
    fwrite("LINE", 1, 4, f);   // overwrite in place
    fseek(f, 0, SEEK_SET);
    fgets(line, sizeof(line), f);
    check("overwrite in place", strcmp(line, "LINE 0\n") == 0 && fsize(f) == 790);
    check("seek before the start fails", fseek(f, -1, SEEK_SET) != 0 && errno == EINVAL);
    fclose(f);

    f = fopen("a.txt", "a");
    fputs("last\n", f);
    fclose(f);
    f = fopen("a.txt", "r");
    check("append", f && fsize(f) == 795);
    fclose(f);

    // A big file: 300KB
    f = fopen("big.bin", "w");
    char *buf = (char *) malloc(300 * 1024);
    for(int i = 0; i < 300 * 1024; i++)
        buf[i] = (char) (i * 7);
    check("write 300KB", f && fwrite(buf, 1, 300 * 1024, f) == 300 * 1024);
    fclose(f);
    memset(buf, 0, 300 * 1024);
    f = fopen("big.bin", "r");
    int same = f && fread(buf, 1, 300 * 1024, f) == 300 * 1024;
    for(int i = 0; same && i < 300 * 1024; i++)
        if(buf[i] != (char) (i * 7))
            same = 0;
    check("read 300KB back", same);
    fclose(f);
    free(buf);

    printf("files in %s:\n", cwd);
    list(".");
    check("remove", remove("big.bin") == 0);
    check("remove a non empty directory fails", chdir("..") == 0 && remove(dir) != 0);
    remove("systest.dir/a.txt");
    check("remove directory", remove(dir) == 0);
    check("open a missing file fails", fopen("no/such/file", "r") == NULL);
}

static void test_spawn(char *self) {
    // 100 programs one after the other: the memory must be the same afterwards
    mx_memory_info_t before, after;
    mem_info(&before);
    int ok = 1;
    for(int i = 0; i < 100 && ok; i++) {
        int pid = spawn(self, "code 7", SPAWN_BACKGROUND);
        int status = 0;
        if(pid <= 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 7)
            ok = 0;
    }
    mem_settled(&before, &after);
    check("spawn + waitpid 100 times, exit code 7", ok);
    printf("free memory %lu KB -> %lu KB, kernel heap used %lu KB -> %lu KB\n",
           (unsigned long) before.free_kb, (unsigned long) after.free_kb,
           (unsigned long) before.kernel_heap_used_kb, (unsigned long) after.kernel_heap_used_kb);
    check("no memory lost", nothing_lost(&before, &after));

    int pid = spawn(self, "spin", SPAWN_BACKGROUND);
    int status = 0;
    msleep(50);
    check("kill a child (SIGTERM)", pid > 0 && kill(pid, SIGTERM) == 0 && waitpid(pid, &status, 0) == pid &&
          WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
    check("waitpid without children", waitpid(-1, &status, WNOHANG) == -1);
    check("spawn a missing program fails", spawn("no/such/program", "", 0) == -1);
    check("stat", path_type(self) == STAT_FILE && path_type("/") == STAT_DIR && path_type("no/such") == STAT_NONE);
}

/*
 * fork: the child gets a copy of the memory (copy-on-write in the kernel), the
 * open files and the signal handlers
 */
static void exit_on_signal(int sig);
static int fork_global = 1;
static char fork_buf[3 * 4096];

// The exit code of the child, -1000 - sig if a signal ended it, -1 on error
static int fork_wait(int pid) {
    int status = -1;
    if(pid <= 0 || waitpid(pid, &status, 0) != pid)
        return -1;
    return WIFSIGNALED(status) ? -1000 - WTERMSIG(status) : WEXITSTATUS(status);
}

// ymm6 holds a pattern during a system call: 1 if it is still there after it
static int ymm_across_syscall(long nr, long arg1, long arg2, long *ret) {
    uint64_t in[4] = {0x1111, 0x2222, 0x3333, 0x4444}, out[4];
    asm volatile("vmovdqu %[in], %%ymm6\n\t"
                 "syscall\n\t"
                 "vmovdqu %%ymm6, %[out]\n\t"
                 "vzeroupper"
                 : [out] "=m" (out), "=a" (*ret)
                 : [in] "m" (in), "a" (nr), "D" (arg1), "S" (arg2)
                 : "xmm6", "rcx", "r11", "memory");
    return memcmp(in, out, sizeof(in)) == 0;
}


static int proc_dir_exists(int pid) {
    char path[32];
    snprintf(path, sizeof(path), "/proc/%d", pid);
    return dir_count(path) > 0;
}

/*
 * Ground work for several CPUs: process ids, the id table, wait queues
 */
static void test_smp_prep() {
    // Ids: each fork a new one, growing (an atomic counter, never reused)
    int pids[20], ok = 1;
    for(int i = 0; i < 20; i++) {
        pids[i] = fork();
        if(pids[i] == 0)
            exit(i);
        ok = ok && pids[i] > 0 && (i == 0 || pids[i] > pids[i - 1]);
    }
    for(int i = 0; i < 20; i++)
        ok = ok && fork_wait(pids[i]) == i;
    check("pid: 20 forks get different, growing ids", ok);

    // waitpid(pid) sleeps on its own queue: another child that ends first doesn't
    // end the wait; that one is then reaped at once
    int a = fork();
    if(a == 0) {
        msleep(300);
        exit(1);
    }
    int b = fork();
    if(b == 0) {
        msleep(50);
        exit(2);
    }
    unsigned long t0 = ticks();
    int sa = fork_wait(a);
    unsigned long dt = ticks() - t0;
    check("waitpid: another child ending doesn't end the wait", sa == 1 && dt >= 280 && dt < 600);
    t0 = ticks();
    int sb = fork_wait(b);
    check("waitpid: a child that ended already, at once", sb == 2 && ticks() - t0 < 50);
    // waitpid(-1) wakes as soon as the child ends (no polling)
    a = fork();
    if(a == 0) {
        msleep(100);
        exit(3);
    }
    t0 = ticks();
    int st = -1;
    int w = waitpid(-1, &st, 0);
    dt = ticks() - t0;
    check("waitpid(-1): woken when the child ends", w == a && WIFEXITED(st) && WEXITSTATUS(st) == 3 && dt >= 90 && dt < 180);

    // A zombie's files are closed although its parent doesn't wait yet: the
    // reader of its pipe sees the end (init is woken and closes them)
    int fds[2];
    pipe(fds);
    a = fork();
    if(a == 0) {
        close(fds[0]);
        exit(0);        // the write end is still open in the zombie
    }
    close(fds[1]);
    t0 = ticks();
    char c;
    int pr = poll1(fds[0], POLLIN, 2000);
    int rr = read(fds[0], &c, 1);
    check("zombie: its pipe is closed before waitpid", pr > 0 && rr == 0 && ticks() - t0 < 1000);
    close(fds[0]);
    fork_wait(a);

    // An orphan that ends later is reaped by init (reparented, then woken)
    pipe(fds);
    a = fork();
    if(a == 0) {
        int g = fork();
        if(g == 0) {
            msleep(200);
            exit(0);
        }
        write(fds[1], &g, sizeof(g));
        exit(0);
    }
    int g = 0;
    read(fds[0], &g, sizeof(g));
    close(fds[0]);
    close(fds[1]);
    fork_wait(a);
    int alive = g > 0 && proc_dir_exists(g);
    t0 = ticks();
    while(g > 0 && proc_dir_exists(g) && ticks() - t0 < 2000)
        msleep(20);
    check("orphan: reaped by init when it ends", alive && !proc_dir_exists(g));

    // kill by id while the process ends and is removed: never a crash, ESRCH after
    a = fork();
    if(a == 0)
        exit(0);
    for(int i = 0; i < 200; i++)
        (void)kill(a, 0);
    fork_wait(a);
    check("kill: a removed process is ESRCH", kill(a, 0) == -1 && errno == ESRCH && kill(a, SIGTERM) == -1);
}


static void test_fork() {
    // Global, heap and stack: the child's writes stay in the child
    int local = 5;
    char *heap = (char *) malloc(1024 * 1024);
    if(heap)
        memset(heap, 'p', 1024 * 1024);
    fork_global = 1;
    int me = getpid();
    int pid = fork();
    if(pid == 0) {
        int ok = getpid() != me && fork_global == 1 && local == 5 && heap && heap[12345] == 'p';
        fork_global = 2;
        local = 6;
        if(heap)
            memset(heap, 'c', 1024 * 1024);
        ok = ok && fork_global == 2 && local == 6 && heap[1024 * 1024 - 1] == 'c';
        exit(ok ? 42 : 1);
    }
    check("fork: child gets 0, parent the pid", pid > 0 && pid != me);
    check("fork: child sees a copy, exit code", fork_wait(pid) == 42);
    int same = heap != NULL;
    for(int i = 0; heap && i < 1024 * 1024; i += 4096)
        same = same && heap[i] == 'p';
    check("fork: parent memory unchanged", fork_global == 1 && local == 5 && same);
    // The parent writes after the child is gone: its pages are its own again
    fork_global = 3;
    if(heap)
        heap[0] = 'q';
    check("fork: parent writes after", fork_global == 3 && heap && heap[0] == 'q');
    free(heap);
    
    // The parent writes while the child still runs
    int fds[2];
    pipe(fds);
    pid = fork();
    if(pid == 0) {
        close(fds[1]);
        char c;
        read(fds[0], &c, 1);                    // until the parent changed it
        exit(fork_global == 3 ? 0 : 1);
    }
    close(fds[0]);
    fork_global = 4;
    write(fds[1], "x", 1);
    close(fds[1]);
    check("fork: parent writes, child keeps its copy", fork_wait(pid) == 0 && fork_global == 4);
    
    // Shared files: the child writes into the parent's pipe; the kernel writes
    // into copy-on-write pages for read()
    pipe(fds);
    memset(fork_buf, 'p', sizeof(fork_buf));
    pid = fork();
    if(pid == 0) {
        close(fds[0]);
        int z = open("/dev/zero", O_RDONLY);
        int ok = z >= 0 && read(z, fork_buf, sizeof(fork_buf)) == (long) sizeof(fork_buf) &&
                 fork_buf[0] == 0 && fork_buf[sizeof(fork_buf) - 1] == 0;
        close(z);
        char msg[32];
        snprintf(msg, sizeof(msg), "%d %d", getpid(), ok);
        write(fds[1], msg, strlen(msg));
        exit(0);
    }
    close(fds[1]);
    char buf[64];
    int n = 0, r;
    while((r = read(fds[0], buf + n, sizeof(buf) - 1 - n)) > 0)
        n += r;
    buf[n] = 0;
    close(fds[0]);
    char want[32];
    snprintf(want, sizeof(want), "%d 1", pid);
    check("fork: child writes to the parent's pipe", fork_wait(pid) == 0 && strcmp(buf, want) == 0);
    check("fork: read() into a shared page copies it", fork_buf[0] == 'p' && fork_buf[sizeof(fork_buf) - 1] == 'p');
    
    // The child's stack grows; a child forks too; FPU registers are copied
    pid = fork();
    if(pid == 0) {
        // Deeper than the parent went (its stack pages are shared, these are new)
        int expect = 0;
        for(int k = 1; k <= 300; k++)
            expect += (char) k;
        if(deep(300) != expect)
            exit(1);
        int g = fork();
        if(g == 0)
            exit(9);
        exit(fork_wait(g) == 9 ? 0 : 2);
    }
    check("fork: stack growth and fork in the child", fork_wait(pid) == 0);
    volatile double x = 1.25;
    pid = fork();
    if(pid == 0)
        exit(x * 4 == 5.0 ? 0 : 1);
    check("fork: FPU state", fork_wait(pid) == 0);
    if(__builtin_cpu_supports("avx2")) {
        long child;
        int kept = ymm_across_syscall(SYS_FORK, 0, 0, &child);
        if(child == 0)
            _exit(kept ? 0 : 1);
        check("fork: AVX registers", kept && fork_wait((int) child) == 0);
    }
    
    // Signal handlers are kept: the child catches SIGTERM like the parent
    signal(SIGTERM, exit_on_signal);
    pid = fork();
    if(pid == 0) {
        while(1)
            msleep(1000);
    }
    msleep(50);
    check("fork: signal handlers kept", pid > 0 && kill(pid, SIGTERM) == 0 && fork_wait(pid) == 40 + SIGTERM);
    signal(SIGTERM, SIG_DFL);
    
    // Copy-on-write: a child of a program with 4MB of heap costs much less than 4MB
    mx_memory_info_t before, after;
    char *big = (char *) malloc(4 * 1024 * 1024);
    if(big)
        memset(big, 'b', 4 * 1024 * 1024);
    pipe(fds);
    mem_info(&before);
    pid = fork();
    if(pid == 0) {
        close(fds[1]);
        char c;
        read(fds[0], &c, 1);
        exit(big && big[3 * 1024 * 1024] == 'b' ? 0 : 1);
    }
    close(fds[0]);
    mem_info(&after);
    write(fds[1], "x", 1);
    close(fds[1]);
    printf("fork with 4MB of heap: %lu KB used\n", (unsigned long) (before.free_kb - after.free_kb));
    check("fork: pages shared, not copied", big && pid > 0 && before.free_kb - after.free_kb < 1024);
    check("fork: child reads the shared heap", fork_wait(pid) == 0);
    free(big);
    
    // Nothing lost: memory, kernel heap
    mem_info(&before);
    int ok = 1;
    for(int i = 0; i < 50 && ok; i++) {
        pid = fork();
        if(pid == 0) {
            fork_buf[i] = 1;
            exit(i);
        }
        ok = fork_wait(pid) == i;
    }
    mem_settled(&before, &after);
    check("fork + waitpid 50 times", ok);
    printf("free memory %lu KB -> %lu KB, kernel heap used %lu KB -> %lu KB\n",
           (unsigned long) before.free_kb, (unsigned long) after.free_kb,
           (unsigned long) before.kernel_heap_used_kb, (unsigned long) after.kernel_heap_used_kb);
    check("fork: no memory lost", nothing_lost(&before, &after));
}

/*
 * The VFS: one vnode per file, open files can't be deleted, /proc
 */
/*
 * execve: a forked child runs another program (here: systest itself in one of
 * the exec* modes of main) with the same pid, files and directory
 */
static int exec_child(char *path, char **argv, char **envp) {
    int pid = fork();
    if(pid == 0) {
        execve(path, argv, envp);
        exit(100 + errno);      // execve failed
    }
    return fork_wait(pid);
}

static void test_exec(char *self) {
    char num[16];
    char *base = self;
    for(char *c = self; *c; c++)
        if(*c == '/')
            base = c + 1;

    // fork + execve + waitpid: the exit code of the new program
    char *a1[] = {self, "code", "33", NULL};
    check("fork + exec + waitpid, exit code 33", exec_child(self, a1, environ) == 33);

    // The pid stays the same: the child tells the new program its pid
    int fds[2];
    pipe(fds);
    int pid = fork();
    if(pid == 0) {
        close(fds[0]);
        snprintf(num, sizeof(num), "%d", getpid());
        char *a[] = {self, "execpid", num, NULL};
        execv(self, a);
        exit(100 + errno);
    }
    close(fds[1]);
    close(fds[0]);
    check("exec keeps the pid", fork_wait(pid) == 0);

    // argv (with spaces) and envp exactly as given, nothing else in the environment
    char *a2[] = {"first", "execargs", "with space", "", "last", NULL};
    char *e2[] = {"MYOS_A=1", "MYOS_B=two words", NULL};
    check("exec: argv and envp", exec_child(self, a2, e2) == 0);
    char *a3[] = {self, "execargc", "0", NULL};
    check("exec: envp NULL is an empty environment", exec_child(self, a3, NULL) == 0);

    // Many arguments; too many fail with E2BIG and the program goes on
    char *many[70];
    many[0] = self;
    many[1] = "execargc";
    many[2] = "64";
    for(int i = 3; i < 64; i++)
        many[i] = "x";
    many[64] = NULL;
    check("exec: 64 arguments", exec_child(self, many, environ) == 0);
    for(int i = 64; i < 66; i++)
        many[i] = "x";
    many[66] = NULL;
    check("exec: 66 arguments fail with E2BIG", execve(self, many, environ) == -1 && errno == E2BIG);
    // Programs of the shell get theirs through spawn
    pid = spawn(self, "execargc 24 x x x x x x x x x x x x x x x x x x x x x", SPAWN_BACKGROUND);
    check("spawn: 24 arguments", pid > 0 && fork_wait(pid) == 0);

    // Errors: the caller keeps running
    char *a4[] = {"x", NULL};
    check("exec a missing file: ENOENT", execve("no/such/program", a4, NULL) == -1 && errno == ENOENT);
    check("exec a directory: EACCES", execve("/", a4, NULL) == -1 && errno == EACCES);
    int fd = open("/tmp/notelf", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    write(fd, "#!/bin/sh\necho hi\n", 18);
    close(fd);
    check("exec a text file: ENOEXEC", execve("/tmp/notelf", a4, NULL) == -1 && errno == ENOEXEC);
    remove("/tmp/notelf");
    check("exec with a bad argv: EFAULT", syscall(SYS_EXECVE, self, (char **) 0x10, NULL) == -1 && errno == EFAULT);
    char *a5[] = {(char *) 0x10, NULL};
    check("exec with a bad string: EFAULT", execve(self, a5, NULL) == -1 && errno == EFAULT);
    check("exec with a bad path: EFAULT", syscall(SYS_EXECVE, (char *) 0x10, a4, NULL) == -1 && errno == EFAULT);

    // Open files stay: the new program writes to the parent's pipe as stdout
    pipe(fds);
    pid = fork();
    if(pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        close(fds[1]);
        char *a[] = {self, "say", "from exec", NULL};
        execv(self, a);
        exit(100 + errno);
    }
    close(fds[1]);
    char buf[64];
    int n = 0, r;
    while(n < (int) sizeof(buf) - 1 && (r = read(fds[0], buf + n, sizeof(buf) - 1 - n)) > 0)
        n += r;
    buf[n] = 0;
    close(fds[0]);
    check("exec keeps open files (stdout to a pipe)", fork_wait(pid) == 0 && strcmp(buf, "from exec\n") == 0);

    // The current directory stays
    pid = fork();
    if(pid == 0) {
        chdir("/tmp");
        char *a[] = {self, "execcwd", NULL};
        execv(self, a);
        exit(100 + errno);
    }
    check("exec keeps the current directory", fork_wait(pid) == 0);

    // Caught signals go back to the default action, ignored ones stay ignored.
    // The new program tells (through the pipe) when it runs
    signal(SIGTERM, exit_on_signal);
    signal(SIGINT, SIG_IGN);
    pipe(fds);
    pid = fork();
    if(pid == 0) {
        close(fds[0]);
        snprintf(num, sizeof(num), "%d", fds[1]);
        char *a[] = {self, "execready", num, NULL};
        execv(self, a);
        exit(100 + errno);
    }
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    close(fds[1]);
    char c = 0;
    int ready = read(fds[0], &c, 1) == 1 && c == 'r';
    close(fds[0]);
    int status = -1;
    int alive = ready && kill(pid, SIGINT) == 0 && (msleep(50), waitpid(pid, &status, WNOHANG) == 0);
    check("exec: an ignored signal stays ignored", alive);
    check("exec: a caught signal gets the default action",
          kill(pid, SIGTERM) == 0 && waitpid(pid, &status, 0) == pid &&
          WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);

    // execl and execvp (PATH: a missing directory, then the one of systest)
    pid = fork();
    if(pid == 0) {
        execl(self, self, "code", "12", NULL);
        exit(100 + errno);
    }
    check("execl", fork_wait(pid) == 12);
    pid = fork();
    if(pid == 0) {
        char dir[256];
        int len = (int) (base - self);
        memcpy(dir, "/no/such:", 9);
        memcpy(dir + 9, self, len > 1 ? len - 1 : len);
        dir[9 + (len > 1 ? len - 1 : len)] = 0;
        setenv("PATH", dir, 1);
        char *a[] = {base, "code", "13", NULL};
        execvp(base, a);
        exit(100 + errno);
    }
    check("execvp searches PATH", fork_wait(pid) == 13);

    // exec from a child with a big heap: the old address space is freed
    mx_memory_info_t before, after;
    mem_info(&before);
    int ok = 1;
    for(int i = 0; i < 30 && ok; i++) {
        pid = fork();
        if(pid == 0) {
            char *big = (char *) malloc(1024 * 1024);
            if(big)
                memset(big, 'e', 1024 * 1024);
            snprintf(num, sizeof(num), "%d", i);
            char *a[] = {self, "code", num, NULL};
            execv(self, a);
            exit(100 + errno);
        }
        ok = fork_wait(pid) == i;
    }
    mem_settled(&before, &after);
    check("fork + exec + waitpid 30 times", ok);
    printf("free memory %lu KB -> %lu KB, kernel heap used %lu KB -> %lu KB\n",
           (unsigned long) before.free_kb, (unsigned long) after.free_kb,
           (unsigned long) before.kernel_heap_used_kb, (unsigned long) after.kernel_heap_used_kb);
    check("exec: no memory lost", nothing_lost(&before, &after));
}

static void test_vfs() {
    remove("vfs.tmp");
    FILE *a = fopen("vfs.tmp", "w");
    FILE *b = fopen("vfs.tmp", "r");
    fputs("0123456789", a);
    fflush(a);
    check("two opens share the size", a && b && fsize(b) == 10);
    char buf[16];
    memset(buf, 0, sizeof(buf));
    check("and the data", b && fread(buf, 1, 10, b) == 10 && strcmp(buf, "0123456789") == 0);
    // FAT refuses it, elsewhere (ext4) the data stays until the last close
    int gone = remove("vfs.tmp") == 0;
    check("an open file can't be removed, or keeps its data", !gone || (fseek(b, 0, SEEK_SET) == 0 &&
          fread(buf, 1, 10, b) == 10 && access("vfs.tmp", F_OK) != 0));
    fclose(a);
    fclose(b);
    check("a closed one can", gone || remove("vfs.tmp") == 0);

    static char text[1024], path[64];
    FILE *f = fopen("/proc/meminfo", "r");
    int n = f ? (int) fread(text, 1, sizeof(text) - 1, f) : 0;
    text[n] = 0;
    check("/proc/meminfo", n > 0 && strncmp(text, "MemInstalled:", 13) == 0 && fsize(f) == n);
    if(f)
        fclose(f);
    snprintf(path, sizeof(path), "/proc/%d/status", getpid());
    f = fopen(path, "r");
    n = f ? (int) fread(text, 1, sizeof(text) - 1, f) : 0;
    text[n] = 0;
    check("/proc/<pid>/status", n > 0 && strstr_simple(text, "Name:           systest"));
    if(f)
        fclose(f);
    f = fopen("/proc/self/status", "r");
    char line[64];
    snprintf(path, sizeof(path), "Pid:            %d\n", getpid());
    int found = 0;
    while(f && fgets(line, sizeof(line), f))
        if(strcmp(line, path) == 0)
            found = 1;
    check("/proc/self", found);
    if(f)
        fclose(f);
    check("/proc is read only", fopen("/proc/version", "w") == NULL && fopen("/proc/new", "w") == NULL &&
          mkdir("/proc/d", 0755) != 0 && remove("/proc/version") != 0);
    check("missing process", fopen("/proc/99999/status", "r") == NULL && path_type("/proc/99999") == STAT_NONE);
    int has_proc = dir_type_of("/", "proc") == DT_DIR;
    check("/ lists /proc", has_proc && path_type("/proc") == STAT_DIR && path_type("/proc/self") == STAT_DIR);
}

/*
 * The POSIX file API: open flags, stat, getdents64 / opendir, *at calls,
 * unlink / rmdir / rename, lseek after the end. On the disk of the test (FAT)
 * and on /tmp (tmpfs)
 */
static int read_all(char *path, char *buf, int size) {
    int fd = open(path, O_RDONLY);
    if(fd < 0)
        return -1;
    int n = (int) read(fd, buf, size);
    close(fd);
    return n;
}

static int px_write(char *path, char *text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(fd < 0)
        return -1;
    int n = (int) write(fd, text, strlen(text));
    close(fd);
    return n;
}

static void test_posix_fs_on(char *base) {
    char d[64], a[80], b[80], sub[80], buf[64];
    snprintf(d, sizeof(d), "%s/px.dir", base);
    snprintf(a, sizeof(a), "%s/a.txt", d);
    snprintf(b, sizeof(b), "%s/b.txt", d);
    snprintf(sub, sizeof(sub), "%s/sub", d);
    printf("POSIX files on %s\n", base);
    // Leftovers of an earlier run
    unlink(a);
    unlink(b);
    rmdir(sub);
    rmdir(d);

    check("posix: mkdir, EEXIST again", mkdir(d, 0755) == 0 && mkdir(d, 0755) == -1 && errno == EEXIST);
    int fd = open(a, O_WRONLY | O_CREAT | O_EXCL, 0644);
    check("posix: O_CREAT | O_EXCL creates", fd >= 0 && write(fd, "hello", 5) == 5);
    close(fd);
    check("posix: O_EXCL on an existing file: EEXIST", open(a, O_RDWR | O_CREAT | O_EXCL, 0644) == -1 && errno == EEXIST);
    check("posix: missing file: ENOENT", open(b, O_RDONLY) == -1 && errno == ENOENT);
    check("posix: O_DIRECTORY on a file: ENOTDIR", open(a, O_RDONLY | O_DIRECTORY) == -1 && errno == ENOTDIR);
    snprintf(buf, sizeof(buf), "%s/", a);
    check("posix: a file with '/' after it: ENOTDIR", open(buf, O_RDONLY) == -1 && errno == ENOTDIR);
    check("posix: a directory for writing: EISDIR", open(d, O_WRONLY) == -1 && errno == EISDIR);
    check("posix: bad access mode: EINVAL", open(a, O_ACCMODE) == -1 && errno == EINVAL);

    fd = open(a, O_WRONLY | O_APPEND);
    check("posix: O_APPEND writes at the end", fd >= 0 && lseek(fd, 0, SEEK_SET) == 0 && write(fd, "!", 1) == 1 &&
          (fcntl(fd, F_GETFL) & (O_APPEND | O_ACCMODE)) == (O_APPEND | O_WRONLY));
    close(fd);
    check("posix: read back", read_all(a, buf, sizeof(buf)) == 6 && strncmp(buf, "hello!", 6) == 0);
    fd = open(a, O_RDWR | O_TRUNC | O_CLOEXEC | O_NONBLOCK);
    check("posix: O_TRUNC, O_CLOEXEC, O_NONBLOCK", fd >= 0 && lseek(fd, 0, SEEK_END) == 0 &&
          fcntl(fd, F_GETFD) == FD_CLOEXEC && (fcntl(fd, F_GETFL) & O_NONBLOCK));
    // A write after the end: the gap reads as zeros
    check("posix: lseek after the end", lseek(fd, 10, SEEK_SET) == 10 && write(fd, "x", 1) == 1 &&
          lseek(fd, 0, SEEK_END) == 11);
    struct stat st, st2;
    memset(buf, 1, sizeof(buf));
    int zeros = lseek(fd, 0, SEEK_SET) == 0 && read(fd, buf, 11) == 11 && buf[10] == 'x';
    for(int i = 0; i < 10; i++)
        zeros &= buf[i] == 0;
    check("posix: the gap is zeros", zeros);
    check("posix: lseek to a negative position: EINVAL", lseek(fd, -20, SEEK_CUR) == -1 && errno == EINVAL);
    check("posix: fstat of a file", fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 11 &&
          st.st_nlink == 1 && st.st_blocks >= 1 && st.st_mtime > 1600000000L);
    check("posix: stat = fstat", stat(a, &st2) == 0 && st2.st_ino == st.st_ino && st2.st_dev == st.st_dev &&
          st2.st_size == 11 && lstat(a, &st2) == 0 && st2.st_ino == st.st_ino);
    close(fd);
    check("posix: stat of a directory", stat(d, &st) == 0 && S_ISDIR(st.st_mode) && st.st_size == 0);
    check("posix: stat of a missing name: ENOENT", stat(b, &st) == -1 && errno == ENOENT &&
          stat("", &st) == -1 && errno == ENOENT);
    check("posix: access", access(a, F_OK | R_OK | W_OK) == 0 && access(b, F_OK) == -1 && errno == ENOENT);

    // The *at calls relative to an open directory
    int dfd = open(d, O_RDONLY | O_DIRECTORY);
    check("posix: open a directory", dfd >= 0 && fstat(dfd, &st) == 0 && S_ISDIR(st.st_mode));
    check("posix: read of a directory: EISDIR", read(dfd, buf, 1) == -1 && errno == EISDIR);
    check("posix: fstatat", fstatat(dfd, "a.txt", &st2, 0) == 0 && st2.st_size == 11 &&
          fstatat(dfd, "", &st2, AT_EMPTY_PATH) == 0 && S_ISDIR(st2.st_mode));
    check("posix: mkdirat", mkdirat(dfd, "sub", 0755) == 0 && stat(sub, &st2) == 0 && S_ISDIR(st2.st_mode));
    fd = openat(dfd, "b.txt", O_WRONLY | O_CREAT, 0600);
    check("posix: openat creates", fd >= 0 && write(fd, "bb", 2) == 2 && stat(b, &st2) == 0 && st2.st_size == 2);
    close(fd);
    fd = open(a, O_RDONLY);
    check("posix: dirfd of a file: ENOTDIR", openat(fd, "x", O_RDONLY) == -1 && errno == ENOTDIR);
    close(fd);

    // getdents64: ".", "..", then the names with their types
    char dents[512];
    long n = getdents(dfd, (struct dirent *) dents, sizeof(dents));
    int dot = 0, dotdot = 0, fa = 0, fsub = 0, count = 0;
    for(long off = 0; n > 0 && off < n; ) {
        struct dirent *e = (struct dirent *) (dents + off);
        dot += strcmp(e->d_name, ".") == 0 && e->d_type == DT_DIR;
        dotdot += strcmp(e->d_name, "..") == 0 && e->d_type == DT_DIR;
        fa += strcmp(e->d_name, "a.txt") == 0 && e->d_type == DT_REG && e->d_ino == st.st_ino;
        fsub += strcmp(e->d_name, "sub") == 0 && e->d_type == DT_DIR;
        count++;
        off += e->d_reclen;
    }
    check("posix: getdents64", count == 5 && dot == 1 && dotdot == 1 && fsub == 1 &&
          getdents(dfd, (struct dirent *) dents, sizeof(dents)) == 0);
    stat(a, &st);
    check("posix: getdents64 inode numbers", lseek(dfd, 0, SEEK_SET) == 0 && getdents(dfd, (struct dirent *) dents, sizeof(dents)) == n);
    fa = 0;
    for(long off = 0; off < n; off += ((struct dirent *) (dents + off))->d_reclen) {
        struct dirent *e = (struct dirent *) (dents + off);
        fa += strcmp(e->d_name, "a.txt") == 0 && e->d_type == DT_REG && e->d_ino == st.st_ino;
    }
    check("posix: d_ino = st_ino", fa == 1);
    check("posix: getdents64 into a tiny buffer: EINVAL", lseek(dfd, 0, SEEK_SET) == 0 &&
          getdents(dfd, (struct dirent *) dents, 8) == -1 && errno == EINVAL);

    // opendir / readdir / telldir / seekdir
    DIR *dir = opendir(d);
    struct dirent *e;
    long pos = -1;
    int names = 0;
    while(dir && (e = readdir(dir)) != NULL) {
        names++;
        if(strcmp(e->d_name, "sub") == 0)
            pos = telldir(dir);
    }
    check("posix: opendir / readdir", dir && names == 5 && pos > 0);
    if(dir) {
        rewinddir(dir);
        e = readdir(dir);
        check("posix: rewinddir", e && strcmp(e->d_name, ".") == 0);
        closedir(dir);
    }

    // Times: of a file by path and by fd, of a directory; what isn't there to change
    struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_sec = 1000000000}};
    int kept = utimensat(dfd, "a.txt", times, 0) == 0 && stat(a, &st2) == 0 && st2.st_mtime == 1000000000;
    fd = open(a, O_WRONLY);
    times[1].tv_sec = 951782400;    // 2000-02-29
    // (after a write that may still wait for its way to the disk)
    kept = kept && write(fd, "x", 1) == 1 && futimens(fd, times) == 0 && fsync(fd) == 0 && close(fd) == 0 && stat(a, &st2) == 0 && st2.st_mtime == 951782400;
    kept = kept && utimensat(dfd, "sub", times, 0) == 0 && stat(sub, &st2) == 0 && st2.st_mtime == 951782400;
    times[1].tv_nsec = UTIME_OMIT;
    times[0].tv_nsec = 0;
    kept = kept && utimensat(dfd, "a.txt", times, 0) == 0 && stat(a, &st2) == 0 && st2.st_mtime == 951782400;
    check("posix: utimensat, futimens", kept && utimensat(dfd, "a.txt", NULL, 0) == 0 && stat(a, &st2) == 0 &&
          st2.st_mtime >= time(NULL) - 10);
    times[1].tv_nsec = 1000000000;
    check("posix: utimensat: EINVAL, ENOENT, ENOTDIR", utimensat(dfd, "a.txt", times, 0) == -1 && errno == EINVAL &&
          utimensat(dfd, "none", NULL, 0) == -1 && errno == ENOENT &&
          utimensat(dfd, "a.txt/", NULL, 0) == -1 && errno == ENOTDIR);

    // unlink, rmdir, rename
    check("posix: unlink of a directory: EISDIR", unlinkat(dfd, "sub", 0) == -1 && errno == EISDIR);
    check("posix: rmdir of a file: ENOTDIR", rmdir(a) == -1 && errno == ENOTDIR);
    check("posix: rmdir of a non-empty directory: ENOTEMPTY", rmdir(d) == -1 && errno == ENOTEMPTY);
    check("posix: rename over an existing file", rename(b, a) == 0 && stat(b, &st2) == -1 && errno == ENOENT &&
          read_all(a, buf, sizeof(buf)) == 2 && strncmp(buf, "bb", 2) == 0);
    check("posix: rename NOREPLACE: EEXIST", px_write(b, "b2") == 2 &&
          renameat2(AT_FDCWD, b, AT_FDCWD, a, RENAME_NOREPLACE) == -1 && errno == EEXIST);
    check("posix: rename a file over a directory: EISDIR", rename(b, sub) == -1 && errno == EISDIR);
    check("posix: rename a directory into itself: EINVAL", renameat(dfd, "sub", dfd, "sub/x") == -1 && errno == EINVAL);
    char moved[96];
    snprintf(moved, sizeof(moved), "%s/b-long name.text", sub);
    check("posix: rename into a subdirectory (long name)", rename(b, moved) == 0 &&
          read_all(moved, buf, sizeof(buf)) == 2 && strncmp(buf, "b2", 2) == 0);
    char sub2[80];
    snprintf(sub2, sizeof(sub2), "%s/sub2", base);
    rmdir(sub2);
    check("posix: rename a directory with a file in it", rename(sub, sub2) == 0 &&
          chdir(sub2) == 0 && read_all("b-long name.text", buf, sizeof(buf)) == 2 && chdir("..") == 0);
    snprintf(moved, sizeof(moved), "%s/b-long name.text", sub2);
    check("posix: rename across filesystems: EXDEV", rename(moved, "/proc/x") == -1 && errno == EXDEV);
    check("posix: unlink, rmdir", unlink(moved) == 0 && rmdir(sub2) == 0 && unlinkat(dfd, "a.txt", 0) == 0 &&
          unlinkat(AT_FDCWD, d, AT_REMOVEDIR) == 0 && stat(d, &st) == -1);
    // d was still open: a new directory with its name is another one
    mkdir(d, 0755);
    check("posix: a deleted open directory has no entries", syscall(SYS_GETDENTS64, dfd, buf, sizeof(buf)) == -1 &&
          errno == ENOENT && fstat(dfd, &st) == 0 && rmdir(d) == 0);
    close(dfd);
}

// One long write to a disk: the filesystem answers others before it ends, so they
// see the file grow
static void test_long_write(void) {
    enum { HEAD = 100, SIZE = 2 << 20 };
    uint8_t *data = malloc(SIZE), *back = malloc(SIZE);
    for(int i = 0; data && i < SIZE; i++)
        data[i] = (uint8_t) (i ^ i >> 9);
    int fd = open("long.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    int ok = data && back && fd >= 0 && write(fd, data, HEAD) == HEAD;
    pid_t pid = ok ? fork() : -1;
    if(pid == 0)
        _exit(write(fd, data + HEAD, SIZE - HEAD) == SIZE - HEAD ? 0 : 1);
    int status = -1, between = 0;
    struct stat st;
    while(pid > 0 && waitpid(pid, &status, WNOHANG) == 0) {
        between += stat("long.bin", &st) == 0 && st.st_size > HEAD && st.st_size < SIZE;
        msleep(1);
    }
    check("a long write lets others use the disk", status == 0 && between > 0);
    check("a long write: the contents", ok && pread(fd, back, SIZE, 0) == SIZE && memcmp(data, back, SIZE) == 0);
    close(fd);
    unlink("long.bin");
    free(data);
    free(back);
}

// Symbolic and hard links, permissions: only on a root with ext4
static void test_links() {
    char buf[64];
    struct stat st, st2;
    mkdir("/links", 0755);
    if(symlink("a", "/links/l") != 0) {
        check("links: EPERM where there are none (FAT)", errno == EPERM && rmdir("/links") == 0);
        return;
    }
    check("links: readlink, lstat", readlink("/links/l", buf, sizeof(buf)) == 1 && buf[0] == 'a' &&
          lstat("/links/l", &st) == 0 && S_ISLNK(st.st_mode) && st.st_size == 1);
    check("links: a link to nothing", stat("/links/l", &st) == -1 && errno == ENOENT &&
          open("/links/l", O_WRONLY | O_CREAT | O_EXCL, 0600) == -1 && errno == EEXIST);
    check("links: a file is made where it leads", px_write("/links/l", "xyz") == 3 && lstat("/links/a", &st) == 0 &&
          S_ISREG(st.st_mode) && st.st_size == 3 && stat("/links/l", &st2) == 0 && st2.st_ino == st.st_ino);
    check("links: O_NOFOLLOW: ELOOP", open("/links/l", O_RDONLY | O_NOFOLLOW) == -1 && errno == ELOOP);
    // Relative with "..", absolute, one through another, a directory on the way
    check("links: on the way", mkdir("/links/d", 0755) == 0 && symlink("../links/d", "/links/up") == 0 &&
          symlink("/links/up", "/links/abs") == 0 && px_write("/links/abs/f", "12") == 2 &&
          stat("/links/d/f", &st) == 0 && st.st_size == 2);
    check("links: the directory of a link", chdir("/links/abs") == 0 && getcwd(buf, sizeof(buf)) &&
          strcmp(buf, "/links/d") == 0 && chdir("/") == 0);
    check("links: a loop: ELOOP", symlink("two", "/links/one") == 0 && symlink("one", "/links/two") == 0 &&
          open("/links/one", O_RDONLY) == -1 && errno == ELOOP);
    check("links: a second name", link("/links/a", "/links/d/a2") == 0 && stat("/links/d/a2", &st) == 0 &&
          st.st_nlink == 2 && st.st_ino == st2.st_ino && link("/links/a", "/links/d/a2") == -1 && errno == EEXIST);
    check("links: rename and unlink the link itself", rename("/links/l", "/links/l2") == 0 &&
          unlink("/links/l2") == 0 && unlink("/links/a") == 0 && read_all("/links/d/a2", buf, sizeof(buf)) == 3 &&
          stat("/links/d/a2", &st) == 0 && st.st_nlink == 1);
    int fd = open("/links/d/m", O_WRONLY | O_CREAT, 0666);
    check("links: permissions are kept", fd >= 0 && fstat(fd, &st) == 0 && (st.st_mode & 07777) == 0644 &&
          fchmod(fd, 0600) == 0 && chmod("/links/abs/a2", 0751) == 0 && stat("/links/d/m", &st) == 0 &&
          (st.st_mode & 07777) == 0600 && stat("/links/d/a2", &st2) == 0 && (st2.st_mode & 07777) == 0751);
    check("links: fsync", write(fd, "x", 1) == 1 && fsync(fd) == 0);
    close(fd);
    static const char *const names[] = {"d/m", "d/a2", "d/f", "abs", "up", "one", "two"};
    int left = 0;
    for(int i = 0; i < 7; i++) {
        snprintf(buf, sizeof(buf), "/links/%s", names[i]);
        left += unlink(buf) != 0;
    }
    check("links: nothing is left", left == 0 && rmdir("/links/d") == 0 && rmdir("/links") == 0);
}

static void test_posix_files() {
    char cwd[256];
    if(getcwd(cwd, sizeof(cwd)))
        test_posix_fs_on(cwd);
    test_long_write();
    test_links();
    test_posix_fs_on("/tmp");

    // A tmpfs file renamed while open keeps working
    int fd = open("/tmp/px1", O_RDWR | O_CREAT | O_TRUNC, 0600);
    char buf[8];
    check("posix: tmpfs rename of an open file", fd >= 0 && rename("/tmp/px1", "/tmp/px2") == 0 &&
          write(fd, "ok", 2) == 2 && read_all("/tmp/px2", buf, sizeof(buf)) == 2);
    close(fd);
    unlink("/tmp/px2");
    check("posix: truncate", px_write("/tmp/px3", "123456") == 6 && truncate("/tmp/px3", 2) == 0 &&
          read_all("/tmp/px3", buf, sizeof(buf)) == 2 && unlink("/tmp/px3") == 0);

    // Types of the special files
    struct stat st;
    int p[2];
    check("posix: /dev/null is a character device", stat("/dev/null", &st) == 0 && S_ISCHR(st.st_mode));
    check("posix: a pipe is a FIFO", pipe(p) == 0 && fstat(p[0], &st) == 0 && S_ISFIFO(st.st_mode));
    close(p[0]);
    close(p[1]);
    int sv[2];
    check("posix: a socket is S_IFSOCK", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 && fstat(sv[0], &st) == 0 &&
          S_ISSOCK(st.st_mode));
    close(sv[0]);
    close(sv[1]);
    struct stat a, b;
    check("posix: /proc files are read only", stat("/proc/meminfo", &st) == 0 && S_ISREG(st.st_mode) &&
          !(st.st_mode & 0222) && access("/proc/meminfo", W_OK) == -1);
    check("posix: st_dev differs between mounts", stat("/tmp", &a) == 0 && stat("/proc", &b) == 0 && a.st_dev != b.st_dev);

    // / and /mnt can be opened and listed; fchdir
    DIR *d = opendir("/");
    struct dirent *e;
    int proc = 0;
    while(d && (e = readdir(d)) != NULL)
        proc += strcmp(e->d_name, "proc") == 0 && e->d_type == DT_DIR;
    if(d)
        closedir(d);
    check("posix: opendir(\"/\") lists proc", proc == 1);
    d = opendir("/mnt");
    check("posix: opendir(\"/mnt\")", d != NULL);
    if(d)
        closedir(d);
    fd = open("/proc", O_RDONLY | O_DIRECTORY);
    char now[256];
    check("posix: fchdir", fd >= 0 && fchdir(fd) == 0 && getcwd(now, sizeof(now)) && strcmp(now, "/proc") == 0 &&
          chdir(cwd) == 0);
    close(fd);
    check("posix: fsync", (fd = open("/dev/null", O_WRONLY)) >= 0 && fsync(fd) == 0 && fdatasync(fd) == 0);
    close(fd);
    check("posix: fsize = st_size", px_write("/tmp/px4", "12345") == 5);
    FILE *f = fopen("/tmp/px4", "r+e");
    check("posix: fopen \"r+e\" (O_CLOEXEC)", f && fsize(f) == 5 && fcntl(fileno(f), F_GETFD) == FD_CLOEXEC);
    if(f)
        fclose(f);
    check("posix: fopen \"wx\" on an existing file fails", fopen("/tmp/px4", "wx") == NULL && errno == EEXIST);
    check("posix: remove a file and a directory", remove("/tmp/px4") == 0 && mkdir("/tmp/px5", 0700) == 0 &&
          remove("/tmp/px5") == 0);
}

/*
 * errno, pipes, dup2, /dev, /tmp
 */
static void test_io(char *self) {
    check("errno ENOENT", fopen("/no/such", "r") == NULL && errno == ENOENT);
    check("errno EROFS", remove("/proc/version") != 0 && errno == EROFS);
    check("errno EBADF", close(99) != 0 && errno == EBADF);
    check("errno ENOTDIR", chdir("/proc/version") != 0 && errno == ENOTDIR);

    int fds[2];
    char buf[64];
    check("pipe", pipe(fds) == 0);
    check("pipe write/read", write(fds[1], "hello", 5) == 5 && read(fds[0], buf, sizeof(buf)) == 5 &&
          strncmp(buf, "hello", 5) == 0);
    check("pipe can't seek", lseek(fds[0], 0, SEEK_SET) == -1 && errno == ESPIPE);
    close(fds[1]);
    check("pipe end of data", read(fds[0], buf, sizeof(buf)) == 0);
    close(fds[0]);

    // A child with its stdout on a pipe
    pipe(fds);
    int saved = dup(1);
    dup2(fds[1], 1);
    int pid = spawn(self, "say from-child", SPAWN_BACKGROUND);
    dup2(saved, 1);
    close(saved);
    close(fds[1]);
    int n = 0, r;
    while((r = read(fds[0], buf + n, sizeof(buf) - 1 - n)) > 0)
        n += r;
    buf[n] = 0;
    close(fds[0]);
    int status = -1;
    check("dup2 + spawn: child output through a pipe", pid > 0 && waitpid(pid, &status, 0) == pid &&
          strcmp(buf, "from-child\n") == 0);

    // A writer whose reader went away is stopped (EPIPE)
    pipe(fds);
    saved = dup(1);
    dup2(fds[1], 1);
    pid = spawn(self, "flood", SPAWN_BACKGROUND);
    dup2(saved, 1);
    close(saved);
    close(fds[1]);
    close(fds[0]);
    status = 0;
    check("writer to a closed pipe stopped", pid > 0 && waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGPIPE);

    int fd = open("/dev/null", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    check("/dev/null", fd >= 0 && write(fd, "abc", 3) == 3);
    close(fd);
    fd = open("/dev/zero", O_RDONLY);
    memset(buf, 1, 16);
    check("/dev/zero", fd >= 0 && read(fd, buf, 16) == 16 && buf[0] == 0 && buf[15] == 0);
    close(fd);

    // tmpfs: 1MB file, the memory comes back when it is deleted
    mx_memory_info_t before, after;
    mem_info(&before);
    FILE *f = fopen("/tmp/systest.bin", "w");
    char *big = (char *) malloc(1024 * 1024);
    for(int i = 0; i < 1024 * 1024; i++)
        big[i] = (char) (i * 13);
    check("tmpfs write 1MB", f && fwrite(big, 1, 1024 * 1024, f) == 1024 * 1024);
    fclose(f);
    memset(big, 0, 1024 * 1024);
    f = fopen("/tmp/systest.bin", "r");
    int same = f && fread(big, 1, 1024 * 1024, f) == 1024 * 1024 && fsize(f) == 1024 * 1024;
    for(int i = 0; same && i < 1024 * 1024; i++)
        if(big[i] != (char) (i * 13))
            same = 0;
    fclose(f);
    free(big);
    check("tmpfs read back", same);
    check("tmpfs mkdir, remove", mkdir("/tmp/systest.d", 0755) == 0 && remove("/tmp/systest.d") == 0 &&
          remove("/tmp/systest.bin") == 0);
    mem_settled(&before, &after);
    check("tmpfs memory released", after.free_kb >= before.free_kb);
}

/*
 * PCI and ACPI files
 */
static void test_hw() {
    static mx_device_info_t devs[64];
    static mx_firmware_table_record_t tables[64];
    mx_handle_t system = MX_HANDLE_INVALID;
    uint32_t ndevs = 0, ntables = 0;
    mx_system_open(&system);
    mx_object_query(system, MX_INFO_DEVICES, devs, sizeof(devs), &ndevs, NULL);
    mx_object_query(system, MX_INFO_FIRMWARE_TABLES, tables, sizeof(tables), &ntables, NULL);
    mx_handle_close(system);
    check("the devices of the machine: the host bridge first", ndevs > 0 && strcmp(devs[0].name, "pci/00:00.0") == 0);
    unsigned char cfg[256];
    int fd = open("/dev/pci/00:00.0", O_RDONLY);
    long got = (fd >= 0) ? read(fd, cfg, sizeof(cfg)) : -1;
    if(fd >= 0)
        close(fd);
    check("/dev/pci configuration space", got == 256 && devs[0].pci.vendor == (cfg[1] << 8 | cfg[0]));
    check("/dev/pci is read only", open("/dev/pci/00:00.0", O_WRONLY | O_CREAT | O_TRUNC, 0644) < 0 && errno == EACCES);
    if(ntables) {
        unsigned char sig[8];
        fd = open("/dev/acpi/RSDP", O_RDONLY);
        got = (fd >= 0) ? read(fd, sig, 8) : -1;
        if(fd >= 0)
            close(fd);
        check("/dev/acpi/RSDP", got == 8 && memcmp(sig, "RSD PTR ", 8) == 0);
        fd = open("/dev/acpi/FACP", O_RDONLY);
        got = (fd >= 0) ? read(fd, sig, 4) : -1;
        if(fd >= 0)
            close(fd);
        check("/dev/acpi/FACP", got == 4 && memcmp(sig, "FACP", 4) == 0);
    }
    // Disks with interrupts (MSI/MSI-X): the interrupts must arrive
    static char disks[4096];
    read_text("/proc/disks", disks, sizeof(disks));
    if(strstr_simple(disks, "interrupts: MSI"))
        check("disk interrupts (MSI) arrive", !strstr_simple(disks, " 0 received"));
}

// One tree: the root, the mount points, mount/umount, the kernel log, the old calls
static void test_tree() {
    check("/ is a directory", path_type("/") == STAT_DIR);
    check("/mnt is a directory", path_type("/mnt") == STAT_DIR);
    static char text[4096];
    FILE *f = fopen("/proc/mounts", "r");
    int n = f ? (int) fread(text, 1, sizeof(text) - 1, f) : 0;
    text[n] = 0;
    if(f)
        fclose(f);
    check("/proc/mounts lists /", strstr_simple(text, " / ") && strstr_simple(text, " /proc "));
    // / lists the mount points with its own entries
    int proc = 0, dev = 0;
    DIR *rd = opendir("/");
    struct dirent *e;
    while(rd && (e = readdir(rd)) != NULL) {
        proc += strcmp(e->d_name, "proc") == 0;
        dev += strcmp(e->d_name, "dev") == 0;
    }
    if(rd)
        closedir(rd);
    check("/ lists proc and dev once", proc == 1 && dev == 1);

    // A tmpfs on a new mount point
    check("mount tmpfs /mnt/systest", mount("tmpfs", "/mnt/systest", "tmpfs", 0, NULL) == 0);
    check("mount twice refused", mount("tmpfs", "/mnt/systest", "tmpfs", 0, NULL) == -1 && errno == EBUSY);
    FILE *w = fopen("/mnt/systest/x.txt", "w");
    if(w) {
        fputs("tmp", w);
        fclose(w);
    }
    check("file on the new mount", path_type("/mnt/systest/x.txt") == STAT_FILE);
    int fd = open("/mnt/systest/x.txt", O_RDONLY);
    check("umount with an open file refused", umount("/mnt/systest") == -1 && errno == EBUSY);
    if(fd >= 0)
        close(fd);
    check("umount", umount("/mnt/systest") == 0);
    check("gone after umount", path_type("/mnt/systest/x.txt") <= STAT_NONE && path_type("/mnt/systest") <= STAT_NONE);
    check("umount / refused", umount("/") == -1);
    check("mount of a missing disk refused", mount("nodisk", "/mnt/x", "fat", 0, NULL) == -1 && errno == ENODEV);

    // Kernel log
    f = fopen("/proc/kmsg", "r");
    n = f ? (int) fread(text, 1, sizeof(text) - 1, f) : 0;
    text[n] = 0;
    if(f)
        fclose(f);
    check("/proc/kmsg", n > 0 && text[0] == '<' && strstr_simple(text, "MyOS"));

    check("unknown system call gives ENOSYS", syscall(999, 0, 0, 0, 0, 0) == -1 && errno == ENOSYS &&
          syscall(1999, 0, 0, 0, 0, 0) == -1 && errno == ENOSYS && syscall(-1, 0, 0, 0, 0, 0) == -1);
}

/*
 * Floating point: the kernel keeps the SSE/x87 registers of every program.
 * fpu_spin adds the same number many times in registers; another program
 * doing the same with another number at the same time must not change the result
 */
static int fpu_spin(double step, long n) {
    double a = 0, b = 0;
    for(long i = 0; i < n; i++) {
        a += step;
        b -= step * 2;
        asm volatile("" : "+x" (a), "+x" (b));
    }
    return a == step * n && b == -step * 2 * n;
}

// The same with whole ymm registers
static int ymm_spin(uint64_t step, long n) {
    uint64_t add[4] = {step, step * 2, step * 3, step * 4}, sum[4];
    long left = n;
    asm volatile("vmovdqu %[add], %%ymm6\n\t"
                 "vpxor %%ymm7, %%ymm7, %%ymm7\n"
                 "1:\tvpaddq %%ymm6, %%ymm7, %%ymm7\n\t"
                 "dec %[left]\n\t"
                 "jnz 1b\n\t"
                 "vmovdqu %%ymm7, %[sum]\n\t"
                 "vzeroupper"
                 : [sum] "=m" (sum), [left] "+r" (left)
                 : [add] "m" (add)
                 : "xmm6", "xmm7", "cc");
    for(int i = 0; i < 4; i++)
        if(sum[i] != add[i] * n)
            return 0;
    return 1;
}

static int spin(double step) {
    return fpu_spin(step, 3000000) &&
           (!__builtin_cpu_supports("avx2") || ymm_spin((uint64_t) (step * 1000), 3000000));
}

// A system call writes into a big stack buffer whose pages were never touched
static int __attribute__((noinline)) read_to_stack() {
    char buf[600 * 1024];
    int fd = open("/proc/version", O_RDONLY);
    int n = (fd >= 0) ? read(fd, buf + 500 * 1024, 64) : -1;
    if(fd >= 0)
        close(fd);
    return n > 0 && strncmp(buf + 500 * 1024, "MyOS", 4) == 0;
}

static void test_stack(char *self) {
    int want = 0;
    for(int i = 1; i <= 4000; i++)
        want += (char) i;
    check("4MB of stack (grows on demand)", deep(4000) == want);
    check("system call into new stack pages", read_to_stack());
    int status = 0;
    int pid = spawn(self, "overflow", SPAWN_BACKGROUND);
    check("stack overflow stops the program", pid > 0 && waitpid(pid, &status, 0) == pid && status != 0);
}

static void test_float(char *self) {
    // Two programs and this one count at the same time
    int p1 = spawn(self, "fpu 0.5", SPAWN_BACKGROUND);
    int p2 = spawn(self, "fpu 0.125", SPAWN_BACKGROUND);
    int ok = spin(0.25);
    int s1 = -1, s2 = -1;
    waitpid(p1, &s1, 0);
    waitpid(p2, &s2, 0);
    check("SSE and AVX registers kept between programs", ok && s1 == 0 && s2 == 0);
}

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

static void exit_on_signal(int sig) {
    exit(40 + sig);
}

// xmm6 holds a value while the signal comes (kill as a direct system call):
// the handler clears xmm6, rt_sigreturn must put it back
static int xmm_across_signal() {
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

static void test_avx_signals() {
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

static void test_signals(char *self) {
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
    int pid = spawn(self, "code 3", SPAWN_BACKGROUND);
    waitpid(pid, &status, 0);
    check("SIGCHLD", got_sig == SIGCHLD && WIFEXITED(status) && WEXITSTATUS(status) == 3);
    signal(SIGCHLD, SIG_DFL);

    // Other programs: a caught SIGTERM, a caught SIGSEGV, an uncaught SIGFPE, Ctrl+C ignored
    pid = spawn(self, "catch", SPAWN_BACKGROUND);
    msleep(100);
    check("caught SIGTERM", pid > 0 && kill(pid, SIGTERM) == 0 && waitpid(pid, &status, 0) == pid &&
          WIFEXITED(status) && WEXITSTATUS(status) == 40 + SIGTERM);
    pid = spawn(self, "segv", SPAWN_BACKGROUND);
    check("caught SIGSEGV", pid > 0 && waitpid(pid, &status, 0) == pid && WEXITSTATUS(status) == 40 + SIGSEGV);
    pid = spawn(self, "fpe", SPAWN_BACKGROUND);
    check("division by zero is SIGFPE", pid > 0 && waitpid(pid, &status, 0) == pid &&
          WIFSIGNALED(status) && WTERMSIG(status) == SIGFPE);
    pid = spawn(self, "noint", SPAWN_BACKGROUND);
    msleep(100);
    kill(pid, SIGINT);
    msleep(100);
    check("ignored SIGINT", kill(pid, 0) == 0);
    check("kill to a process group", kill(-pid, SIGKILL) == 0 && waitpid(pid, &status, 0) == pid &&
          WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
}

/*
 * The x86_64 Linux system call ABI: the syscall instruction, Linux numbers and
 * arguments (brk, rt_sigaction with siginfo/ucontext, wait4, getcwd, reboot...)
 */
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

/*
 * The Linux calls other C libraries (musl) need: readv/writev (one pass, a
 * short transfer ends it), pread/pwrite, uname, ids, limits, select, pipe2,
 * dup3, getrandom, and the System V initial stack this program started with
 */
static void test_linux_calls() {
    int p[2];
    pipe(p);
    struct iovec w[3] = { { "ab", 2 }, { "", 0 }, { "cde", 3 } };
    long n = writev(p[1], w, 3);
    char a[2], b[10];
    struct iovec r[2] = { { a, 2 }, { b, 10 } };
    long m = readv(p[0], r, 2);
    check("writev/readv on a pipe (a short read ends it)", n == 5 && m == 5 && memcmp(a, "ab", 2) == 0 &&
          memcmp(b, "cde", 3) == 0);
    struct iovec bad = { (void *) 0x10, 4 };
    check("readv: a bad buffer is EFAULT, too many entries EINVAL",
          readv(p[0], &bad, 1) == -1 && errno == EFAULT && readv(p[0], r, 2000) == -1 && errno == EINVAL);
    check("pread on a pipe is ESPIPE", pread(p[0], a, 1, 0) == -1 && errno == ESPIPE);
    close(p[0]);
    close(p[1]);

    int fd = open("/tmp/pread.txt", O_RDWR | O_CREAT | O_TRUNC);
    write(fd, "0123456789", 10);
    char c3[4] = "";
    long r1 = pread(fd, c3, 3, 4);
    long r2 = pwrite(fd, "xy", 2, 0);
    long pos = lseek(fd, 0, SEEK_CUR);
    struct iovec pv[2] = { { a, 2 }, { b, 3 } };
    long r3 = preadv(fd, pv, 2, 0);
    check("pread/pwrite/preadv keep the position", r1 == 3 && memcmp(c3, "456", 3) == 0 && r2 == 2 && pos == 10 &&
          r3 == 5 && memcmp(a, "xy", 2) == 0 && memcmp(b, "234", 3) == 0);

    // From an offset, then from the position to the end, into a pipe; a pipe can't be the source
    pipe(p);
    off_t from = 2;
    lseek(fd, 7, SEEK_SET);
    long sent1 = sendfile(p[1], fd, &from, 3);
    long sent2 = sendfile(p[1], fd, NULL, 100);
    char sent[8] = "";
    long got = read(p[0], sent, sizeof(sent));
    check("sendfile: from an offset and from the position", sent1 == 3 && from == 5 && sent2 == 3 && got == 6 &&
          memcmp(sent, "234789", 6) == 0 && lseek(fd, 0, SEEK_CUR) == 10);
    check("sendfile from a pipe is EINVAL", sendfile(fd, p[0], NULL, 1) == -1 && errno == EINVAL);
    close(p[0]);
    close(p[1]);
    close(fd);
    unlink("/tmp/pread.txt");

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

    int q[2];
    ok = pipe2(q, O_CLOEXEC | O_NONBLOCK) == 0 && (fcntl(q[0], F_GETFD) & FD_CLOEXEC) &&
         (fcntl(q[1], F_GETFL) & O_NONBLOCK) && read(q[0], a, 1) == -1 && errno == EAGAIN;
    check("pipe2(O_CLOEXEC | O_NONBLOCK)", ok);
    check("dup3: O_CLOEXEC, the same descriptor is EINVAL",
          dup3(q[1], 30, O_CLOEXEC) == 30 && (fcntl(30, F_GETFD) & FD_CLOEXEC) &&
          dup3(30, 30, 0) == -1 && errno == EINVAL);
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(q[0], &rs);
    struct timeval tv = { 0, 30000 };
    unsigned long t0 = ticks();
    int s0 = select(q[0] + 1, &rs, NULL, NULL, &tv);
    unsigned long dt = ticks() - t0;
    write(30, "z", 1);
    FD_SET(q[0], &rs);
    tv.tv_sec = 1;
    int s1 = select(q[0] + 1, &rs, NULL, NULL, &tv);
    FD_SET(40, &rs);
    check("select: timeout, readable, bad descriptor EBADF", s0 == 0 && dt >= 25 && s1 == 1 && FD_ISSET(q[0], &rs) &&
          select(41, &rs, NULL, NULL, &tv) == -1 && errno == EBADF);
    close(30);
    close(q[0]);
    close(q[1]);

    // FIOCLEX / FIONBIO on any descriptor
    pipe(q);
    int on = 1;
    check("ioctl FIOCLEX, FIONBIO", ioctl(q[0], 0x5451, NULL) == 0 && (fcntl(q[0], F_GETFD) & FD_CLOEXEC) &&
          ioctl(q[0], 0x5421, &on) == 0 && (fcntl(q[0], F_GETFL) & O_NONBLOCK));
    close(q[0]);
    close(q[1]);
    check("readlink: no links (EINVAL), missing ENOENT",
          syscall(SYS_READLINK, (long) "/apps", (long) b, 10, 0, 0) == -1 && errno == EINVAL &&
          syscall(SYS_READLINK, (long) "/nothing", (long) b, 10, 0, 0) == -1 && errno == ENOENT);
    check("a call the kernel doesn't have is ENOSYS", syscall(999, 0, 0, 0, 0, 0) == -1 && errno == ENOSYS);
}

/*
 * A program of another C library: system/tests/musltest built with musl (static, and
 * static-pie). stdin and stdout on pipes:
 * it reads "1 2\n3\nline two\nrest" with scanf/fgets/fread (read, readv) and
 * writes through writev; "musltest: 0 failed" and "bye" (flushed at exit)
 */
static int read_until(int fd, char *buf, long size, const char *want, int ms);
static int run_on_pty(int *master, char **argv);

static int run_musl(char *path, char *arg, char *input, char *out, int size) {
    int in[2], o[2];
    pipe(in);
    pipe(o);
    int pid = fork();
    if(pid == 0) {
        dup2(in[0], 0);
        dup2(o[1], 1);
        dup2(o[1], 2);
        close(in[0]); close(in[1]); close(o[0]); close(o[1]);
        char *argv[] = { "musltest", arg, NULL };
        char *env[] = { "MUSLTEST=yes", "PATH=" MYOS_PATH, NULL };
        execve(path, argv, env);
        exit(99);
    }
    close(in[0]);
    close(o[1]);
    write(in[1], input, strlen(input));
    close(in[1]);
    int got = 0;
    unsigned long t0 = ticks();
    while(got < size - 1 && ticks() - t0 < 20000) {
        if(poll1(o[0], POLLIN, 1000) <= 0)
            continue;
        long k = read(o[0], out + got, size - 1 - got);
        if(k <= 0)
            break;
        got += k;
    }
    out[got] = 0;
    close(o[0]);
    return fork_wait(pid);
}

static void test_musl(char *self) {
    char path[128], pie[128];
    strcpy(path, self);
    char *slash = strrchr(path, '/');
    strcpy(slash ? slash + 1 : path, "musltest");
    snprintf(pie, sizeof(pie), "%s-pie", path);
    if(access(path, F_OK) != 0) {
        printf("musl: %s not there: skipped\n", path);
        return;
    }
    static char out[8192];
    int code = run_musl(path, "arg1", "1 2\n3\nline two\nrest", out, sizeof(out));
    int len = strlen(out);
    // Its own lines, so a failure shows which one
    char *line = out;
    while(*line) {
        char *nl = strchr(line, '\n');
        if(nl == NULL)
            break;
        *nl = 0;
        if(strncmp(line, "FAIL", 4) == 0)
            printf("  musltest: %s\n", line);
        *nl = '\n';
        line = nl + 1;
    }
    check("musl (static): stdio, stack, auxv, TLS, signals, spawn, threads",
          code == 0 && strstr_simple(out, "musltest: 0 failed") && len >= 3 && strcmp(out + len - 3, "bye") == 0);
    // Not built when musl's libc.a isn't position independent code
    if(access(pie, F_OK) == 0) {
        code = run_musl(pie, "quick", "", out, sizeof(out));
        check("musl (static-pie, loaded at 8 MB): argv, auxv, stdout",
              code == 0 && strstr_simple(out, "musltest quick: 0 failed"));
    } else {
        printf("musl: %s not built (libc.a not PIC): skipped\n", pie);
    }

    // On a terminal: line buffered stdout, one line per scanf
    int m;
    char *argv[] = { path, "tty", NULL };
    int pid = run_on_pty(&m, argv);
    int ready = read_until(m, out, sizeof(out), "ready 1\r\n", 10000);
    for(int i = 1; i <= 3; i++) {
        char line[4] = { (char) ('0' + i), '\r', 0 };
        write(m, line, 2);
        msleep(100);
    }
    int sum = read_until(m, out, sizeof(out), "sum=6 n=3\r\n", 5000);
    check("musl on a pty: isatty, prompt at the newline, three scanf", ready && sum && fork_wait(pid) == 0);
    close(m);
}

/*
 * Dynamic linking: system/tests/dyntest (musl PIE with PT_INTERP
 * /system/libs/ld-musl-x86_64.so.1, needs /system/libs/libdyntest.so, dlopens
 * libdynplug.so). musl is built with the system (lib/musl/build.mk,
 * lib/musl/build.mk), so the disk always has /system/libs, the linker's only
 * default path. The kernel loads the program and the linker, the linker maps the
 * libraries with mmap
 */
#define LDSO "/system/libs/ld-musl-x86_64.so.1"

// Runs argv with stdout and stderr on a pipe: the exit code, the output in out
static int run_output(char **argv, char *out, int size) {
    int o[2];
    if(pipe(o) < 0)
        return -1;
    int pid = fork();
    if(pid == 0) {
        dup2(o[1], 1);
        dup2(o[1], 2);
        close(o[0]);
        close(o[1]);
        execve(argv[0], argv, NULL);
        printf("execve errno %d\n", errno);
        exit(98);
    }
    close(o[1]);
    int got = 0;
    unsigned long t0 = ticks();
    while(got < size - 1 && ticks() - t0 < 20000) {
        if(poll1(o[0], POLLIN, 1000) <= 0)
            continue;
        long k = read(o[0], out + got, size - 1 - got);
        if(k <= 0)
            break;
        got += k;
    }
    out[got] = 0;
    close(o[0]);
    return fork_wait(pid);
}

/*
 * C++: system/tests/cpptest with libc++.so.1, libc++abi.so.1 and libunwind.so.1. The
 * build leaves all of it out when the machine has no C++ compiler (lib/libcxx)
 */
static void test_cpp(char *self) {
    char path[128];
    strcpy(path, self);
    char *slash = strrchr(path, '/');
    strcpy(slash ? slash + 1 : path, "cpptest");
    if(access(path, F_OK) != 0) {
        printf("C++ is not in this build: not tested\n");
        return;
    }
    static char out[4096];
    char *argv[] = { path, NULL };
    int code = run_output(argv, out, sizeof(out));
    int len = (int) strlen(out);
    // "bye" comes from the destructor of a global object
    int ok = code == 0 && strstr_simple(out, "cpptest: 0 failed") && len >= 4 && strcmp(out + len - 4, "bye\n") == 0;
    if(!ok)
        printf("  cpptest exit %d: %s\n", code, out);
    check("C++ program: exceptions, threads, files, libraries of MyOS", ok);
}

static void test_dynamic(char *self) {
    char path[128];
    strcpy(path, self);
    char *slash = strrchr(path, '/');
    strcpy(slash ? slash + 1 : path, "dyntest");
    if(access(path, F_OK) != 0 || access(LDSO, F_OK) != 0) {
        check("dynamic linking: dyntest and " LDSO " on the disk", 0);
        return;
    }
    static char out[4096];
    char *argv[] = { path, NULL, NULL, NULL };
    int code = run_output(argv, out, sizeof(out));
    char *line = out;
    while(*line) {
        char *nl = strchr(line, '\n');
        if(nl == NULL)
            break;
        *nl = 0;
        if(strncmp(line, "FAIL", 4) == 0 || strncmp(line, "  ", 2) == 0)
            printf("  dyntest: %s\n", line);
        *nl = '\n';
        line = nl + 1;
    }
    if(code != 0 || !strstr_simple(out, "dyntest: 0 failed"))
        printf("  dyntest exit %d: %.200s\n", code, out);
    check("dynamic program: libraries, TLS, dlopen, fork + exec",
          code == 0 && strstr_simple(out, "dyntest: 0 failed"));

    // spawn (the shell's way) of a dynamic program, 20 times: no memory lost
    mx_memory_info_t before, after;
    mem_info(&before);
    int ok20 = 1;
    for(int i = 0; i < 20 && ok20; i++) {
        int pid = spawn(path, "code", SPAWN_BACKGROUND);
        int status = 0;
        if(pid <= 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 7)
            ok20 = 0;
    }
    mem_settled(&before, &after);
    check("spawn a dynamic program 20 times, no memory lost", ok20 &&
          nothing_lost(&before, &after));
    if(!nothing_lost(&before, &after))
        printf("  free %lu -> %lu KB, kernel heap %lu -> %lu KB\n",
               (unsigned long) before.free_kb, (unsigned long) after.free_kb,
               (unsigned long) before.kernel_heap_used_kb, (unsigned long) after.kernel_heap_used_kb);

    // The linker as a command maps the program itself (ld.so <program> <args>)
    char *argv2[] = { LDSO, path, "child", NULL };
    code = run_output(argv2, out, sizeof(out));
    check("ld-musl <program>: the linker maps it with mmap",
          code == 0 && strcmp(out, "dyntest child 42\n") == 0);

    // The commands are musl programs too, with libraries of /system/libs
    char *argv3[] = { "/system/bin/uptime", NULL };
    code = run_output(argv3, out, sizeof(out));
    check("a command with a /system/libs library (uptime: libmyos.so)",
          code == 0 && strncmp(out, "up ", 3) == 0 && strstr_simple(out, " processes, free memory "));

    // A missing interpreter: execve fails with ENOENT, the caller goes on
    int ok = 0;
    int in = open(path, O_RDONLY);
    int fd = open("/tmp/dynbad", O_RDWR | O_CREAT | O_TRUNC, 0755);
    static char img[64 * 1024];
    long n = in >= 0 ? read(in, img, sizeof(img)) : -1;
    if(in >= 0)
        close(in);
    if(fd >= 0 && n > 0) {
        for(long i = 0; i + (long) sizeof(LDSO) <= n; i++) {
            if(memcmp(img + i, LDSO, sizeof(LDSO)) == 0) {
                memcpy(img + i, "/system/libs/ld-nope-x86_64.so.1", sizeof(LDSO));
                ok = 1;
                break;
            }
        }
        ok = ok && write(fd, img, n) == n;
    }
    if(fd >= 0)
        close(fd);
    if(ok) {
        int pid = fork();
        if(pid == 0) {
            char *a[] = { "/tmp/dynbad", NULL };
            execve(a[0], a, NULL);
            exit(errno == ENOENT ? 0 : 1);
        }
        ok = fork_wait(pid) == 0;
    }
    unlink("/tmp/dynbad");
    check("dynamic program without its interpreter: ENOENT", ok);
}

static void test_abi(char *self) {
    (void) self;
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
}

/*
 * Environment: given to the programs started with spawn
 */
static void test_env(char *self) {
    check("PATH in the environment", getenv("PATH") != NULL);
    check("setenv, getenv", setenv("MYOS_TEST", "42", 1) == 0 && strcmp(getenv("MYOS_TEST"), "42") == 0 &&
          setenv("MYOS_TEST", "7", 0) == 0 && strcmp(getenv("MYOS_TEST"), "42") == 0);
    int status = 0;
    int pid = spawn(self, "getenv MYOS_TEST", SPAWN_BACKGROUND);
    check("a child gets the environment", pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 42);
    unsetenv("MYOS_TEST");
    pid = spawn(self, "getenv MYOS_TEST", SPAWN_BACKGROUND);
    check("unsetenv", getenv("MYOS_TEST") == NULL && pid > 0 && waitpid(pid, &status, 0) == pid && status == 0);
}

/*
 * Clocks and timers
 */
static long now_ns(int clock) {
    struct timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec * 1000000000L + ts.tv_nsec;
}

// The number after label in text (-1 if missing)
static long number_after(char *text, char *label) {
    int n = strlen(label);
    for(; *text; text++)
        if(strncmp(text, label, n) == 0)
            return strtol(text + n, NULL, 10);
    return -1;
}

// Computes (in the program, no system calls) for about ms milliseconds
static void spin_ms(long ms) {
    long start = now_ns(CLOCK_MONOTONIC);
    volatile unsigned long x = 1;
    while(now_ns(CLOCK_MONOTONIC) - start < ms * 1000000L)
        for(int i = 0; i < 200000; i++)
            x = x * 6364136223846793005UL + 1442695040888963407UL;
}

static volatile int alarms = 0;
static void on_alarm(int sig) {
    (void) sig;
    alarms++;
}

/*
 * The CPUs: every CPU the firmware lists was started (make test-smp runs with
 * 4), /proc/cpuinfo has an entry for each, their TSCs are in step
 */
static void test_cpus() {
    static char info[16384];
    long conf = sysconf(_SC_NPROCESSORS_CONF), onln = sysconf(_SC_NPROCESSORS_ONLN);
    printf("CPUs: %ld listed, %ld running\n", conf, onln);
    check("sysconf: CPU counts", conf >= 1 && onln >= 1 && onln <= conf);
    check("every CPU started", onln == conf);
    check("sysconf(_SC_PAGESIZE)", sysconf(_SC_PAGESIZE) == 4096);
    read_text("/proc/cpuinfo", info, sizeof(info));
    long entries = 0;
    for(char *p = info; *p; p++)
        if((p == info || p[-1] == '\n') && strncmp(p, "processor:", 10) == 0)
            entries++;
    check("/proc/cpuinfo: one entry per CPU", entries == onln && strstr_simple(info, "core id:"));
    read_text("/proc/timer", info, sizeof(info));
    check("TSCs of the CPUs in step", strstr_simple(info, "CPUs in step") && !strstr_simple(info, "NOT in step"));
}

static long core_of(char *cpuinfo, int cpu) {
    char key[32];
    snprintf(key, sizeof(key), "processor:      %d\n", cpu);
    for(char *p = cpuinfo; *p; p++)
        if(strncmp(p, key, strlen(key)) == 0)
            return number_after(p, "physical id:") * 1000 + number_after(p, "core id:");
    return -1;
}

/*
 * Several CPUs: busy programs run at the same time. Each child spins until it
 * used 300 ms of CPU; on one CPU that takes n * 300 ms, on n CPUs about 300.
 * With hyper-threading and enough cores, they get one physical core each
 */
static void test_cpus_parallel() {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if(n < 2) {
        printf("one CPU: no parallel run\n");
        return;
    }
    if(n > 4)
        n = 4;
    int pids[4];
    long t0 = now_ns(CLOCK_MONOTONIC);
    for(int i = 0; i < n; i++) {
        pids[i] = fork();
        if(pids[i] == 0) {
            volatile unsigned long x = 1;
            int cpu = -1;
            long elapsed;
            while((elapsed = now_ns(CLOCK_PROCESS_CPUTIME_ID)) < 300000000L) {
                // Measure placement while the workloads still overlap.
                if(cpu < 0 && elapsed >= 150000000L)
                    cpu = sched_getcpu();
                for(int k = 0; k < 100000; k++)
                    x = x * 6364136223846793005UL + 1442695040888963407UL;
            }
            exit(cpu >= 0 ? cpu : sched_getcpu());
        }
    }
    int ok = 1, cpus[4];
    for(int i = 0; i < n; i++) {
        cpus[i] = fork_wait(pids[i]);
        ok &= cpus[i] >= 0;
    }
    long wall = (now_ns(CLOCK_MONOTONIC) - t0) / 1000000;
    printf("%ld busy programs, 300 ms of CPU each: %ld ms, on CPUs", n, wall);
    for(int i = 0; i < n; i++)
        printf(" %d", cpus[i]);
    printf("\n");
    check("busy programs run on several CPUs at once", ok && wall < n * 300 * 8 / 10);
    // Hyper-threading: as many physical cores as programs -> one program per core
    static char info[16384];
    read_text("/proc/cpuinfo", info, sizeof(info));
    if(!strstr_simple(info, "core threads:   2"))
        return;
    int cores = 0;
    long seen[64];
    for(int c = 0; c < 64; c++) {
        long k = core_of(info, c);
        if(k < 0)
            continue;
        int dup = 0;
        for(int j = 0; j < cores; j++)
            dup |= seen[j] == k;
        if(!dup && cores < 64)
            seen[cores++] = k;
    }
    if(cores < n)
        return;
    int distinct = 1;
    for(int i = 0; i < n; i++)
        for(int j = i + 1; j < n; j++)
            distinct &= core_of(info, cpus[i]) != core_of(info, cpus[j]);
    check("hyper-threading: one busy program per physical core", distinct);
}

// Spins (no system calls but the clock) until this process used ms of CPU
static void spin_cpu_ms(long ms) {
    volatile unsigned long x = 1;
    while(now_ns(CLOCK_PROCESS_CPUTIME_ID) < ms * 1000000L)
        for(int k = 0; k < 100000; k++)
            x = x * 6364136223846793005UL + 1442695040888963407UL;
}

// Sum of a column of /proc/sched ("Pulled": 6, "Switches": 4...)
static long sched_column_sum(int col) {
    static char text[160 * CPU_SETSIZE];
    read_text("/proc/sched", text, sizeof(text));
    long sum = 0;
    char *p = strchr(text, '\n');
    while(p && p[1] >= '0' && p[1] <= '9') {
        char *q = p + 1;
        for(int c = 0; c < col; c++) {
            while(*q && *q != ' ' && *q != '\n')
                q++;
            while(*q == ' ')
                q++;
        }
        sum += strtol(q, NULL, 10);
        p = strchr(p + 1, '\n');
    }
    return sum;
}

/* Test migration across the old 64-CPU boundary whenever those CPUs exist. */
static void test_smp_affinity_width(void) {
    cpu_set_t all;
    CPU_ZERO(&all);
    int result = sched_getaffinity(0, sizeof(all), &all);
    int count = CPU_COUNT(&all);
    check("SMP: online CPU count agrees with affinity",
          result == 0 && count > 0 && count == sysconf(_SC_NPROCESSORS_ONLN));
    if(result < 0 || count == 0)
        return;
    int last = CPU_SETSIZE - 1;
    while(!CPU_ISSET(last, &all))
        last--;
    if(last >= 64) {
        cpu_set_t short_set;
        errno = 0;
        check("SMP: getaffinity needs room for CPU 64",
              sched_getaffinity(0, 8, &short_set) < 0 && errno == EINVAL);
    }
    int cpus[] = {0, 63, 64, last};
    int pinned = 1;
    for(unsigned i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
        int cpu = cpus[i];
        if(!CPU_ISSET(cpu, &all))
            continue;
        cpu_set_t one, returned;
        CPU_ZERO(&one);
        CPU_SET(cpu, &one);
        if(sched_setaffinity(0, sizeof(one), &one) < 0 || sched_getcpu() != cpu ||
           sched_getaffinity(0, sizeof(returned), &returned) < 0 ||
           CPU_COUNT(&returned) != 1 || !CPU_ISSET(cpu, &returned)) {
            pinned = 0;
            break;
        }
        msleep(2);
        pinned &= sched_getcpu() == cpu;
    }
    check("SMP: pin and migrate across the available affinity words", pinned);
    if(pinned) {
        int pid = fork();
        if(pid == 0) {
            cpu_set_t inherited;
            int ok = sched_getaffinity(0, sizeof(inherited), &inherited) == 0 &&
                     CPU_COUNT(&inherited) == 1 && CPU_ISSET(last, &inherited) &&
                     sched_getcpu() == last;
            exit(ok ? 0 : 1);
        }
        check("SMP: fork inherits the last CPU's affinity", pid > 0 && fork_wait(pid) == 0);
    }
    check("SMP: restore all CPUs", sched_setaffinity(0, sizeof(all), &all) == 0);
    FILE *f = fopen("/proc/cpuinfo", "r");
    char line[256];
    int cpu = -1;
    long apic = -1;
    while(f && fgets(line, sizeof(line), f)) {
        if(strncmp(line, "processor:", 10) == 0)
            cpu = atoi(line + 10);
        else if(cpu == last && strncmp(line, "apicid:", 7) == 0) {
            apic = strtol(line + 7, NULL, 10);
            break;
        }
    }
    if(f)
        fclose(f);
    printf("SMP: affinity covers %d CPUs, last logical CPU %d, APIC ID %ld\n", count, last, apic);
    check("SMP: /proc/cpuinfo describes the last running CPU", apic >= 0);
}

/*
 * Run queues of each CPU, CPU affinity (sched_setaffinity), balancing, and the
 * device interrupts spread over the CPUs
 */
static void test_sched() {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    cpu_set_t set, all;
    CPU_ZERO(&all);
    int r = sched_getaffinity(0, sizeof(all), &all);
    check("sched_getaffinity: every running CPU", r == 0 && CPU_COUNT(&all) == n && CPU_ISSET(0, &all));
    int cpu = sched_getcpu();
    check("sched_getcpu", cpu >= 0 && cpu < n);
    CPU_ZERO(&set);
    errno = 0;
    check("sched_setaffinity: an empty set is EINVAL", sched_setaffinity(0, sizeof(set), &set) < 0 && errno == EINVAL);
    int absent = 0;
    while(absent < CPU_SETSIZE && CPU_ISSET(absent, &all))
        absent++;
    if(absent < CPU_SETSIZE) {
        CPU_SET(absent, &set);
        errno = 0;
        check("sched_setaffinity: no running CPU in the set is EINVAL",
              sched_setaffinity(0, sizeof(set), &set) < 0 && errno == EINVAL);
    }
    errno = 0;
    check("sched_setaffinity: a bad pointer is EFAULT",
          sched_setaffinity(0, sizeof(set), (cpu_set_t *) 0xFFFF800000001000UL) < 0 && errno == EFAULT);
    errno = 0;
    check("sched_setaffinity: no such thread is ESRCH", sched_setaffinity(999999, sizeof(all), &all) < 0 && errno == ESRCH);
    errno = 0;
    check("sched_getaffinity: a short set is EINVAL", sched_getaffinity(0, 4, &set) < 0 && errno == EINVAL);
    static char text[160 * CPU_SETSIZE];
    read_text("/proc/sched", text, sizeof(text));
    check("/proc/sched: a run queue per CPU", strstr_simple(text, "Queued") && strstr_simple(text, "Threads:"));
    if(n < 2) {
        printf("one CPU: no affinity or balancing tests\n");
        return;
    }

    // Pinned to each CPU in turn: the call returns on that CPU, and it stays there
    int pinned = 1;
    for(int k = 0; k < n && k < 8; k++) {
        CPU_ZERO(&set);
        CPU_SET(k, &set);
        int a = sched_setaffinity(0, sizeof(set), &set) == 0 ? sched_getcpu() : -1;
        spin_ms(15);
        msleep(5);
        int b = sched_getcpu();
        if(a != k || b != k) {
            printf("pinned to CPU %d: ran on %d, then %d\n", k, a, b);
            pinned = 0;
        }
    }
    check("sched_setaffinity: the thread runs on its CPU only", pinned);
    // A child inherits the mask (fork)
    int last = CPU_SETSIZE - 1;
    while(last > 0 && !CPU_ISSET(last, &all))
        last--;
    CPU_ZERO(&set);
    CPU_SET(last, &set);
    sched_setaffinity(0, sizeof(set), &set);
    int pid = fork();
    if(pid == 0) {
        cpu_set_t mine;
        int ok = sched_getaffinity(0, sizeof(mine), &mine) == 0 && CPU_COUNT(&mine) == 1 && CPU_ISSET(last, &mine);
        spin_ms(20);
        exit(ok && sched_getcpu() == last ? 0 : 1);
    }
    check("fork keeps the CPU affinity", fork_wait(pid) == 0);
    sched_setaffinity(0, sizeof(all), &all);
    // Another process moved while it runs: its CPU sends it away at once
    int fds[2];
    pipe(fds);
    pid = fork();
    if(pid == 0) {
        close(fds[1]);
        char c;
        read(fds[0], &c, 1);    // the parent moved us meanwhile
        long t0 = now_ns(CLOCK_MONOTONIC);
        int moved = 0;
        while(now_ns(CLOCK_MONOTONIC) - t0 < 2000000000L && !moved)
            for(volatile int k = 0; k < 100000; k++)
                moved = sched_getcpu() == last;
        spin_ms(30);
        exit(sched_getcpu() == last ? 0 : 1);
    }
    close(fds[0]);
    CPU_ZERO(&set);
    CPU_SET(last, &set);
    int setr = sched_setaffinity(pid, sizeof(set), &set);
    cpu_set_t got;
    int getr = sched_getaffinity(pid, sizeof(got), &got);
    write(fds[1], "x", 1);
    close(fds[1]);
    check("sched_setaffinity of another process", setr == 0 && getr == 0 && CPU_COUNT(&got) == 1 &&
          CPU_ISSET(last, &got) && fork_wait(pid) == 0);

    // Balancing: 2n busy programs all start in the queue of CPU 0 (the mask they
    // inherit), then allow every CPU without moving. The other CPUs must take
    // them from that queue: about 2 * 200 ms instead of 2n * 200 ms
    long pulled0 = sched_column_sum(6);
    int m = (int) (2 * (n > 4 ? 4 : n));
    int pids[8];
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    sched_setaffinity(0, sizeof(set), &set);
    long t0 = now_ns(CLOCK_MONOTONIC);
    for(int i = 0; i < m; i++) {
        pids[i] = fork();
        if(pids[i] == 0) {
            sched_setaffinity(0, sizeof(all), &all);
            spin_cpu_ms(200);
            exit(0);
        }
    }
    sched_setaffinity(0, sizeof(all), &all);
    int ok = 1;
    for(int i = 0; i < m; i++)
        ok &= fork_wait(pids[i]) == 0;
    long wall = (now_ns(CLOCK_MONOTONIC) - t0) / 1000000;
    long pulled = sched_column_sum(6) - pulled0;
    printf("%d busy programs queued on CPU 0, 200 ms each: %ld ms, %ld taken by other CPUs\n", m, wall, pulled);
    check("idle CPUs take work from a busy queue", ok && pulled >= m / 2 && wall < m * 200 * 3 / 4);

    // Device interrupts: not all on CPU 0 any more ("To" column of /proc/interrupts)
    read_text("/proc/interrupts", text, sizeof(text));
    check("/proc/interrupts: a column per CPU", strstr_simple(text, "CPU1"));
    cpu_set_t destinations;
    CPU_ZERO(&destinations);
    int devices = 0;
    for(char *p = text; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL) {
        if(strncmp(p, "0x", 2) != 0)
            continue;
        // vector, total, one count per CPU, then "To"
        char *q = p;
        for(int col = 0; col < 2 + n; col++) {
            while(*q && *q != ' ' && *q != '\n')
                q++;
            while(*q == ' ')
                q++;
        }
        if(*q >= '0' && *q <= '9') {
            devices++;
            long to = strtol(q, NULL, 10);
            if(to >= 0 && to < CPU_SETSIZE)
                CPU_SET((size_t) to, &destinations);
        }
    }
    int dests = CPU_COUNT(&destinations);
    printf("device interrupts: %d, sent to %d CPUs\n", devices, dests);
    check("device interrupts spread over the CPUs", devices < 2 || dests >= 2);
}

static void test_time(char *self) {
    static char info[4096];
    read_text("/proc/timer", info, sizeof(info));
    int precise = !strstr_simple(info, "Clock source:    pit");
    int tickless = strstr_simple(info, "one-shot") || strstr_simple(info, "TSC-deadline");
    printf("clock: %s", strstr_simple(info, "Clock source:    tsc") ? "tsc" : precise ? "hpet/pmtimer" : "pit");
    printf(", timer: %s\n", tickless ? "tickless" : "periodic");

    struct timespec res;
    check("clock_getres", clock_getres(CLOCK_MONOTONIC, &res) == 0 && res.tv_sec == 0 &&
          (!precise || res.tv_nsec <= 1000));
    long a = now_ns(CLOCK_MONOTONIC), b = now_ns(CLOCK_MONOTONIC);
    check("CLOCK_MONOTONIC goes forward", b >= a && a > 0);
    check("CLOCK_REALTIME and time()", time(NULL) > 1700000000L && now_ns(CLOCK_REALTIME) / 1000000000L >= time(NULL) - 1);
    check("bad clock refused", clock_gettime(99, &res) == -1 && errno == EINVAL);

    struct timespec req = {0, 2000000};
    a = now_ns(CLOCK_MONOTONIC);
    int r = nanosleep(&req, NULL);
    b = now_ns(CLOCK_MONOTONIC);
    printf("nanosleep(2 ms): %ld us\n", (b - a) / 1000);
    check("nanosleep 2 ms", r == 0 && b - a >= 2000000 && b - a < 6000000);
    // Shorter than a millisecond: only with a one-shot timer (best of 5)
    long best = 1000000000L;
    for(int i = 0; i < 5; i++) {
        a = now_ns(CLOCK_MONOTONIC);
        usleep(300);
        b = now_ns(CLOCK_MONOTONIC);
        if(b - a < best)
            best = b - a;
    }
    printf("usleep(300): %ld us\n", best / 1000);
    check("usleep 300 us", best >= 300000 && (!tickless || best < 900000));
    req.tv_nsec = 1000000000L;
    check("nanosleep with a bad time refused", nanosleep(&req, NULL) == -1 && errno == EINVAL);

    // CPU time: a busy loop counts, a sleep doesn't
    long c0 = now_ns(CLOCK_PROCESS_CPUTIME_ID);
    a = now_ns(CLOCK_MONOTONIC);
    spin_ms(100);
    b = now_ns(CLOCK_MONOTONIC);
    long c1 = now_ns(CLOCK_PROCESS_CPUTIME_ID);
    msleep(50);
    long c2 = now_ns(CLOCK_PROCESS_CPUTIME_ID);
    printf("CPU time: busy %ld ms -> %ld ms, sleep 50 ms -> %ld ms\n", (b - a) / 1000000, (c1 - c0) / 1000000,
           (c2 - c1) / 1000000);
    check("CLOCK_PROCESS_CPUTIME_ID", c1 - c0 >= (b - a) / 2 && c1 - c0 <= b - a + 1000000 && c2 - c1 < 10000000L);
    check("clock()", clock() > 0);

    // A periodic timer: SIGALRM every 10 ms
    signal(SIGALRM, on_alarm);
    alarms = 0;
    struct itimerval it = {{0, 10000}, {0, 10000}}, cur;
    a = now_ns(CLOCK_MONOTONIC);
    setitimer(ITIMER_REAL, &it, NULL);
    while(alarms < 5 && now_ns(CLOCK_MONOTONIC) - a < 1000000000L)
        msleep(1);
    b = now_ns(CLOCK_MONOTONIC);
    getitimer(ITIMER_REAL, &cur);
    struct itimerval off = {{0, 0}, {0, 0}};
    setitimer(ITIMER_REAL, &off, NULL);
    printf("setitimer 10 ms: 5 signals in %ld ms\n", (b - a) / 1000000);
    check("setitimer periodic", alarms >= 5 && b - a >= 45000000L && b - a < 200000000L &&
          cur.it_interval.tv_usec == 10000);
    // A signal ends a sleep early: EINTR and the time left
    struct itimerval once = {{0, 0}, {0, 20000}};
    setitimer(ITIMER_REAL, &once, NULL);
    struct timespec longsleep = {2, 0}, rem = {0, 0};
    r = nanosleep(&longsleep, &rem);
    check("nanosleep interrupted: EINTR and the rest", r == -1 && errno == EINTR && rem.tv_sec >= 1);
    signal(SIGALRM, SIG_DFL);
    check("sched_yield", sched_yield() == 0);

    // CPU time of a child (getrusage RUSAGE_CHILDREN)
    struct rusage before, after;
    getrusage(RUSAGE_CHILDREN, &before);
    int status = 0;
    int pid = spawn(self, "busy 100", SPAWN_BACKGROUND);
    waitpid(pid, &status, 0);
    getrusage(RUSAGE_CHILDREN, &after);
    long u = (after.ru_utime.tv_sec - before.ru_utime.tv_sec) * 1000000L + (after.ru_utime.tv_usec - before.ru_utime.tv_usec);
    printf("child busy 100 ms: user %ld ms\n", u / 1000);
    check("getrusage RUSAGE_CHILDREN", u >= 40000);

    // Tickless: an idle second costs few timer interrupts
    read_text("/proc/timer", info, sizeof(info));
    long t0 = number_after(info, "timer interrupts") < 0 ? -1 : 0;
    long irq0 = number_after(info, "APIC id 0, ");
    long nmi0 = number_after(info, "Watchdog:        on, ");
    msleep(1000);
    read_text("/proc/timer", info, sizeof(info));
    long irq1 = number_after(info, "APIC id 0, ");
    long nmi1 = number_after(info, "Watchdog:        on, ");
    printf("timer interrupts in an idle second: %ld\n", irq1 - irq0);
    (void) t0;
    check("tickless when idle", !tickless || (irq1 - irq0 > 0 && irq1 - irq0 < 400));
    if(nmi0 >= 0)
        check("watchdog NMIs", nmi1 > nmi0);
    // Per-CPU data: the CPU that runs systest knows it is running it
    read_text("/proc/timer", info, sizeof(info));
    check("/proc/timer: CPUs, per-CPU current process", strstr_simple(info, "CPUs:") &&
          strstr_simple(info, "running systest"));
    read_text("/proc/interrupts", info, sizeof(info));
    check("/proc/interrupts", strstr_simple(info, "timer") && strstr_simple(info, "system calls"));
}

/*
 * mmap, munmap, mprotect, msync and /dev/fb
 */
#define MB (1024 * 1024)

// Runs fn in a child that catches SIGSEGV: its exit code (40 + SIGSEGV: it faulted)
static int in_child(void (*fn)(void *), void *arg) {
    int pid = fork();
    if(pid == 0) {
        signal(SIGSEGV, exit_on_signal);
        fn(arg);
        exit(0);
    }
    return fork_wait(pid);
}

static void touch_read(void *p) {
    volatile char c = *(volatile char *) p;
    (void) c;
}

static void touch_write(void *p) {
    *(volatile char *) p = 1;
}

#define EXEC_MAP ((void *) 0x200000000000UL)  // far from where mmap places its own

// The areas of /proc/self/maps inside [start, start + len) (the C library and the
// shared libraries have mappings of their own elsewhere)
static int count_maps(void *start, unsigned long len) {
    FILE *f = fopen("/proc/self/maps", "r");
    if(f == NULL)
        return -1;
    unsigned long from = (unsigned long) start, to = from + len;
    char line[256];
    int areas = 0;
    while(fgets(line, sizeof(line), f)) {
        unsigned long lo, hi;
        if(sscanf(line, "%lx-%lx", &lo, &hi) == 2 && lo < to && hi > from)
            areas++;
    }
    fclose(f);
    return areas;
}

static int file_is(char *path, char *want) {
    char buf[256];
    int fd = open(path, O_RDONLY);
    if(fd < 0)
        return 0;
    long n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if(n < 0)
        return 0;
    buf[n] = 0;
    return strcmp(buf, want) == 0;
}

static int file_is_big(char *path, char *want) {
    int n = strlen(want);
    char *buf = malloc(n + 2);
    int fd = open(path, O_RDONLY);
    long r = (fd >= 0) ? read(fd, buf, n + 1) : -1;
    close(fd);
    int ok = r == n && memcmp(buf, want, n) == 0;
    free(buf);
    return ok;
}

static int write_file(char *path, char *text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(fd < 0)
        return 0;
    long n = write(fd, text, strlen(text));
    close(fd);
    return n == (long) strlen(text);
}

// Isolate raw break changes from the parent libc allocator.
static void test_lazy_brk(void) {
    int pid = fork();
    if(pid == 0) {
        mx_memory_info_t before, reserved;
        mem_info(&before);
        char *base = raw_sbrk(8 * MB);
        if(base == (void *)-1)
            exit(1);
        mem_info(&reserved);
        volatile char *last = base + 8 * MB - 1;
        int ok = reserved.free_kb + 256 >= before.free_kb && *last == 0;
        *last = 42;
        // First touch by a kernel copy, then shrink and re-reserve.
        int fd[2];
        if(pipe(fd) < 0)
            exit(2);
        ok = ok && write(fd[1], "a", 1) == 1 &&
             read(fd[0], base + MB, 1) == 1 && base[MB] == 'a';
        close(fd[0]);
        close(fd[1]);
        // A child has a heap of its own to grow and to write
        int child = fork();
        if(child == 0) {
            char *more = raw_sbrk(MB);
            exit(more == base + 8 * MB && more[MB - 1] == 0 && *last == 42 && (*last = 1) == 1 ? 0 : 1);
        }
        ok = ok && fork_wait(child) == 0 && *last == 42 && raw_sbrk(0) == base + 8 * MB;
        ok = ok && raw_sbrk(-8 * MB) != (void *)-1 &&
             raw_sbrk(8 * MB) == base && *last == 0 && base[MB] == 0;
        exit(ok ? 0 : 3);
    }
    check("brk: lazy pages, kernel first touch, fork and zero after shrink", pid > 0 && fork_wait(pid) == 0);
}

static void test_mmap(char *self) {
    test_lazy_brk();
    mx_memory_info_t s0, s1, s2;
    // Anonymous private memory: pages come on the first touch
    mem_info(&s0);
    char *p = mmap(NULL, 8 * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mem_info(&s1);
    check("mmap anonymous 8MB", p != MAP_FAILED && (unsigned long) p >= 0x100000000000UL &&
          ((unsigned long) p & 4095) == 0);
    check("mmap: pages given on the first touch", s0.free_kb - s1.free_kb < 256);
    if(p == MAP_FAILED)
        return;
    int zero = 1;
    for(int i = 0; i < 8 * MB; i += 4096)
        zero &= p[i] == 0;
    check("mmap: anonymous memory is zeroed", zero);
    for(int i = 0; i < 8 * MB; i += 512)
        p[i] = (char) (i >> 9);
    int same = 1;
    for(int i = 0; i < 8 * MB; i += 512)
        same &= p[i] == (char) (i >> 9);
    mem_info(&s2);
    check("mmap: write and read 8MB", same && s0.free_kb - s2.free_kb >= 8 * 1024);
    static char st[1024];
    read_text("/proc/self/status", st, sizeof(st));
    check("/proc/self/maps, status Mapped: the touched pages",
          count_maps(p, 8 * MB) == 1 && number_after(st, "Mapped:") >= 8 * 1024);
    check("munmap", munmap(p, 8 * MB) == 0);
    mem_settled(&s0, &s2);
    check("munmap gives the memory back", nothing_lost(&s0, &s2));
    check("access after munmap: SIGSEGV", in_child(touch_read, p) == 40 + SIGSEGV);
    
    // The two ends of a mapping without its middle: the middle's memory is free,
    // fork copies each end
    mem_settled(&s0, &s0);
    p = mmap(NULL, 8 * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(p, 'm', 8 * MB);
    p[0] = 'a';
    p[8 * MB - 1] = 'z';
    munmap(p + MB, 6 * MB);
    mem_info(&s1);
    check("munmap of the middle gives its memory back", s0.free_kb - s1.free_kb < 3 * 1024);
    int child = fork();
    if(child == 0) {
        int ok = p[0] == 'a' && p[MB - 1] == 'm' && p[7 * MB] == 'm' && p[8 * MB - 1] == 'z';
        p[0] = p[7 * MB] = 'c';
        exit(ok && p[0] == 'c' && p[1] == 'm' && p[7 * MB] == 'c' ? 0 : 1);
    }
    p[8 * MB - 1] = 'y';
    check("fork copies the parts of a mapping", fork_wait(child) == 0 && p[0] == 'a' && p[7 * MB] == 'm' &&
          p[8 * MB - 1] == 'y');
    munmap(p, 8 * MB);

    // A system call writes into a page not touched yet
    p = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    write_file("/tmp/mmap.txt", "hello mmap");
    int fd = open("/tmp/mmap.txt", O_RDONLY);
    check("read() into a new mapping", p != MAP_FAILED && fd >= 0 && read(fd, p + 4096, 100) == 10 &&
          strncmp(p + 4096, "hello mmap", 10) == 0);
    close(fd);
    // Rights
    check("mprotect PROT_READ", mprotect(p, 3 * 4096, PROT_READ) == 0 && p[4096] == 'h');
    check("write to a read only mapping: SIGSEGV", in_child(touch_write, p + 4096) == 40 + SIGSEGV);
    check("read() into a read only mapping: EFAULT", (fd = open("/tmp/mmap.txt", O_RDONLY)) >= 0 &&
          read(fd, p, 10) == -1 && errno == EFAULT);
    close(fd);
    check("mprotect PROT_NONE: no access", mprotect(p, 4096, PROT_NONE) == 0 &&
          in_child(touch_read, p) == 40 + SIGSEGV && count_maps(p, 3 * 4096) == 2);
    check("mprotect back to read/write", mprotect(p, 3 * 4096, PROT_READ | PROT_WRITE) == 0 &&
          (p[0] = 'a') == 'a' && p[4096] == 'h' && count_maps(p, 3 * 4096) == 2);
    // A hole in the middle
    p[2 * 4096] = 'c';
    check("munmap of the middle page", munmap(p + 4096, 4096) == 0 && p[0] == 'a' && p[2 * 4096] == 'c' &&
          in_child(touch_read, p + 4096) == 40 + SIGSEGV && count_maps(p, 3 * 4096) == 2);
    check("mprotect over a hole: ENOMEM", mprotect(p, 3 * 4096, PROT_READ) == -1 && errno == ENOMEM);
    munmap(p, 3 * 4096);
    check("munmap of everything", count_maps(p, 3 * 4096) == 0);
    
    // MAP_FIXED
    char *want = (char *) 0x200000000000UL;
    p = mmap(want, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    check("MAP_FIXED", p == want && (p[0] = 5) == 5);
    char *q = mmap(want, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    check("MAP_FIXED replaces a mapping", q == want && q[0] == 0 && count_maps(want, 4096) == 1);
    munmap(want, 4096);
    
    // Many areas: malloc makes one of every big block
    void *many[1000];
    int got = 0;
    while(got < 1000 && (many[got] = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) != MAP_FAILED)
        *(char *) many[got++] = 1;
    check("mmap 1000 areas", got == 1000);
    while(got > 0)
        munmap(many[--got], 4096);
    // The program's own memory: areas like the others
    static char own[2 * 4096];
    char *page = (char *) (((unsigned long) own + 4095) & ~4095UL);
    page[0] = 'o';
    check("the program's data and stack in /proc/self/maps, mprotect there",
          count_maps(page, 1) == 1 && count_maps(&got, 1) == 1 && mprotect(page, 4096, PROT_READ) == 0 &&
          count_maps(page, 1) == 1 && page[0] == 'o' && mprotect(page, 4096, PROT_READ | PROT_WRITE) == 0 &&
          (page[0] = 'k') == 'k');

    // Errors
    check("mmap length 0: EINVAL", mmap(NULL, 0, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED &&
          errno == EINVAL);
    check("mmap neither shared nor private: EINVAL", mmap(NULL, 4096, PROT_READ, MAP_ANONYMOUS, -1, 0) == MAP_FAILED &&
          errno == EINVAL);
    check("MAP_FIXED over the program: EINVAL",
          mmap((void *) 0x800000, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED &&
          errno == EINVAL);
    check("mmap a bad descriptor: EBADF", mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, 15, 0) == MAP_FAILED &&
          errno == EBADF);
    int fds[2];
    pipe(fds);
    check("mmap a pipe: ENODEV", mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fds[0], 0) == MAP_FAILED &&
          errno == ENODEV);
    close(fds[0]);
    close(fds[1]);
    check("munmap unaligned: EINVAL", munmap((void *) 0x100000000001UL, 4096) == -1 && errno == EINVAL);
    check("ioctl on a file: ENOTTY", (fd = open("/tmp/mmap.txt", O_RDONLY)) >= 0 &&
          ioctl(fd, FBIOGET_INFO, NULL) == -1 && errno == ENOTTY);
    check("mmap file with an unaligned offset: EINVAL",
          mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 100) == MAP_FAILED && errno == EINVAL);
    check("shared writable mapping of a read only file: EACCES",
          mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EACCES);
    
    // Files
    p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    close(fd);
    check("mmap a file (private)", p != MAP_FAILED && strncmp(p, "hello mmap", 10) == 0 && p[10] == 0);
    if(p != MAP_FAILED) {
        p[0] = 'J';
        munmap(p, 4096);
    }
    check("private mapping: the file doesn't change", file_is("/tmp/mmap.txt", "hello mmap"));
    fd = open("/tmp/mmap.txt", O_RDWR);
    p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    check("mmap a file (shared)", p != MAP_FAILED && p[0] == 'h');
    if(p != MAP_FAILED) {
        p[0] = 'H';
        check("msync writes to the file", msync(p, 4096, MS_SYNC) == 0 && file_is("/tmp/mmap.txt", "Hello mmap"));
        p[6] = 'M';
        p[100] = 'x';       // after the end of the file: not written
        munmap(p, 4096);
        check("munmap writes to the file", file_is("/tmp/mmap.txt", "Hello Mmap"));
    }
    remove("/tmp/mmap.txt");
    // The same on the disk (FAT): a page written back in the middle of a cluster chain
    char *big = malloc(10000);
    memset(big, '.', 9999);
    big[9999] = 0;
    write_file("/mmapfat.txt", big);
    fd = open("/mmapfat.txt", O_RDWR);
    p = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if(p != MAP_FAILED) {
        p[5000] = 'F';
        munmap(p, 3 * 4096);
    }
    big[5000] = 'F';
    check("shared mapping of a file on FAT", p != MAP_FAILED && file_is_big("/mmapfat.txt", big));
    // Private mappings of a FAT file map the page cache's pages: a write copies
    // the page, a change of the file is seen by the next mapping
    static char mi[2048];
    read_text("/proc/meminfo", mi, sizeof(mi));
    long cached = number_after(mi, "PageCache:");
    fd = open("/mmapfat.txt", O_RDONLY);
    char *pa = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 4096);
    char *pb = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 4096);
    close(fd);
    read_text("/proc/meminfo", mi, sizeof(mi));
    if(pa != MAP_FAILED)
        pa[5000 - 4096] = 'P';
    check("private mappings of a FAT file: from the page cache, a write copies the page",
          pa != MAP_FAILED && pb != MAP_FAILED && number_after(mi, "PageCache:") >= cached + 4 &&
          pa[5000 - 4096] == 'P' && pb[5000 - 4096] == 'F' && file_is_big("/mmapfat.txt", big));
    write_file("/mmapfat.txt", "changed");
    fd = open("/mmapfat.txt", O_RDONLY);
    p = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    check("page cache: a written file is read again", p != MAP_FAILED && strcmp(p, "changed") == 0);
    munmap(p, 4096);
    munmap(pa, 4096);
    munmap(pb, 4096);
    remove("/mmapfat.txt");
    free(big);
    
    // fork: shared memory is shared, private memory is copied
    int *sh = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    int *pr = mmap(EXEC_MAP, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    *sh = 1;
    *pr = 1;
    int pid = fork();
    if(pid == 0) {
        *sh = 2;
        *pr = 2;
        exit(count_maps(sh, 4096) == 1 && count_maps(pr, 4096) == 1 ? 0 : 1);
    }
    check("fork keeps the mappings", fork_wait(pid) == 0);
    check("MAP_SHARED: the parent sees the child's write", *sh == 2);
    check("MAP_PRIVATE: the parent keeps its copy", *pr == 1);
    // exec: the new program has none of them
    pid = fork();
    if(pid == 0) {
        char *a[] = {self, "execmaps", NULL};
        execve(self, a, environ);
        exit(99);
    }
    check("exec removes the mappings", fork_wait(pid) == 0);
    munmap(sh, 4096);
    munmap(pr, 4096);
    
    // Nothing lost: mappings, fork, exit
    mem_info(&s0);
    for(int i = 0; i < 20; i++) {
        sh = mmap(NULL, 64 * 1024, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        pr = mmap(NULL, 64 * 1024, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        pr[0] = sh[0] = i;
        pid = fork();
        if(pid == 0) {
            sh[100] = pr[0];
            exit(0);        // without munmap
        }
        fork_wait(pid);
        munmap(sh, 64 * 1024);
        munmap(pr, 64 * 1024);
    }
    mem_settled(&s0, &s1);
    check("mmap + fork 20 times: no memory lost", nothing_lost(&s0, &s1));
}

static void fb_hold(void *arg) {
    (void) arg;
    int fd = open("/dev/fb", O_RDWR);
    fb_info_t info;
    if(fd < 0 || ioctl(fd, FBIOGET_INFO, &info) < 0)
        exit(1);
    char *s = mmap(NULL, info.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if(s == MAP_FAILED)
        exit(2);
    s[0] = s[0];
    exit(0);    // without close or munmap
}

static void test_fb() {
    if(path_type("/dev/fb") != STAT_FILE) {
        printf("/dev/fb: none (text mode), skipped\n");
        return;
    }
    fb_info_t info;
    int ro = open("/dev/fb", O_RDONLY);
    check("/dev/fb: FBIOGET_INFO", ro >= 0 && ioctl(ro, FBIOGET_INFO, &info) == 0 && info.width >= 320 &&
          info.height >= 200 && info.pitch >= info.width * info.bytes_per_pixel &&
          info.size >= (uint64_t) info.pitch * info.height && (info.size & 4095) == 0);
    printf("/dev/fb: %ux%u %u bpp, pitch %u\n", info.width, info.height, info.bpp, info.pitch);
    check("/dev/fb: bad pointer: EFAULT", ioctl(ro, FBIOGET_INFO, (void *) 0x10) == -1 && errno == EFAULT);
    check("/dev/fb: unknown request: ENOTTY", ioctl(ro, 0x1234, NULL) == -1 && errno == ENOTTY);
    check("/dev/fb: read only open can't map for writing",
          mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, ro, 0) == MAP_FAILED && errno == EACCES);
    int fd = open("/dev/fb", O_RDWR);
    check("/dev/fb: open for writing: the master", fd >= 0 && ioctl(fd, FBIO_IS_MASTER, NULL) == 1);
    // The master: the holder may open again (not the master), nobody else (EBUSY)
    int fd2 = open("/dev/fb", O_RDWR);
    check("/dev/fb: the master's holder opens again", fd2 >= 0 && ioctl(fd2, FBIO_IS_MASTER, NULL) == 0 &&
          ioctl(ro, FBIO_IS_MASTER, NULL) == 0);
    int other = fork();
    if(other == 0) {
        close(fd);
        close(fd2);
        exit(open("/dev/fb", O_RDWR) == -1 && errno == EBUSY ? 0 : 1);
    }
    check("/dev/fb: another program can't (EBUSY)", fork_wait(other) == 0);
    uint32_t zero = 0;
    check("/dev/fb: write() needs the master", write(fd2, &zero, 4) == -1 && errno == EBUSY &&
          write(ro, &zero, 4) == -1);
    check("FBIO_SET_MASTER moves the master", ioctl(fd2, FBIO_SET_MASTER, NULL) == 0 &&
          ioctl(fd2, FBIO_IS_MASTER, NULL) == 1 && ioctl(fd, FBIO_IS_MASTER, NULL) == 0 &&
          ioctl(ro, FBIO_SET_MASTER, NULL) == -1 && errno == EBADF);
    check("FBIO_DROP_MASTER only by the master", ioctl(fd, FBIO_DROP_MASTER, NULL) == -1 && errno == EINVAL &&
          ioctl(fd2, FBIO_DROP_MASTER, NULL) == 0 && ioctl(fd2, FBIO_IS_MASTER, NULL) == 0 &&
          ioctl(fd, FBIO_SET_MASTER, NULL) == 0 && ioctl(fd, FBIO_IS_MASTER, NULL) == 1);
    close(fd2);
    check("/dev/fb: map past the end: EINVAL",
          mmap(NULL, info.size + 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EINVAL);
    uint8_t *s = mmap(NULL, info.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("/dev/fb: mmap", s != MAP_FAILED);
    if(s == MAP_FAILED)
        return;
    // A pixel written through the mapping is in the framebuffer
    uint32_t pix = 0x00A5C3E1 & ((info.bpp >= 24) ? 0xFFFFFF : 0x7FFF);
    uint64_t at = (uint64_t) 10 * info.pitch + 10 * info.bytes_per_pixel;
    memcpy(s + at, &pix, info.bytes_per_pixel >= 3 ? 3 : 2);
    uint32_t back = 0;
    lseek(ro, at, SEEK_SET);
    check("/dev/fb: mmap and read() see the same pixel", read(ro, &back, info.bytes_per_pixel >= 3 ? 3 : 2) > 0 &&
          back == pix);
    close(fd);
    check("/dev/fb: the mapping keeps the screen", open("/dev/fb", O_RDWR) == -1 && errno == EBUSY);
    int pid = fork();
    if(pid == 0)
        exit(open("/dev/fb", O_RDWR) == -1 && errno == EBUSY ? 0 : 1);
    check("/dev/fb: the child shares the mapping", fork_wait(pid) == 0);
    munmap(s, info.size);
    fd = open("/dev/fb", O_RDWR);
    check("/dev/fb: munmap gives the screen back", fd >= 0);
    close(fd);
    check("/dev/fb: exit gives the screen back", in_child(fb_hold, NULL) == 0 &&
          (fd = open("/dev/fb", O_RDWR)) >= 0);
    close(fd);
    // Killed while it draws (stopped by the scheduler, not by exit)
    int ready[2];
    pipe(ready);
    pid = fork();
    if(pid == 0) {
        int f = open("/dev/fb", O_RDWR);
        char *m = mmap(NULL, info.size, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
        close(f);
        write(ready[1], "r", 1);
        while(m != MAP_FAILED)
            m[0] = m[1];
        exit(1);
    }
    char c;
    read(ready[0], &c, 1);
    close(ready[0]);
    close(ready[1]);
    int status = 0;
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    check("/dev/fb: a killed program gives the screen back", WIFSIGNALED(status) &&
          (fd = open("/dev/fb", O_RDWR)) >= 0);
    close(fd);
    close(ro);
}

static int dir_has(char *dir, char *name, int is_dir) {
    int t = dir_type_of(dir, name);
    return t >= 0 && (t == DT_DIR) == is_dir;
}

static volatile int alarm_hit = 0;
static void input_alarm(int sig) {
    (void) sig;
    alarm_hit = 1;
}

/*
 * Input devices: channels from mx_input_connect (no /dev/input), injection,
 * GET_INFO, lost events, waiting
 */
#define EV(t, c, v) { 0, (t), (c), (v), 0, 0 }
#define INJECT(h, ...) do { \
        input_event_t _g[] = { __VA_ARGS__ }; \
        input_inject((h), _g, (int) (sizeof(_g) / sizeof(_g[0]))); \
    } while(0)

// The next message of an input channel within ms: 1, 0 none, -1 gone
static int in_wait(mx_handle_t h, input_msg_t *m, int ms) {
    unsigned long end = ticks() + ms;
    while(1) {
        int r = input_read(h, m);
        if(r != 0)
            return r;
        long left = (long) (end - ticks());
        if(left <= 0)
            return 0;
        mx_object_wait_one(h, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, MX_MSEC(left), NULL);
    }
}

// The next EVENTS message (INFO skipped) within ms: 1, else 0
static int in_events(mx_handle_t h, input_msg_t *m, int ms) {
    unsigned long end = ticks() + ms;
    while(ticks() < end)
        if(in_wait(h, m, (int) (end - ticks())) == 1 && m->type == INPUT_MSG_EVENTS)
            return 1;
    return 0;
}

static int has_syn_dropped(input_msg_t *m) {
    for(uint32_t i = 0; m->type == INPUT_MSG_EVENTS && i < m->count; i++)
        if(m->ev[i].type == EV_SYN && m->ev[i].code == SYN_DROPPED)
            return 1;
    return 0;
}

static void test_input() {
    static input_msg_t m;
    check("input: no /dev/input (the devices are channels)", path_type("/dev/input") == STAT_NONE);
    mx_handle_t kb = MX_HANDLE_INVALID, ms = MX_HANDLE_INVALID, w = MX_HANDLE_INVALID, x;
    check("input: the keyboard, its INFO first", mx_input_connect(MX_INPUT_KEYBOARD, 0, &kb) == MX_OK &&
          in_wait(kb, &m, 500) == 1 && m.type == INPUT_MSG_INFO && m.info.type == INPUT_TYPE_KEYBOARD &&
          m.info.name[0]);
    check("input: the mouse, INFO with the pointer", mx_input_connect(MX_INPUT_MOUSE, 0, &ms) == MX_OK &&
          in_wait(ms, &m, 500) == 1 && m.type == INPUT_MSG_INFO && m.info.type == INPUT_TYPE_MOUSE &&
          m.info.x >= 0 && m.info.y >= 0 && m.info.readers >= 1);
    printf("mouse: %s, wheel %u\n", m.info.name, m.info.has_wheel);
    check("input: no such device, bad options, bad pointer", mx_input_connect(INPUT_DEVS, 0, &x) == MX_ERR_NOT_FOUND &&
          mx_input_connect(MX_INPUT_MOUSE, 1, &x) == MX_ERR_INVALID_ARGS &&
          syscall(SYS_INPUT_CONNECT, MX_INPUT_MOUSE, 0, 0x10, 0, 0) == -1 && errno == EFAULT);
    check("input: nothing queued", input_read(ms, &m) == 0);

    // Injected: one group, to every connection, stamped now
    mx_input_connect(MX_INPUT_MOUSE, 0, &w);
    in_wait(w, &m, 500);
    input_event_t g[3] = { EV(EV_REL, REL_X, 5), EV(EV_REL, REL_Y, -3), EV(EV_SYN, SYN_REPORT, 0) };
    int ok = input_inject(w, g, 3) == 0;
    check("input: inject events, another connection gets them", ok && in_wait(ms, &m, 1000) == 1 &&
          m.type == INPUT_MSG_EVENTS && m.count == 3 && m.ev[0].type == EV_REL && m.ev[0].code == REL_X &&
          m.ev[0].value == 5 && m.ev[1].code == REL_Y && m.ev[1].value == -3 && m.ev[2].type == EV_SYN &&
          m.ev[0].time_ns > 0 && m.ev[2].time_ns >= m.ev[0].time_ns);
    check("input: ... and so does the one that injected", in_wait(w, &m, 1000) == 1 && m.count == 3);
    uint32_t bad[2] = { INPUT_MSG_EVENTS, 2 };
    check("input: a bad message: EINVAL", mx_channel_write(w, bad, sizeof(bad), NULL, 0) == MX_ERR_INVALID_ARGS &&
          mx_channel_write(w, bad, 3, NULL, 0) == MX_ERR_INVALID_ARGS && input_inject(w, g, 65) == -1);
    mx_handle_t evh = MX_HANDLE_INVALID;
    mx_event_create(0, &evh);
    input_msg_t *im = &m;
    im->type = INPUT_MSG_EVENTS;
    im->count = 1;
    im->ev[0] = g[2];
    check("input: a handle in the message: refused, kept", mx_channel_write(w, im, INPUT_MSG_SIZE(1), &evh, 1) ==
          MX_ERR_INVALID_ARGS && mx_handle_close(evh) == MX_OK);
    check("input: GET_INFO is answered", input_get_info(ms) == 0 && in_wait(ms, &m, 500) == 1 &&
          m.type == INPUT_MSG_INFO && m.info.type == INPUT_TYPE_MOUSE);
    mx_handle_t ro = MX_HANDLE_INVALID;
    check("input: without WRITE it can't inject", mx_handle_replace(ms, MX_RIGHT_READ | MX_RIGHT_WAIT, &ro) == MX_OK &&
          input_inject(ro, g, 3) == -1 && errno == EACCES);
    ms = ro;

    // Lost events: a reader that doesn't read gets SYN_DROPPED in front of what fits again
    input_event_t big[INPUT_MSG_MAX_EVENTS];
    for(int i = 0; i < INPUT_MSG_MAX_EVENTS; i++) {
        input_event_t e = EV(EV_REL, REL_X, 1);
        big[i] = e;
    }
    for(int i = 0; i < 300; i++)
        input_inject(w, big, INPUT_MSG_MAX_EVENTS);
    msleep(200);
    int msgs = 0, dropped = 0;
    while(input_read(ms, &m) == 1) {
        msgs++;
        dropped |= has_syn_dropped(&m);
    }
    while(input_read(w, &m) == 1)
        ;
    input_inject(w, g, 3);
    for(int i = 0; i < 2 && !dropped && in_wait(ms, &m, 1000) == 1; i++)
        dropped |= has_syn_dropped(&m);
    check("input: a slow reader: at most 256 messages queued, then SYN_DROPPED", msgs <= 256 && msgs > 0 && dropped);
    while(in_wait(ms, &m, 100) == 1)
        ;

    // A wait wakes on an event (from a child, with a connection of its own)
    int pid = fork();
    if(pid == 0) {
        msleep(100);
        mx_handle_t k;
        if(mx_input_connect(MX_INPUT_KEYBOARD, 0, &k) != MX_OK)
            exit(1);
        input_event_t a[2] = { { 0, EV_KEY, KC_A, 1, 'a', 0 }, EV(EV_SYN, SYN_REPORT, 0) };
        exit(input_inject(k, a, 2) == 0 ? 0 : 1);
    }
    unsigned long t0 = ticks();
    mx_status_t st = mx_object_wait_one(kb, MX_SIGNAL_READABLE, MX_SEC(3), NULL);
    unsigned long dt = ticks() - t0;
    check("input: a wait wakes on an event", st == MX_OK && input_read(kb, &m) == 1 && m.type == INPUT_MSG_EVENTS &&
          m.ev[0].type == EV_KEY && m.ev[0].code == KC_A && m.ev[0].value == 1 && m.ev[0].ch == 'a' &&
          dt >= 50 && dt < 1000);
    fork_wait(pid);

    // Closed connections are dropped: the device counts its readers
    mx_handle_close(w);
    msleep(50);
    check("input: a closed connection is gone", mx_input_connect(MX_INPUT_MOUSE, 0, &x) == MX_OK &&
          in_wait(x, &m, 500) == 1 && m.type == INPUT_MSG_INFO && m.info.readers == 2);
    mx_handle_close(x);
    mx_handle_close(kb);
    mx_handle_close(ms);
    msleep(50);

    // Nothing lost
    mx_memory_info_t s0, s1;
    mem_info(&s0);
    for(int i = 0; i < 50; i++) {
        if(mx_input_connect(i & 1 ? MX_INPUT_MOUSE : MX_INPUT_KEYBOARD, 0, &x) == MX_OK) {
            input_inject(x, &g[2], 1);
            mx_handle_close(x);
        }
    }
    msleep(100);
    mem_settled(&s0, &s1);
    check("input: connect/close 50 times, no memory lost", nothing_lost(&s0, &s1));
}

/*
 * poll, fcntl (O_NONBLOCK, FD_CLOEXEC), shared memory, local sockets
 */
static int poll1(int fd, int events, int timeout) {
    struct pollfd p = { fd, (short) events, 0 };
    int r = poll(&p, 1, timeout);
    return r == 1 ? p.revents : r;
}

static void test_poll(char *self) {
    int p[2];
    char buf[64];
    write_file("/tmp/poll.txt", "poll");
    pipe(p);
    struct pollfd pf[2] = { { p[0], POLLIN, 0 }, { p[1], POLLOUT, 0 } };
    check("poll: empty pipe, only the write end is ready", poll(pf, 2, 0) == 1 && pf[0].revents == 0 &&
          (pf[1].revents & POLLOUT));
    write(p[1], "x", 1);
    check("poll: data makes the read end ready", (poll1(p[0], POLLIN, 0) & POLLIN) != 0);
    read(p[0], buf, 1);
    unsigned long t0 = ticks();
    int r = poll(pf, 1, 150);
    unsigned long dt = ticks() - t0;
    check("poll: timeout 150 ms", r == 0 && dt >= 140 && dt < 700);
    int pid = fork();
    if(pid == 0) {
        msleep(100);
        write(p[1], "y", 1);
        exit(0);
    }
    t0 = ticks();
    r = poll(pf, 1, 5000);
    dt = ticks() - t0;
    check("poll: wakes when a child writes", r == 1 && (pf[0].revents & POLLIN) && dt >= 50 && dt < 2000);
    fork_wait(pid);
    read(p[0], buf, 1);
    close(p[1]);
    check("poll: closed write end gives POLLHUP", (poll1(p[0], POLLIN, 0) & POLLHUP) != 0 &&
          read(p[0], buf, 1) == 0);
    close(p[0]);
    struct pollfd bad[2] = { { 60, POLLIN, 0 }, { -1, POLLIN, 0 } };
    check("poll: bad descriptor POLLNVAL, negative one ignored", poll(bad, 2, 0) == 1 &&
          bad[0].revents == POLLNVAL && bad[1].revents == 0);
    check("poll: too many entries EINVAL, bad pointer EFAULT", poll(bad, 1000, 0) == -1 && errno == EINVAL &&
          poll((struct pollfd *) 0x100000, 1, 0) == -1 && errno == EFAULT);
    pipe(p);
    signal(SIGALRM, input_alarm);
    alarm_hit = 0;
    alarm_ms(100);
    r = poll1(p[0], POLLIN, -1);
    check("poll: a signal interrupts it (EINTR)", r == -1 && errno == EINTR && alarm_hit);
    signal(SIGALRM, SIG_DFL);
    int f = open("/tmp/poll.txt", O_RDONLY);
    check("poll: a file is always ready", (poll1(f, POLLIN | POLLOUT, 0) & POLLIN) != 0);
    close(f);
    // fcntl
    check("fcntl F_GETFL of a pipe", (fcntl(p[0], F_GETFL) & O_ACCMODE) == O_RDONLY &&
          (fcntl(p[1], F_GETFL) & O_ACCMODE) == O_WRONLY);
    check("O_NONBLOCK: an empty pipe gives EAGAIN", fcntl(p[0], F_SETFL, O_NONBLOCK) == 0 &&
          (fcntl(p[0], F_GETFL) & O_NONBLOCK) && read(p[0], buf, 1) == -1 && errno == EAGAIN);
    fcntl(p[1], F_SETFL, O_NONBLOCK);
    long total = 0, n;
    while((n = write(p[1], buf, sizeof(buf))) > 0)
        total += n;
    check("O_NONBLOCK: a full pipe gives EAGAIN", n == -1 && errno == EAGAIN && total == 4096 &&
          poll1(p[1], POLLOUT, 0) == 0);
    close(p[0]);
    close(p[1]);
    check("fcntl on a bad descriptor: EBADF", fcntl(50, F_GETFD) == -1 && errno == EBADF);

    f = open("/tmp/poll.txt", O_RDONLY);
    int d = dup(f);
    check("FD_CLOEXEC: set and read back, dup doesn't copy it", fcntl(f, F_GETFD) == 0 &&
          fcntl(f, F_SETFD, FD_CLOEXEC) == 0 && fcntl(f, F_GETFD) == FD_CLOEXEC && fcntl(d, F_GETFD) == 0);
    int d2 = fcntl(f, F_DUPFD, 20);
    int d3 = fcntl(f, F_DUPFD_CLOEXEC, 20);
    check("F_DUPFD, F_DUPFD_CLOEXEC", d2 == 20 && d3 == 21 && fcntl(d2, F_GETFD) == 0 &&
          fcntl(d3, F_GETFD) == FD_CLOEXEC);
    pid = fork();
    if(pid == 0) {
        char a1[12], a2[12];
        snprintf(a1, sizeof(a1), "%d", f);
        snprintf(a2, sizeof(a2), "%d", d);
        char *a[] = {self, "execfds", a1, a2, NULL};
        execve(self, a, environ);
        exit(99);
    }
    check("FD_CLOEXEC: exec closes it, keeps the others", fork_wait(pid) == 0);
    close(f);
    close(d);
    close(d2);
    close(d3);
    // 64 descriptors per process
    int fds[70], k = 0;
    while(k < 70 && (fds[k] = open("/tmp/poll.txt", O_RDONLY)) >= 0)
        k++;
    check("64 descriptors, then EMFILE", k >= 58 && k < 64 && errno == EMFILE && fds[k - 1] == 63);
    while(k > 0)
        close(fds[--k]);
    remove("/tmp/poll.txt");
}

static void test_shm(char *self) {
    (void) self;
    mx_memory_info_t s0, s1;
    mem_info(&s0);
    check("/dev/shm is a tmpfs", path_type("/dev/shm") == STAT_DIR && dir_has("/dev", "shm", 1));
    shm_unlink("/systest");
    int fd = shm_open("/systest", O_CREAT | O_RDWR, 0600);
    check("shm_open creates /dev/shm/systest", fd >= 0 && dir_has("/dev/shm", "systest", 0) &&
          fcntl(fd, F_GETFD) == FD_CLOEXEC);
    check("shm_open O_EXCL of an existing one: EEXIST",
          shm_open("/systest", O_CREAT | O_EXCL | O_RDWR, 0600) == -1 && errno == EEXIST);
    check("ftruncate to 3 pages", ftruncate(fd, 3 * 4096) == 0);
    char *a = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    int fd2 = shm_open("/systest", O_RDWR, 0);
    char *b = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd2, 0);
    check("mmap it twice", a != MAP_FAILED && b != MAP_FAILED && a != b && a[0] == 0 && b[8191] == 0);
    if(a == MAP_FAILED || b == MAP_FAILED)
        return;
    strcpy(a + 4096, "shared page");
    check("a write through one mapping is in the other at once", strcmp(b + 4096, "shared page") == 0);
    lseek(fd2, 4096, 0);
    char buf[32];
    memset(buf, 0, sizeof(buf));
    check("and read() of the file sees it", read(fd2, buf, 11) == 11 && strcmp(buf, "shared page") == 0);
    int pid = fork();
    if(pid == 0) {
        // Another process: opens it by name
        int f = shm_open("/systest", O_RDWR, 0);
        char *c = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
        if(c == MAP_FAILED || strcmp(c + 4096, "shared page") != 0)
            exit(1);
        strcpy(c + 2 * 4096, "from the child");
        exit(0);
    }
    check("another process writes to it", fork_wait(pid) == 0 && strcmp(a + 2 * 4096, "from the child") == 0);
    char *c4 = mmap(NULL, 4 * 4096, PROT_READ, MAP_SHARED, fd2, 0);
    check("mmap past the end: the page after it faults", c4 != MAP_FAILED && c4[4096] == 's' &&
          in_child(touch_read, c4 + 3 * 4096) == 40 + SIGSEGV);
    munmap(c4, 4 * 4096);
    check("ftruncate of a read only file: EINVAL", (pid = shm_open("/systest", O_RDONLY, 0)) >= 0 &&
          ftruncate(pid, 0) == -1 && errno == EINVAL);
    close(pid);
    // Deleted while open and mapped: the data stays until the last user
    check("shm_unlink while mapped", shm_unlink("/systest") == 0 && !dir_has("/dev/shm", "systest", 0) &&
          strcmp(a + 4096, "shared page") == 0);
    close(fd);
    close(fd2);
    a[0] = 'z';
    check("the mapping works after unlink and close", a[0] == 'z' && b[0] == 'z');
    munmap(a, 3 * 4096);
    munmap(b, 3 * 4096);
    mem_settled(&s0, &s1);
    check("shm: everything freed after the last munmap", s1.free_kb >= s0.free_kb);

    // memfd: no name, shared by sending the descriptor (or by fork)
    mem_info(&s0);
    fd = memfd_create("buf", MFD_CLOEXEC);
    check("memfd_create", fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC && ftruncate(fd, 8192) == 0);
    a = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    pid = fork();
    if(pid == 0) {
        a[5000] = 42;
        exit(0);
    }
    fork_wait(pid);
    check("memfd: a child's write is seen", a != MAP_FAILED && a[5000] == 42);
    // Not in /dev/shm
    check("memfd: no file left in /dev/shm", dir_count("/dev/shm") == 0);
    close(fd);
    munmap(a, 8192);
    mem_settled(&s0, &s1);
    check("memfd: freed with the last user", s1.free_kb >= s0.free_kb);
}

static struct sockaddr_un sun_of(char *path) {
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, path);
    return a;
}

// Data with descriptors: sendmsg with one SCM_RIGHTS block (the kernel takes at most 8)
#define FDS_ROOM 16
static long send_fds(int fd, const void *buf, size_t len, const int *fds, int nfds) {
    union {
        struct cmsghdr c;
        char space[CMSG_SPACE(FDS_ROOM * sizeof(int))];
    } ctl;
    memset(&ctl, 0, sizeof(ctl));
    struct iovec iov = { (void *) buf, len };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = &ctl,
                        .msg_controllen = CMSG_SPACE(nfds * sizeof(int)) };
    ctl.c.cmsg_len = CMSG_LEN(nfds * sizeof(int));
    ctl.c.cmsg_level = SOL_SOCKET;
    ctl.c.cmsg_type = SCM_RIGHTS;
    memcpy(CMSG_DATA(&ctl.c), fds, nfds * sizeof(int));
    return sendmsg(fd, &m, 0);
}

// *nfds in: room in fds, out: the descriptors received with the data
static long recv_fds(int fd, void *buf, size_t len, int *fds, int *nfds) {
    union {
        struct cmsghdr c;
        char space[CMSG_SPACE(FDS_ROOM * sizeof(int))];
    } ctl;
    struct iovec iov = { buf, len };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = &ctl,
                        .msg_controllen = CMSG_SPACE(*nfds * sizeof(int)) };
    long r = recvmsg(fd, &m, 0);
    *nfds = 0;
    struct cmsghdr *c = r < 0 ? NULL : CMSG_FIRSTHDR(&m);
    if(c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
        *nfds = (int) ((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        memcpy(fds, CMSG_DATA(c), *nfds * sizeof(int));
    }
    return r;
}

static void test_sockets() {
    mx_memory_info_t s0, s1;
    char buf[256];
    int sv[2];
    // The first socket mounts the kernel's socket filesystem (kept): before the count
    if(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
        close(sv[0]);
        close(sv[1]);
    }
    mem_info(&s0);
    check("socketpair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 && sv[0] >= 0 && sv[1] > sv[0]);
    check("socketpair: both ways", write(sv[0], "ping", 4) == 4 && read(sv[1], buf, sizeof(buf)) == 4 &&
          strncmp(buf, "ping", 4) == 0 && send(sv[1], "pong", 4, 0) == 4 && recv(sv[0], buf, 4, 0) == 4 &&
          strncmp(buf, "pong", 4) == 0);
    check("socket: poll POLLIN / POLLOUT", poll1(sv[0], POLLIN | POLLOUT, 0) == POLLOUT &&
          write(sv[1], "x", 1) == 1 && (poll1(sv[0], POLLIN, 0) & POLLIN));
    read(sv[0], buf, 1);
    check("socket: MSG_DONTWAIT on nothing: EAGAIN", recv(sv[0], buf, 1, MSG_DONTWAIT) == -1 && errno == EAGAIN);
    // Fill: 64KB buffered
    fcntl(sv[0], F_SETFL, O_NONBLOCK);
    long total = 0, n;
    char big[4096];
    memset(big, 'b', sizeof(big));
    while((n = write(sv[0], big, sizeof(big))) > 0)
        total += n;
    check("socket: 64KB buffered, then EAGAIN", n == -1 && errno == EAGAIN && total == 65536 &&
          poll1(sv[0], POLLOUT, 0) == 0);
    while(read(sv[1], big, sizeof(big)) == sizeof(big) && (total -= sizeof(big)) > 0)
        ;
    fcntl(sv[0], F_SETFL, 0);
    // Shutdown and close
    check("shutdown(SHUT_WR): the other side reads the end", shutdown(sv[0], SHUT_WR) == 0 &&
          read(sv[1], buf, 1) == 0 && write(sv[1], "z", 1) == 1 && read(sv[0], buf, 1) == 1);
    close(sv[1]);
    signal(SIGPIPE, SIG_IGN);
    check("socket: peer closed: read 0, write EPIPE, POLLHUP", read(sv[0], buf, 1) == 0 &&
          (poll1(sv[0], POLLIN, 0) & POLLHUP) && send(sv[0], "a", 1, MSG_NOSIGNAL) == -1 && errno == EPIPE);
    signal(SIGPIPE, SIG_DFL);
    close(sv[0]);

    // A server with a name
    struct sockaddr_un addr = sun_of("/tmp/systest.sock");
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    check("socket, bind, listen", srv >= 0 && bind(srv, (struct sockaddr *) &addr, sizeof(addr)) == 0 &&
          listen(srv, 2) == 0);
    int other = socket(AF_UNIX, SOCK_STREAM, 0);
    check("bind of a taken name: EADDRINUSE", bind(other, (struct sockaddr *) &addr, sizeof(addr)) == -1 &&
          errno == EADDRINUSE);
    struct sockaddr_un none = sun_of("/tmp/nobody.sock");
    check("connect to nobody: ECONNREFUSED", connect(other, (struct sockaddr *) &none, sizeof(none)) == -1 &&
          errno == ECONNREFUSED);
    close(other);
    check("socket of another family: EAFNOSUPPORT", socket(10, SOCK_STREAM, 0) == -1 && errno == EAFNOSUPPORT);
    check("socket calls on a file: ENOTSOCK", listen(0, 1) == -1 && errno == ENOTSOCK);
    check("accept with nobody waiting (non-blocking): EAGAIN", fcntl(srv, F_SETFL, O_NONBLOCK) == 0 &&
          accept(srv, NULL, NULL) == -1 && errno == EAGAIN && poll1(srv, POLLIN, 0) == 0);
    fcntl(srv, F_SETFL, 0);
    // A client in another process: connects (relative name), sends, waits for the answer
    int pid = fork();
    if(pid == 0) {
        chdir("/tmp");
        struct sockaddr_un rel = sun_of("systest.sock");
        int c = socket(AF_UNIX, SOCK_STREAM, 0);
        if(c < 0 || connect(c, (struct sockaddr *) &rel, sizeof(rel)) < 0)
            exit(1);
        write(c, "hello server", 12);
        char b[32];
        long k = read(c, b, sizeof(b));
        exit(k == 5 && strncmp(b, "hi c1", 5) == 0 ? 0 : 2);
    }
    check("poll on the listener wakes on a connection", (poll1(srv, POLLIN, 3000) & POLLIN) != 0);
    int c1 = accept(srv, NULL, NULL);
    memset(buf, 0, sizeof(buf));
    check("accept, read the client's data", c1 >= 0 && read(c1, buf, sizeof(buf)) == 12 &&
          strcmp(buf, "hello server") == 0);
    write(c1, "hi c1", 5);
    check("the client got the answer", fork_wait(pid) == 0);
    check("client gone: the server reads the end", read(c1, buf, 1) == 0);
    close(c1);
    // Backlog: 2 waiting connections, the third is refused
    int q[3];
    for(int i = 0; i < 3; i++)
        q[i] = socket(AF_UNIX, SOCK_STREAM, 0);
    check("connect doesn't wait for accept; full queue: EAGAIN",
          connect(q[0], (struct sockaddr *) &addr, sizeof(addr)) == 0 &&
          connect(q[1], (struct sockaddr *) &addr, sizeof(addr)) == 0 &&
          connect(q[2], (struct sockaddr *) &addr, sizeof(addr)) == -1 && errno == EAGAIN &&
          connect(q[0], (struct sockaddr *) &addr, sizeof(addr)) == -1 && errno == EISCONN);
    write(q[1], "early", 5);
    close(srv);
    check("listener closed: queued clients see the end, the name is free",
          read(q[0], buf, 1) == 0 && (srv = socket(AF_UNIX, SOCK_STREAM, 0)) >= 0 &&
          bind(srv, (struct sockaddr *) &addr, sizeof(addr)) == 0);
    for(int i = 0; i < 3; i++)
        close(q[i]);
    listen(srv, 4);

    // Descriptors: a memfd and a pipe end travel with the data
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    connect(c, (struct sockaddr *) &addr, sizeof(addr));
    int s = accept(srv, NULL, NULL);
    int mfd = memfd_create("win", 0);
    ftruncate(mfd, 4096);
    char *win = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    strcpy(win, "pixels");
    int p[2];
    pipe(p);
    int give[2] = { mfd, p[1] };
    check("send_fds: data with 2 descriptors", send_fds(c, "AB", 2, give, 2) == 2);
    write(c, "CD", 2);
    close(mfd);
    close(p[1]);
    int got[4], ngot = 4;
    memset(buf, 0, sizeof(buf));
    long r = recv_fds(s, buf, sizeof(buf), got, &ngot);
    check("recv_fds: the read stops after the data they came with", r == 2 && strncmp(buf, "AB", 2) == 0 &&
          ngot == 2 && got[0] >= 0 && got[1] >= 0 && got[0] != got[1]);
    char *mine = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, got[0], 0);
    check("the received memfd maps the same pages", mine != MAP_FAILED && strcmp(mine, "pixels") == 0 &&
          (mine[0] = 'P') && win[0] == 'P');
    check("the received pipe end works", write(got[1], "!", 1) == 1 && read(p[0], buf, 1) == 1 && buf[0] == '!');
    close(got[1]);
    check("the sender's ends closed, the pipe ends with the last", read(p[0], buf, 1) == 0);
    close(p[0]);
    ngot = 4;
    check("the next read: data without descriptors", recv_fds(s, buf, sizeof(buf), got + 2, &ngot) == 2 &&
          ngot == 0 && strncmp(buf, "CD", 2) == 0);
    // sendmsg / recvmsg with SCM_RIGHTS
    union { struct cmsghdr h; char space[CMSG_SPACE(sizeof(int))]; } ctl;
    struct iovec iov[2] = { { "he", 2 }, { "llo", 3 } };
    struct msghdr m;
    memset(&m, 0, sizeof(m));
    m.msg_iov = iov;
    m.msg_iovlen = 2;
    m.msg_control = &ctl;
    m.msg_controllen = sizeof(ctl);
    ctl.h.cmsg_level = SOL_SOCKET;
    ctl.h.cmsg_type = SCM_RIGHTS;
    ctl.h.cmsg_len = CMSG_LEN(sizeof(int));
    *(int *) CMSG_DATA(&ctl.h) = got[0];
    check("sendmsg with SCM_RIGHTS", sendmsg(s, &m, 0) == 5);
    char r1[2], r2[8];
    struct iovec riov[2] = { { r1, 2 }, { r2, 8 } };
    union { struct cmsghdr h; char space[CMSG_SPACE(2 * sizeof(int))]; } rctl;
    memset(&m, 0, sizeof(m));
    m.msg_iov = riov;
    m.msg_iovlen = 2;
    m.msg_control = &rctl;
    m.msg_controllen = sizeof(rctl);
    r = recvmsg(c, &m, 0);
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    int rfd = h ? *(int *) CMSG_DATA(h) : -1;
    check("recvmsg: the data in the iovecs and the descriptor", r == 5 && strncmp(r1, "he", 2) == 0 &&
          strncmp(r2, "llo", 3) == 0 && h && h->cmsg_type == SCM_RIGHTS && h->cmsg_len == CMSG_LEN(sizeof(int)) &&
          m.msg_flags == 0 && rfd >= 0 && fcntl(rfd, F_GETFD) == 0);
    // A plain read of data that has descriptors closes them; no room: MSG_CTRUNC
    send_fds(s, "q", 1, &rfd, 1);
    check("a plain read of data with descriptors", read(c, buf, 10) == 1 && buf[0] == 'q');
    send_fds(s, "w", 1, &rfd, 1);
    memset(&m, 0, sizeof(m));
    riov[0].iov_len = 2;
    m.msg_iov = riov;
    m.msg_iovlen = 1;
    check("recvmsg without room for descriptors: MSG_CTRUNC", recvmsg(c, &m, 0) == 1 && (m.msg_flags & MSG_CTRUNC));
    check("send_fds: bad descriptor EBADF, too many EINVAL", send_fds(s, "x", 1, (int[]) {55}, 1) == -1 &&
          errno == EBADF && send_fds(s, "x", 1, got, 9) == -1 && errno == EINVAL);
    close(rfd);
    close(got[0]);
    munmap(win, 4096);
    munmap(mine, 4096);
    close(c);
    close(s);
    close(srv);
    mem_settled(&s0, &s1);
    check("sockets: everything freed", nothing_lost(&s0, &s1));
}

/*
 * Pseudo-terminals: line discipline, raw mode, sessions, signals, hangup
 */
static volatile int pty_got_int = 0, pty_got_winch = 0;
static void pty_on_int(int sig) {
    (void) sig;
    pty_got_int = 1;
}
static void pty_on_winch(int sig) {
    (void) sig;
    pty_got_winch = 1;
}

// Reads what is there now (non-blocking) into buf, as a string
/*
 * AF_INET over the loopback interface: UDP sockets, ping sockets, the
 * interface ioctls (the network card is tested by test/net-test.py)
 */
static struct sockaddr_in sin_of(const char *addr, int port) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, addr, &a.sin_addr);
    return a;
}

// TCP over lo: non-blocking connect, a transfer bigger than the windows,
// half close, RST when unread data is closed, a refused connect
static void test_tcp_lo() {
    enum { N = 300 * 1024 };
    static char out[N], in[N];
    for(int i = 0; i < N; i++)
        out[i] = (char) (i * 7 + i / 251);
    int l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in la = sin_of("127.0.0.1", 0), addr;
    socklen_t len = sizeof(addr);
    check("tcp: bind, listen", l >= 0 && bind(l, (struct sockaddr *) &la, sizeof(la)) == 0 &&
          listen(l, 4) == 0 && getsockname(l, (struct sockaddr *) &addr, &len) == 0 && addr.sin_port);
    int c = socket(AF_INET, SOCK_STREAM, 0);
    fcntl(c, F_SETFL, O_NONBLOCK);
    int r = connect(c, (struct sockaddr *) &addr, sizeof(addr));
    int err = -1;
    socklen_t elen = sizeof(err);
    check("tcp: non-blocking connect: EINPROGRESS, then POLLOUT and SO_ERROR 0",
          r == -1 && errno == EINPROGRESS && (poll1(c, POLLOUT, 3000) & POLLOUT) &&
          getsockopt(c, SOL_SOCKET, SO_ERROR, &err, &elen) == 0 && err == 0);
    int a = (poll1(l, POLLIN, 3000) & POLLIN) ? accept(l, NULL, NULL) : -1;
    int mss = 0;
    socklen_t mlen = sizeof(mss);
    check("tcp: accept, TCP_NODELAY, TCP_MAXSEG", a >= 0 &&
          setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &(int){1}, sizeof(int)) == 0 &&
          getsockopt(a, IPPROTO_TCP, TCP_MAXSEG, &mss, &mlen) == 0 && mss > 0);
    // The reader waits: both rings fill up, the sender gets EAGAIN
    long sent = 0, got = 0;
    int eagain = 0;
    time_t until = time(NULL) + 5;
    while(eagain < 20 && time(NULL) < until) {
        long n = send(c, out + sent, N - sent, 0);
        if(n > 0)
            sent += n;
        else if(n < 0 && errno == EAGAIN && ++eagain)
            usleep(20000);
        else
            break;
    }
    check("tcp: a reader that waits: the sender gets EAGAIN once both rings are full",
          eagain >= 20 && sent > 64 * 1024 && sent < N);
    // Then all of it, reading as it comes (the window opens again)
    until = time(NULL) + 20;
    while(got < N && time(NULL) < until) {
        if(sent < N) {
            long n = send(c, out + sent, N - sent, 0);
            if(n > 0)
                sent += n;
        }
        if(poll1(a, POLLIN, 1000) & POLLIN) {
            long n = recv(a, in + got, N - got, 0);
            if(n > 0)
                got += n;
        }
    }
    check("tcp: 300 KB through lo, the same bytes", got == N && memcmp(in, out, N) == 0);
    char buf[16];
    check("tcp: shutdown(SHUT_WR): the reader gets the end",
          shutdown(c, SHUT_WR) == 0 && (poll1(a, POLLIN, 3000) & POLLIN) && recv(a, buf, sizeof(buf), 0) == 0);
    check("tcp: the other way after a half close, then the end",
          send(a, "bye", 3, 0) == 3 && close(a) == 0 && (poll1(c, POLLIN, 3000) & POLLIN) &&
          recv(c, buf, sizeof(buf), 0) == 3 && memcmp(buf, "bye", 3) == 0 &&
          (poll1(c, POLLIN, 3000) & POLLIN) && recv(c, buf, sizeof(buf), 0) == 0);
    close(c);
    // Closing with unread data resets the connection (RFC 2525)
    c = socket(AF_INET, SOCK_STREAM, 0);
    a = -1;
    if(connect(c, (struct sockaddr *) &addr, sizeof(addr)) == 0 && (poll1(l, POLLIN, 3000) & POLLIN))
        a = accept(l, NULL, NULL);
    send(c, "unread", 6, 0);
    poll1(a, POLLIN, 3000);
    close(a);
    check("tcp: close with unread data: the peer gets ECONNRESET",
          (poll1(c, POLLIN, 3000) & POLLIN) && recv(c, buf, sizeof(buf), 0) == -1 && errno == ECONNRESET);
    close(c);
    close(l);
    c = socket(AF_INET, SOCK_STREAM, 0);
    check("tcp: connect to a closed port: ECONNREFUSED",
          connect(c, (struct sockaddr *) &addr, sizeof(addr)) == -1 && errno == ECONNREFUSED);
    close(c);
}

static void test_inet() {
    char buf[256];
    test_tcp_lo();

    // Interfaces
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    strcpy(r.ifr_name, "lo");
    check("SIOCGIFFLAGS lo: up, loopback, running", s >= 0 && ioctl(s, SIOCGIFFLAGS, &r) == 0 &&
          (r.ifr_flags & (IFF_UP | IFF_LOOPBACK | IFF_RUNNING)) == (IFF_UP | IFF_LOOPBACK | IFF_RUNNING));
    check("SIOCGIFADDR lo: 127.0.0.1", ioctl(s, SIOCGIFADDR, &r) == 0 &&
          ((struct sockaddr_in *) &r.ifr_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    // What if_nametoindex and if_indextoname are made of
    check("SIOCGIFINDEX / SIOCGIFNAME", ioctl(s, SIOCGIFINDEX, &r) == 0 && r.ifr_ifindex > 0 &&
          (r.ifr_name[0] = 0, ioctl(s, SIOCGIFNAME, &r)) == 0 && strcmp(r.ifr_name, "lo") == 0);
    strcpy(r.ifr_name, "nope0");
    check("ioctl on an unknown interface: ENODEV", ioctl(s, SIOCGIFFLAGS, &r) == -1 && errno == ENODEV);
    close(s);

    // UDP
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in la = sin_of("127.0.0.1", 0), got = {0};
    socklen_t len = sizeof(got);
    check("udp: bind port 0 picks a port", bind(a, (struct sockaddr *) &la, sizeof(la)) == 0 &&
          getsockname(a, (struct sockaddr *) &got, &len) == 0 && got.sin_port != 0 &&
          got.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    struct sockaddr_in aaddr = got;
    struct sockaddr_in taken = aaddr;
    check("udp: bind of a taken port: EADDRINUSE", bind(b, (struct sockaddr *) &taken, sizeof(taken)) == -1 &&
          errno == EADDRINUSE);
    check("udp: sendto over lo", sendto(b, "hello udp", 9, 0, (struct sockaddr *) &aaddr, sizeof(aaddr)) == 9);
    check("udp: poll wakes, FIONREAD = datagram size", (poll1(a, POLLIN, 2000) & POLLIN) &&
          ioctl(a, FIONREAD, &(int){0}) == 0);
    int avail = 0;
    ioctl(a, FIONREAD, &avail);
    check("udp: FIONREAD is 9", avail == 9);
    check("udp: MSG_PEEK leaves it", recv(a, buf, sizeof(buf), MSG_PEEK) == 9);
    struct sockaddr_in from;
    len = sizeof(from);
    memset(buf, 0, sizeof(buf));
    long n = recvfrom(a, buf, sizeof(buf), 0, (struct sockaddr *) &from, &len);
    struct sockaddr_in bname;
    socklen_t blen = sizeof(bname);
    getsockname(b, (struct sockaddr *) &bname, &blen);
    check("udp: recvfrom gets the data and the sender (autobound)", n == 9 && memcmp(buf, "hello udp", 9) == 0 &&
          from.sin_family == AF_INET && from.sin_port == bname.sin_port && bname.sin_port != 0 &&
          from.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    sendto(b, "0123456789", 10, 0, (struct sockaddr *) &aaddr, sizeof(aaddr));
    poll1(a, POLLIN, 2000);
    check("udp: short buffer truncates, MSG_TRUNC gives the real size", recv(a, buf, 4, MSG_TRUNC) == 10);
    check("udp: non-blocking recv with nothing: EAGAIN", recv(a, buf, sizeof(buf), MSG_DONTWAIT) == -1 &&
          errno == EAGAIN);
    struct timeval tv = {0, 100000};
    check("udp: SO_RCVTIMEO: EAGAIN after the timeout", setsockopt(a, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0 &&
          recv(a, buf, sizeof(buf), 0) == -1 && errno == EAGAIN);
    check("udp: connect, send, getpeername", connect(b, (struct sockaddr *) &aaddr, sizeof(aaddr)) == 0 &&
          send(b, "x", 1, 0) == 1 && (poll1(a, POLLIN, 2000) & POLLIN) && recv(a, buf, 1, 0) == 1 &&
          getpeername(b, (struct sockaddr *) &got, &(socklen_t){sizeof(got)}) == 0 && got.sin_port == aaddr.sin_port);
    struct sockaddr_in bcast = sin_of("255.255.255.255", 9);
    check("udp: broadcast without SO_BROADCAST: EACCES",
          sendto(a, "b", 1, 0, (struct sockaddr *) &bcast, sizeof(bcast)) == -1 && errno == EACCES);
    // A port nobody has: ICMP port unreachable comes back to the connected socket
    close(a);
    send(b, "y", 1, 0);
    check("udp: send to a closed port: ECONNREFUSED", (poll1(b, POLLIN, 2000) & POLLERR) &&
          recv(b, buf, 1, 0) == -1 && errno == ECONNREFUSED);
    close(b);

    // Ping socket: echo request to 127.0.0.1, the reply has our sequence number
    int p = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    struct icmphdr h;
    memset(&h, 0, sizeof(h));
    h.type = ICMP_ECHO;
    h.un.echo.sequence = htons(7);
    struct sockaddr_in lo = sin_of("127.0.0.1", 0);
    check("ping socket: echo to 127.0.0.1", p >= 0 &&
          sendto(p, &h, sizeof(h), 0, (struct sockaddr *) &lo, sizeof(lo)) == sizeof(h));
    struct icmphdr *rh = (struct icmphdr *) buf;
    check("ping socket: echo reply with our sequence", (poll1(p, POLLIN, 2000) & POLLIN) &&
          recv(p, buf, sizeof(buf), 0) == sizeof(h) && rh->type == ICMP_ECHOREPLY &&
          ntohs(rh->un.echo.sequence) == 7);
    h.type = ICMP_TIME_EXCEEDED;
    check("ping socket: only echo requests: EINVAL",
          sendto(p, &h, sizeof(h), 0, (struct sockaddr *) &lo, sizeof(lo)) == -1 && errno == EINVAL);
    close(p);
}

static long drain(int fd, char *buf, long size) {
    long total = 0, n;
    int fl = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    while(total < size - 1 && (n = read(fd, buf + total, size - 1 - total)) > 0)
        total += n;
    fcntl(fd, F_SETFL, fl);
    buf[total] = 0;
    return total;
}

static void test_pty() {
    mx_memory_info_t s0, s1;
    mem_info(&s0);
    int m, s;
    char name[32], buf[128];
    check("openpty", openpty(&m, &s, name, NULL, NULL) == 0 && strncmp(name, "/dev/pts/", 9) == 0 &&
          isatty(s) && isatty(m) && dir_has("/dev/pts", name + 9, 0) && strcmp(ptsname(m), name) == 0);
    write(m, "ab", 2);
    check("pty: nothing to read before Enter", poll1(s, POLLIN, 0) == 0);
    write(m, "\r", 1);
    memset(buf, 0, sizeof(buf));
    check("pty: Enter (CR) gives the line with NL", poll1(s, POLLIN, 0) == POLLIN && read(s, buf, sizeof(buf)) == 3 &&
          strcmp(buf, "ab\n") == 0);
    check("pty: echo on the master (NL as CR NL)", (poll1(m, POLLIN, 0) & POLLIN) && drain(m, buf, sizeof(buf)) == 4 &&
          strcmp(buf, "ab\r\n") == 0);
    write(m, "xy\x7fz\n", 5);
    memset(buf, 0, sizeof(buf));
    check("pty: erase", read(s, buf, sizeof(buf)) == 3 && strcmp(buf, "xz\n") == 0);
    drain(m, buf, sizeof(buf));
    check("pty: erase echoes \\b \\b", strcmp(buf, "xy\b \bz\r\n") == 0);
    write(m, "junk\x15ok two\x17\n", 13);
    memset(buf, 0, sizeof(buf));
    check("pty: Ctrl+U, Ctrl+W", read(s, buf, sizeof(buf)) == 4 && strcmp(buf, "ok \n") == 0);
    write(m, "1\n2\n", 4);
    memset(buf, 0, sizeof(buf));
    check("pty: one line per read", read(s, buf, sizeof(buf)) == 2 && strcmp(buf, "1\n") == 0 &&
          read(s, buf, sizeof(buf)) == 2 && buf[0] == '2');
    write(m, "\x04", 1);
    check("pty: Ctrl+D on an empty line: end of the input", read(s, buf, sizeof(buf)) == 0);
    drain(m, buf, sizeof(buf));
    write(s, "hi\n", 3);
    check("pty: program output NL becomes CR NL", drain(m, buf, sizeof(buf)) == 4 && strcmp(buf, "hi\r\n") == 0);
    // Raw mode
    struct termios t, saved;
    check("tcgetattr", tcgetattr(s, &t) == 0 && (t.c_lflag & ICANON) && (t.c_lflag & ECHO) && t.c_cc[VINTR] == 3);
    saved = t;
    cfmakeraw(&t);
    check("tcsetattr raw", tcsetattr(s, TCSANOW, &t) == 0);
    write(m, "\r\x03q", 3);
    memset(buf, 0, sizeof(buf));
    check("raw: bytes as typed, no echo, no signal", read(s, buf, sizeof(buf)) == 3 && buf[0] == '\r' &&
          buf[1] == 3 && buf[2] == 'q' && poll1(m, POLLIN, 0) == 0);
    write(s, "a\n", 2);
    check("raw: no output processing", drain(m, buf, sizeof(buf)) == 2 && strcmp(buf, "a\n") == 0);
    static char big[6000], back[6000];
    for(int i = 0; i < (int) sizeof(big); i++)
        big[i] = 'a' + i % 26;
    long put = write(m, big, sizeof(big)), took = 0;
    int full = write(m, "x", 1) == -1 && errno == EAGAIN && !(poll1(m, POLLOUT, 0) & POLLOUT);
    while(took < put) {
        long k = read(s, back + took, sizeof(back) - took);
        if(k <= 0)
            break;
        took += k;
    }
    long rest = write(m, big + put, sizeof(big) - put);
    check("pty: a master write takes what fits, nothing is lost", put > 0 && put < (long) sizeof(big) && full &&
          took == put && rest == (long) sizeof(big) - put && read(s, back + took, sizeof(back) - took) == rest &&
          memcmp(big, back, sizeof(big)) == 0);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 2;
    tcsetattr(s, TCSANOW, &t);
    unsigned long t0 = ticks();
    long n = read(s, buf, 1);
    unsigned long dt = ticks() - t0;
    check("raw: VMIN 0, VTIME 2 gives 0 after 0.2 s", n == 0 && dt >= 180 && dt < 700);
    tcsetattr(s, TCSAFLUSH, &saved);
    struct winsize ws = { 30, 100, 0, 0 }, ws2;
    check("TIOCSWINSZ / TIOCGWINSZ", ioctl(m, TIOCSWINSZ, &ws) == 0 && ioctl(s, TIOCGWINSZ, &ws2) == 0 &&
          ws2.ws_row == 30 && ws2.ws_col == 100);
    check("setsid in a group leader: EPERM", setsid() == -1 && errno == EPERM);
    check("not our controlling terminal: tcgetpgrp ENOTTY", tcgetpgrp(s) == -1 && errno == ENOTTY);

    // A session on the terminal: Ctrl+C and a size change reach its group
    int ready[2];
    pipe(ready);
    int pid = fork();
    if(pid == 0) {
        if(setsid() != getpid() || getsid(0) != getpid() || getpgrp() != getpid())
            exit(1);
        int tf = open(name, O_RDWR);
        if(tf < 0)
            exit(2);
        if(tcgetpgrp(tf) != getpid() || tcgetsid(tf) != getpid())
            exit(3);
        signal(SIGINT, pty_on_int);
        signal(SIGWINCH, pty_on_winch);
        write(ready[1], "r", 1);
        for(int i = 0; i < 300 && !(pty_got_int && pty_got_winch); i++)
            msleep(10);
        exit(pty_got_int && pty_got_winch ? 0 : 4);
    }
    read(ready[0], buf, 1);
    check("pty: the session leader got it as its terminal", tcgetsid(m) == pid);
    ws.ws_col = 120;
    ioctl(m, TIOCSWINSZ, &ws);
    write(m, "\x03", 1);
    check("pty: Ctrl+C and SIGWINCH reach the foreground group", fork_wait(pid) == 0);
    close(ready[0]);
    close(ready[1]);
    drain(m, buf, sizeof(buf));
    check("pty: Ctrl+C echoes ^C", strcmp(buf, "^C\r\n") == 0);
    pid = fork();
    if(pid == 0)
        exit(setpgid(0, 0) == 0 && getpgrp() == getpid() ? 0 : 1);
    check("setpgid(0, 0)", fork_wait(pid) == 0);

    // Hangup: the master closes
    close(m);
    check("master closed: slave reads 0, writes EIO, POLLHUP", read(s, buf, 1) == 0 && write(s, "x", 1) == -1 &&
          errno == EIO && (poll1(s, POLLIN, 0) & POLLHUP));
    close(s);
    check("/dev/pts/N is gone", !dir_has("/dev/pts", name + 9, 0) && open(name, O_RDWR) == -1);
    openpty(&m, &s, name, NULL, NULL);
    write(s, "bye", 3);
    close(s);
    check("slave closed: master reads the rest, then EIO", drain(m, buf, sizeof(buf)) == 3 &&
          read(m, buf, 1) == -1 && errno == EIO && (poll1(m, POLLIN, 0) & POLLHUP));
    close(m);
    for(int i = 0; i < 20; i++) {
        openpty(&m, &s, NULL, NULL, NULL);
        write(m, "x\n", 2);
        close(m);
        close(s);
    }
    mem_settled(&s0, &s1);
    check("pty: open/close 20 times, nothing lost", nothing_lost(&s0, &s1));
}


/*
 * The compositor: a client connects, makes a window, draws, gets keys and
 * clicks (injected into the kernel's input devices), then Ctrl+Alt+Backspace ends it
 */
static int gui_wait(gui_event_t *ev, uint32_t type, int ms) {
    unsigned long end = ticks() + ms;
    while(ticks() < end) {
        if(gui_event(ev, 50) == 1 && ev->type == type)
            return 1;
    }
    return 0;
}

/*
 * Programs on a pty (a terminal window): keys in raw mode, clear, the
 * foreground group moved by spawn / tcsetpgrp, sh and editor driven through the master
 */
static int has(const char *buf, const char *want) {
    int n = strlen(want);
    for(const char *p = buf; *p; p++)
        if(strncmp(p, want, n) == 0)
            return 1;
    return 0;
}

// Reads the master until want appears (or ms pass): 1 if it did
static int read_until(int fd, char *buf, long size, const char *want, int ms) {
    long total = 0;
    buf[0] = 0;
    unsigned long end = ticks() + ms;
    while(ticks() < end && !has(buf, want) && total < size - 1) {
        if(poll1(fd, POLLIN, 50) > 0) {
            long n = read(fd, buf + total, size - 1 - total);
            if(n <= 0)
                break;
            total += n;
            buf[total] = 0;
        }
    }
    return has(buf, want);
}

// A child running argv on the slave side of a new pty, as a new session
static int run_on_pty(int *master, char **argv) {
    char name[32];
    int s;
    if(openpty(master, &s, name, NULL, NULL) < 0)
        return -1;
    int pid = fork();
    // The parent closes its slave after the fork, the child only after opening the
    // slave again as its terminal: the master never sees a pty without a slave
    // (both closing at once on two CPUs would leave none for a moment: EIO)
    if(pid != 0)
        close(s);
    if(pid == 0) {
        setsid();
        s = open(name, O_RDWR);
        for(int i = 0; i < 3; i++)
            dup2(s, i);
        for(int i = 3; i < 64; i++)
            close(i);
        execv(argv[0], argv);
        exit(127);
    }
    return pid;
}

static void test_pty_apps() {
    char b[] = "abcdef";
    memmove(b + 1, b, 4);
    int ok = strcmp(b, "aabcdf") == 0;
    memmove(b, b + 2, 4);
    check("memmove, both ways", ok && strcmp(b, "bcdfdf") == 0);

    int m, s;
    char buf[2048];
    openpty(&m, &s, NULL, NULL, NULL);
    struct termios saved, now;
    check("tty_raw", tty_raw(s, &saved) == 0 && tcgetattr(s, &now) == 0 && !(now.c_lflag & (ICANON | ECHO | ISIG)) &&
          (now.c_oflag & ONLCR) && (saved.c_lflag & ICANON));
    write(m, "\x1b[A\x1bOH\x1b[3~\x1b[5~\r\x7f" "q", 17);
    int k1 = tty_readkey(s, 500), k2 = tty_readkey(s, 500), k3 = tty_readkey(s, 500), k4 = tty_readkey(s, 500);
    int k5 = tty_readkey(s, 500), k6 = tty_readkey(s, 500), k7 = tty_readkey(s, 500);
    check("tty_readkey: arrows, Home, Delete, PageUp, Enter, Backspace", k1 == KEY_UP && k2 == KEY_HOME &&
          k3 == KEY_DELETE && k4 == KEY_PGUP && k5 == '\n' && k6 == '\b' && k7 == 'q');
    // UTF-8 comes as code points (KEY_* are above Unicode); a broken sequence as U+FFFD
    write(m, "\xd0\xb6\xe2\x82\xb4\xf0\x9f\x99\x82\xd0" "a", 11);
    int u1 = tty_readkey(s, 500), u2 = tty_readkey(s, 500), u3 = tty_readkey(s, 500), u4 = tty_readkey(s, 500);
    check("tty_readkey: UTF-8 characters", u1 == 0x436 && u2 == 0x20B4 && u3 == 0x1F642 && u4 == 0xFFFD);
    write(m, "\x1b", 1);
    unsigned long t0 = ticks();
    int esc = tty_readkey(s, 500);
    int none = tty_readkey(s, 50);
    check("tty_readkey: a lone Esc, then the timeout", esc == 27 && none == 0 && ticks() - t0 < 400);
    check("tty_raw: no echo", drain(m, buf, sizeof(buf)) == 0);
    close(m);
    close(s);

    // spawn (SPAWN_FOREGROUND) moves the foreground group of the pty, tcsetpgrp back
    char name[32];
    openpty(&m, &s, name, NULL, NULL);
    close(s);
    int pid = fork();
    if(pid == 0) {
        setsid();
        int t = open(name, O_RDWR);
        int c = spawn("/system/bin/sleep", "0.3", SPAWN_FOREGROUND);
        int fg1 = tcgetpgrp(t);
        int status;
        waitpid(c, &status, 0);
        tcsetpgrp(t, getpgrp());
        exit(c > 0 && fg1 == c && tcgetpgrp(t) == getpgrp() ? 0 : 1);
    }
    check("pty: spawn in the foreground, tcsetpgrp back", fork_wait(pid) == 0);
    close(m);

    // sh in a terminal: a command, Ctrl+C of a command, Ctrl+D
    char *sh[] = {"/system/bin/sh", NULL};
    pid = run_on_pty(&m, sh);
    check("sh on a pty: the prompt", read_until(m, buf, sizeof(buf), "$ ", 10000));
    write(m, "echo pty-ok\r", 12);
    check("sh on a pty: echo of the line, the output", read_until(m, buf, sizeof(buf), "pty-ok\r\npty-ok\r\n", 3000) ||
          has(buf, "pty-ok\r\n"));
    read_until(m, buf, sizeof(buf), "$ ", 2000);
    // Ctrl+C once sleep (a dynamic program: it starts slower) has the terminal
    int sh_pgrp = tcgetpgrp(m);
    write(m, "sleep 20\r", 9);
    for(t0 = ticks(); ticks() - t0 < 3000 && tcgetpgrp(m) == sh_pgrp; )
        msleep(20);
    msleep(100);
    t0 = ticks();
    write(m, "\x03", 1);
    check("sh on a pty: Ctrl+C stops the command", read_until(m, buf, sizeof(buf), "$ ", 3000) &&
          has(buf, "^C") && ticks() - t0 < 2000);
    write(m, "\x04", 1);
    check("sh on a pty: Ctrl+D ends the shell", fork_wait(pid) == 0);
    close(m);

    // editor in a terminal: type, save, quit
    remove("/tmp/ed.txt");
    char *ed[] = {"/system/bin/editor", "/tmp/ed.txt", NULL};
    pid = run_on_pty(&m, ed);
    int alt = read_until(m, buf, sizeof(buf), "\x1b[?1049h", 10000);
    write(m, "abc\rdef\x1b[D\x7fX\x13", 13);
    static char screen[32768];      // every key redraws the screen
    int saved_ok = read_until(m, screen, sizeof(screen), "saved", 3000);
    write(m, "\x11", 1);
    unsigned long t1 = ticks();
    int code = -1, w;
    while((w = waitpid(pid, &code, WNOHANG)) == 0 && ticks() - t1 < 3000)
        msleep(20);
    if(w == 0) {
        kill(pid, SIGKILL);     // don't hang the test
        fork_wait(pid);
        code = -1;
    }
    FILE *f = fopen("/tmp/ed.txt", "r");
    char text[32] = {0};
    if(f) {
        fread(text, 1, sizeof(text) - 1, f);
        fclose(f);
    }
    check("editor on a pty: typed, saved, quit", alt && saved_ok && code == 0 && strcmp(text, "abc\ndXf\n") == 0);
    remove("/tmp/ed.txt");
    close(m);
}

/*
 * The system console and the termios calls: /dev/console (ttyS0), TIOCCONS,
 * tcdrain / tcflush / tcflow, UTF-8 in the line discipline, the removed calls
 */
static void test_console() {
    check("/dev/console and /dev/ttyS0 exist", dir_has("/dev", "console", 0) && dir_has("/dev", "ttyS0", 0));
    int c = open("/dev/console", O_RDWR);
    struct termios t;
    check("/dev/console is a terminal", c >= 0 && isatty(c) && tcgetattr(c, &t) == 0);
    check("isatty: a file is not one", !isatty(open("/system/tests/systest", O_RDONLY)));
    check("calls not implemented: ENOSYS", syscall(174, 0, 0, 0, 0, 0) == -1 && errno == ENOSYS &&
          syscall(177, 0, 0, 0, 0, 0) == -1 && syscall(1005, 0, 0, 0, 0, 0) == -1);
    char buf[256];
    int m, s;
    if(openpty(&m, &s, NULL, NULL, NULL) < 0) {
        check("openpty for the console tests", 0);
        return;
    }
    // TIOCCONS: what is written to /dev/console goes to the pty
    check("TIOCCONS: not on the master", ioctl(m, TIOCCONS, NULL) == -1 && errno == EINVAL);
    // (our own output goes to /dev/console too: checked once it is back)
    int on = ioctl(s, TIOCCONS, NULL) == 0;
    write(c, "cons-x\n", 7);
    int reached = drain(m, buf, sizeof(buf)) == 8 && has(buf, "cons-x\r\n");
    int off = ioctl(s, TIOCCONS, NULL) == 0;
    check("TIOCCONS on the slave", on);
    check("TIOCCONS: /dev/console writes reach the pty", reached);
    check("TIOCCONS again: back to the serial line", off);
    drain(m, buf, sizeof(buf));
    write(c, "systest: console\n", 17);
    check("TIOCCONS off: nothing on the pty", drain(m, buf, sizeof(buf)) == 0);
    ioctl(s, TIOCCONS, NULL);
    close(s);       // the redirect goes with the terminal
    close(m);
    write(c, "", 0);
    check("TIOCCONS: a closed terminal: the serial line again", write(c, "systest: back\n", 14) == 14);
    close(c);

    openpty(&m, &s, NULL, NULL, NULL);
    // tcflush: the input typed and not read is gone
    write(m, "abc\n", 4);
    check("tcflush(TCIFLUSH)", tcflush(s, TCIFLUSH) == 0 && poll1(s, POLLIN, 0) == 0);
    drain(m, buf, sizeof(buf));     // the echo
    // tcflow: output stopped, then started again
    check("tcflow(TCOOFF)", tcflow(s, TCOOFF) == 0 && write(s, "x", 1) == 1 && poll1(m, POLLIN, 0) == 0);
    int q = -1;
    check("TIOCOUTQ counts the stopped output", ioctl(s, TIOCOUTQ, &q) == 0 && q == 1);
    check("tcflow(TCOON)", tcflow(s, TCOON) == 0 && (poll1(m, POLLIN, 100) & POLLIN) &&
          drain(m, buf, sizeof(buf)) == 1 && buf[0] == 'x');
    check("tcdrain, tcsendbreak", tcdrain(s) == 0 && tcsendbreak(s, 0) == 0);
    // UTF-8: one erase takes the whole character
    write(m, "a\xc3\xa9\x7f\n", 5);
    long n = read(s, buf, sizeof(buf));
    check("line editing: erase of a UTF-8 character", n == 2 && buf[0] == 'a' && buf[1] == '\n');
    drain(m, buf, sizeof(buf));
    close(s);
    close(m);
}

static void vt_puts(vtscreen_t *vt, const char *text) {
    vt_feed(vt, text, strlen(text));
}

static void vt_reply(void *ctx, const char *s, int n) {
    char *out = ctx;
    memcpy(out, s, n);
    out[n] = 0;
}

/*
 * The keymap (keys to characters, in the programs now) and the terminal screen
 * shared by term and consoled (UTF-8, scrollback)
 */
static void test_keys_screen() {
    keymap_t km;
    memset(&km, 0, sizeof(km));
    check("keymap: a, A, Ctrl+A", keymap_char(&km, KC_A) == 'a' && keymap_char_mods(KC_A, INPUT_MOD_SHIFT, 0) == 'A' &&
          keymap_char_mods(KC_A, INPUT_MOD_CTRL, 0) == 1 && keymap_char_mods(KC_1, INPUT_MOD_SHIFT, 0) == '!');
    keymap_update(&km, KC_CAPSLOCK, 1);
    keymap_update(&km, KC_CAPSLOCK, 0);
    int caps = keymap_char(&km, KC_A) == 'A' && keymap_char(&km, KC_1) == '1';
    keymap_update(&km, KC_LEFTSHIFT, 1);
    check("keymap: Caps Lock, Shift", caps && keymap_char(&km, KC_A) == 'a' && km.mods == INPUT_MOD_SHIFT);
    keymap_update(&km, KC_LEFTSHIFT, 0);
    check("keymap: keys without a character", keymap_char(&km, KC_UP) == KEY_UP && keymap_char(&km, KC_ENTER) == '\n' &&
          keymap_char(&km, KC_LEFTSHIFT) == 0);
    char b[8];
    int n1 = keymap_bytes_mods(KC_UP, 0, 0, b);
    int up = n1 == 3 && memcmp(b, "\x1b[A", 3) == 0;
    int n2 = keymap_bytes_mods(KC_X, INPUT_MOD_ALT, 0, b);
    int alt = n2 == 2 && b[0] == 27 && b[1] == 'x';
    int n3 = keymap_bytes_mods(KC_F1, 0, 0, b);
    int f1 = n3 == 3 && memcmp(b, "\x1bOP", 3) == 0;
    check("keymap: terminal bytes (arrows, Alt, F1, Enter, Backspace)", up && alt && f1 &&
          keymap_bytes_mods(KC_ENTER, 0, 0, b) == 1 && b[0] == '\r' &&
          keymap_bytes_mods(KC_BACKSPACE, 0, 0, b) == 1 && b[0] == 0x7f &&
          keymap_bytes(&km, KC_A, 0, b) == 0);

    // Layouts: us,ua switched by Alt+Shift (on release, alone), AltGr, Num Lock
    memset(&km, 0, sizeof(km));
    int set = keymap_set(&km, "layouts", "us,ua") == 0 && keymap_set(&km, "toggle", "alt_shift") == 0 &&
              keymap_set(&km, "numlock", "on") == 0 && keymap_set(&km, "layouts", "xx") < 0;
    km.changed = 0;
    keymap_update(&km, KC_LEFTSHIFT, 1);
    keymap_update(&km, KC_SEMICOLON, 1);
    int colon = keymap_char(&km, KC_SEMICOLON) == ':';
    keymap_update(&km, KC_SEMICOLON, 0);
    keymap_update(&km, KC_LEFTSHIFT, 0);
    keymap_update(&km, KC_LEFTALT, 1);
    keymap_update(&km, KC_LEFTSHIFT, 1);
    int still = km.group == 0;
    keymap_update(&km, KC_LEFTSHIFT, 0);
    keymap_update(&km, KC_LEFTALT, 0);
    check("keymap: layouts, Alt+Shift switches on release", set && colon && still && km.group == 1 && km.changed &&
          strcmp(keymap_group_label(&km, 1), "UA") == 0);
    keymap_update(&km, KC_LEFTSHIFT, 1);
    int ua = keymap_char(&km, KC_6) == ':' && keymap_char(&km, KC_SEMICOLON) == 0x416 &&     // Ж
             keymap_char(&km, KC_SLASH) == ',';
    keymap_update(&km, KC_LEFTSHIFT, 0);
    keymap_update(&km, KC_CAPSLOCK, 1);
    keymap_update(&km, KC_CAPSLOCK, 0);
    ua = ua && keymap_char(&km, KC_BACKSLASH) == 0x490 && keymap_char(&km, KC_GRAVE) == '\'';   // Ґ, '
    keymap_update(&km, KC_CAPSLOCK, 1);
    keymap_update(&km, KC_CAPSLOCK, 0);
    keymap_update(&km, KC_LEFTCTRL, 1);
    ua = ua && keymap_char(&km, KC_C) == 3;     // Ctrl+C is the Latin key's
    keymap_update(&km, KC_LEFTCTRL, 0);
    keymap_update(&km, KC_RIGHTALT, 1);
    int altgr = km.altgr && !(km.mods & INPUT_MOD_ALT) && keymap_char(&km, KC_3) == 0xA7;   // §
    keymap_update(&km, KC_RIGHTALT, 0);
    int nb = keymap_bytes(&km, KC_SEMICOLON, 1, b);
    check("keymap: Ukrainian, Caps Lock on Cyrillic, Ctrl, AltGr, UTF-8 bytes", ua && altgr &&
          nb == 2 && memcmp(b, "\xd0\xb6", 2) == 0);
    keymap_update(&km, KC_LEFTALT, 1);
    keymap_update(&km, KC_LEFTSHIFT, 1);
    keymap_update(&km, KC_T, 1);                // a shortcut: no switch
    keymap_update(&km, KC_T, 0);
    keymap_update(&km, KC_LEFTSHIFT, 0);
    keymap_update(&km, KC_LEFTALT, 0);
    int kp = keymap_char(&km, KC_KP7) == '7' && keymap_char(&km, KC_KPDOT) == '.';
    keymap_update(&km, KC_NUMLOCK, 1);
    keymap_update(&km, KC_NUMLOCK, 0);
    check("keymap: Alt+Shift+key keeps the layout, Num Lock", km.group == 1 && kp &&
          keymap_char(&km, KC_KP7) == KEY_HOME && keymap_char(&km, KC_102ND) == '/' &&
          keymap_is_text(0x436) && !keymap_is_text(KEY_UP) && !keymap_is_text(0x85));

    int len;
    char enc[4];
    check("utf8: decode, encode, bad bytes", utf8_decode("\xc3\xa9", 2, &len) == 0xE9 && len == 2 &&
          utf8_decode("\xe2\x82\xac", 3, &len) == 0x20AC && len == 3 &&
          utf8_decode("\xc3(", 2, &len) == 0xFFFD && len == 1 &&
          utf8_decode("\xc0\xaf", 2, &len) == 0xFFFD && utf8_encode(0x20AC, enc) == 3 &&
          memcmp(enc, "\xe2\x82\xac", 3) == 0);

    vtscreen_t vt;
    char answer[32] = "";
    if(vt_init(&vt, 10, 3, 100) < 0) {
        check("vtscreen: init", 0);
        return;
    }
    vt.reply = vt_reply;
    vt.ctx = answer;
    vt_puts(&vt, "h\xc3\xa9llo \xe2\x82");
    vt_puts(&vt, "\xac!");       // a character cut between two reads
    check("vtscreen: UTF-8 to code points", vt_cell(&vt, 0, 0).ch == 'h' && vt_cell(&vt, 1, 0).ch == 0xE9 &&
          vt_cell(&vt, 2, 0).ch == 'l' && vt_cell(&vt, 6, 0).ch == 0x20AC && vt_cell(&vt, 7, 0).ch == '!' &&
          vt.cx == 8);
    vt_puts(&vt, "\x80x");
    check("vtscreen: a bad byte is U+FFFD", vt_cell(&vt, 8, 0).ch == 0xFFFD && vt_cell(&vt, 9, 0).ch == 'x');
    vt_puts(&vt, "\r\n\x1b[31mred\x1b[0m\r\nthree\r\nfour");
    check("vtscreen: colors, scrolled into the scrollback", vt.hist_len == 1 && vt_cell(&vt, 0, 0).ch == 'r' &&
          vt_cell(&vt, 0, 0).fg == 1 && vt_cell(&vt, 0, 2).ch == 'f');
    vt_scroll_view(&vt, 5);
    check("vtscreen: looking back", vt.view == 1 && vt_cell(&vt, 0, 0).ch == 'h' && vt_cell(&vt, 0, 1).ch == 'r' &&
          !vt_is_cursor(&vt, vt.cx, vt.cy));
    vt_set_view(&vt, 0);
    vt_puts(&vt, "\x1b[?1049h\x1b[2J\r\n\r\n\r\n\r\n\x1b[?1049l");
    check("vtscreen: the alternate screen keeps no history", vt.hist_len == 1 && vt_cell(&vt, 0, 2).ch == 'f');
    vt_puts(&vt, "\x1b[6n");
    check("vtscreen: cursor position report", strcmp(answer, "\x1b[3;5R") == 0);
    vt_puts(&vt, "\x1b[38;5;196mX");
    check("vtscreen: 256 colors to 16", vt_cell(&vt, 4, 2).fg == 9);
    check("vtscreen: resize keeps the bottom", vt_resize(&vt, 6, 2) == 0 && vt_cell(&vt, 0, 1).ch == 'f' &&
          vt.cols == 6 && vt.rows == 2);
    vt_free(&vt);
}

/*
 * seatd: the service "seat" of init's registry; sessions, VT switches, the fb
 * master, the device handles and their revocation
 */
static int seat_wait(seat_t *st, seat_event_t *e, int type, int ms) {
    unsigned long end = ticks() + ms;
    while(ticks() < end) {
        int r = seat_dispatch(st, e);
        if(r < 0)
            return 0;
        if(r == 1 && e->type == type)
            return 1;
        if(r == 1 && e->type == SEAT_EV_DISABLE)
            seat_ack_disable(st);
        if(r == 0)
            seat_poll(st, 50);
    }
    return 0;
}

// The rights of a handle (0 if it is not valid)
static mx_rights_t rights_of(mx_handle_t h) {
    mx_object_info_t in;
    return mx_object_get_info(h, &in) == MX_OK ? in.rights : 0;
}

static void test_seat() {
    if(path_type("/dev/fb") != STAT_FILE || path_type("/system/services/seatd") != STAT_FILE) {
        printf("seatd: no /dev/fb, skipped\n");
        return;
    }
    // Without seatd (a forked child has no registry): the devices directly, the first VT at once
    int pid = fork();
    if(pid == 0) {
        seat_t a;
        seat_event_t e;
        int ok = seat_open(&a, 1, 2) == 0 && seat_handle(&a) == MX_HANDLE_INVALID && a.fb >= 0 &&
                 a.kbd != MX_HANDLE_INVALID && a.mouse != MX_HANDLE_INVALID && seat_dispatch(&a, &e) == 1 && e.type == SEAT_EV_ENABLE &&
                 e.vt == 1 && seat_switch(&a, 2) == 0 && seat_dispatch(&a, &e) == 1 && e.vt == 2 &&
                 seat_switch(&a, 5) == -1;
        seat_close(&a);
        exit(ok ? 0 : 1);
    }
    check("seat: no seatd: the devices directly", fork_wait(pid) == 0);

    mx_handle_t root, probe, reg, proc = MX_HANDLE_INVALID;
    if(mx_svc_root(&root) != MX_OK) {
        printf("seatd: no registry (not started by init), skipped\n");
        return;
    }
    if(mx_svc_connect(root, SEAT_SERVICE, &probe) == MX_OK) {
        mx_handle_close(probe);
        printf("seatd: one runs already, skipped\n");
        return;
    }
    char *sargv[] = {"/system/services/seatd", NULL};
    mx_spawn_t sp = {"/system/services/seatd", sargv, NULL, &reg, 1, 0, NULL};
    int up = mx_svc_clone(root, &reg) == MX_OK && mx_spawn(&sp, &proc) == MX_OK;
    mx_status_t cst = MX_ERR_NOT_FOUND;
    for(int i = 0; i < 100 && up && cst == MX_ERR_NOT_FOUND; i++) {
        cst = mx_svc_connect(root, SEAT_SERVICE, &probe);
        if(cst == MX_ERR_NOT_FOUND)
            msleep(20);
    }
    if(cst == MX_OK)
        mx_handle_close(probe);
    check("seatd: registers \"seat\" with init", up && cst == MX_OK);

    seat_t a, b, c;
    seat_event_t e;
    int ok = seat_open(&a, 1, 2) == 0 && seat_handle(&a) != MX_HANDLE_INVALID && a.first == 1 && a.count == 2;
    check("seatd: a session, shown at once (fb master, input)", ok && seat_wait(&a, &e, SEAT_EV_ENABLE, 2000) &&
          e.vt == 1 && a.fb >= 0 && a.kbd != MX_HANDLE_INVALID && a.mouse != MX_HANDLE_INVALID &&
          ioctl(a.fb, FBIO_IS_MASTER, NULL) == 1);
    mx_rights_t kr = rights_of(a.kbd);
    check("seatd: the input comes as a channel with READ, without WRITE",
          (kr & MX_RIGHT_READ) && (kr & MX_RIGHT_WAIT) && !(kr & MX_RIGHT_WRITE));
    static input_msg_t m;
    check("seatd: the session gets the mouse's INFO", in_wait(a.mouse, &m, 1000) == 1 && m.type == INPUT_MSG_INFO &&
          m.info.type == INPUT_TYPE_MOUSE);
    // Events of the kernel's devices go through seatd to the session shown
    mx_handle_t ik = MX_HANDLE_INVALID, im = MX_HANDLE_INVALID;
    mx_input_connect(MX_INPUT_KEYBOARD, 0, &ik);
    mx_input_connect(MX_INPUT_MOUSE, 0, &im);
    INJECT(im, EV(EV_REL, REL_X, 7), EV(EV_SYN, SYN_REPORT, 0));
    check("seatd: forwards the events to it", in_events(a.mouse, &m, 1000) && m.ev[0].code == REL_X &&
          m.ev[0].value == 7);
    check("seatd: a VT that is taken: refused", seat_open(&c, 2, 1) == -1);
    check("seatd: only the consoles and the desktop get the screen", seat_open(&c, 8, 1) == -1 &&
          seat_open(&c, 1, 7) == -1);
    // Kept aside: seat_dispatch closes them on DISABLE
    mx_handle_t amouse = a.mouse;
    a.mouse = MX_HANDLE_INVALID;
    check("seatd: a second session gets VT 7 and the screen", seat_open(&b, 0, 1) == 0 && b.first == 7 &&
          seat_wait(&a, &e, SEAT_EV_DISABLE, 2000) && seat_wait(&b, &e, SEAT_EV_ENABLE, 2000) && e.vt == 7 &&
          ioctl(b.fb, FBIO_IS_MASTER, NULL) == 1);
    seat_ack_disable(&a);
    INJECT(im, EV(EV_REL, REL_Y, 9), EV(EV_SYN, SYN_REPORT, 0));
    check("seatd: the events go to the new one", in_events(b.mouse, &m, 1000) && m.ev[0].code == REL_Y &&
          m.ev[0].value == 9);
    int gone = 0, got9 = 0, r;
    while((r = in_wait(amouse, &m, 1000)) == 1)
        for(uint32_t i = 0; m.type == INPUT_MSG_EVENTS && i < m.count; i++)
            got9 |= m.ev[i].code == REL_Y;
    gone = r < 0;
    check("seatd: the first one's channel is closed (PEER_CLOSED), nothing more came", gone && !got9);
    mx_handle_close(amouse);
    // Ctrl+Alt+F2: seatd switches, and keeps the F2 from the session
    mx_handle_t bkbd = b.kbd;
    b.kbd = MX_HANDLE_INVALID;
    INJECT(ik, EV(EV_KEY, KC_LEFTCTRL, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ik, EV(EV_KEY, KC_LEFTALT, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ik, EV(EV_KEY, KC_F2, 1), EV(EV_SYN, SYN_REPORT, 0));
    int sw = seat_wait(&b, &e, SEAT_EV_DISABLE, 3000);
    seat_ack_disable(&b);
    check("seatd: Ctrl+Alt+F2 switches back to VT 2", sw && seat_wait(&a, &e, SEAT_EV_ENABLE, 3000) && e.vt == 2 &&
          a.kbd != MX_HANDLE_INVALID && ioctl(a.fb, FBIO_IS_MASTER, NULL) == 1);
    INJECT(ik, EV(EV_KEY, KC_F2, 0), EV(EV_KEY, KC_LEFTALT, 0), EV(EV_KEY, KC_LEFTCTRL, 0), EV(EV_SYN, SYN_REPORT, 0));
    int ctrl = 0, f2 = 0;
    while(in_wait(bkbd, &m, 1000) == 1)
        for(uint32_t i = 0; m.type == INPUT_MSG_EVENTS && i < m.count; i++) {
            ctrl |= m.ev[i].code == KC_LEFTCTRL;
            f2 |= m.ev[i].code == KC_F2;
        }
    check("seatd: ... the session had Ctrl, not the F2", ctrl && !f2);
    mx_handle_close(bkbd);
    check("seatd: ... the keys after it go to the new one", in_events(a.kbd, &m, 1000) && m.ev[0].code == KC_F2 &&
          m.ev[0].value == 0);
    mx_handle_close(ik);
    mx_handle_close(im);
    check("seatd: VT 1 of the same session keeps its devices", seat_switch(&a, 1) == 0 &&
          seat_wait(&a, &e, SEAT_EV_ENABLE, 2000) && e.vt == 1 && a.kbd != MX_HANDLE_INVALID);
    seat_close(&b);
    seat_close(&a);
    int32_t status = 0;
    check("seatd: ends when killed", proc != MX_HANDLE_INVALID && mx_process_kill(proc) == MX_OK &&
          mx_process_wait(proc, MX_MSEC(3000), &status) == MX_OK);
    mx_handle_close(proc);
    int fd = -1;
    for(int i = 0; i < 50 && fd < 0; i++) {
        fd = open("/dev/fb", O_RDWR);
        if(fd < 0)
            msleep(20);
    }
    check("seatd gone: the screen is free again", fd >= 0);
    close(fd);
    // Its name went with it
    check("seatd gone: \"seat\" is not registered", mx_svc_connect(root, SEAT_SERVICE, &probe) == MX_ERR_NOT_FOUND);
}

// Waits up to a second until this pixel has the color, or hasn't it
static int screen_becomes(int fd, const fb_info_t *fi, int x, int y, uint32_t color, int has) {
    gui_event_t ev;
    uint32_t px = 0;
    for(int i = 0; i < 10; i++) {
        lseek(fd, (uint64_t) y * fi->pitch + (uint64_t) x * fi->bytes_per_pixel, SEEK_SET);
        read(fd, &px, 4);
        if(((px & 0xFFFFFF) == color) == has)
            return 1;
        gui_wait(&ev, GUI_FRAME, 100);
    }
    return 0;
}

static void test_compositor() {
    int up = 0;
    for(int i = 0; i < 100 && !up; i++) {
        up = gui_connect() == 0;
        if(!up)
            msleep(20);
    }
    check("compositor: connect to init-managed service", up);
    if(!up)
        return;
    gui_window_t *w = gui_create("test", 120, 80, 0);
    check("compositor: a window", w != NULL && w->id > 0 && w->canvas.width == 120 && w->canvas.height == 80 && w->canvas.pixels != NULL &&
          gui_window(w->id) == w);
    gui_event_t ev;
    if(w == NULL) {
        gui_disconnect();
        return;
    }
    gui_fill(w, 0, 0, 120, 80, 0x123456);
    gui_text(w, 4, 4, "hi", 0xFFFFFF, 1);
    check("compositor: damage, then a frame", gui_damage(w, 0, 0, 120, 80) == 0 && w->frame_pending &&
          gui_wait(&ev, GUI_FRAME, 1000) && !w->frame_pending);

    // Inject into the kernel devices; seatd forwards the events to the
    // compositor's active desktop session.
    mx_handle_t kb = MX_HANDLE_INVALID, ms = MX_HANDLE_INVALID;
    mx_input_connect(MX_INPUT_KEYBOARD, 0, &kb);
    mx_input_connect(MX_INPUT_MOUSE, 0, &ms);
    INJECT(kb, { 0, EV_KEY, KC_A, 1, 'a', 0 }, EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: the focused window gets keys", gui_wait(&ev, GUI_KEY, 1000) && ev.win == w->id &&
          ev.code == KC_A && ev.value == 1 && ev.ch == 'a');
    INJECT(kb, EV(EV_KEY, KC_A, 0), EV(EV_SYN, SYN_REPORT, 0));
    // To the top left corner, then into the window
    INJECT(ms, EV(EV_REL, REL_X, -5000), EV(EV_REL, REL_Y, -5000), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_REL, REL_X, w->x + 10), EV(EV_REL, REL_Y, w->y + 7), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: motion in window coordinates", gui_wait(&ev, GUI_MOTION, 1000) && ev.x == 10 &&
          ev.y == 7);
    INJECT(kb, EV(EV_KEY, KC_LEFTSHIFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    gui_wait(&ev, GUI_KEY, 1000);
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    int down = gui_wait(&ev, GUI_BUTTON, 1000) && ev.code == BTN_LEFT && ev.value == 1 && ev.x == 10;
    check("compositor: a click, with the modifier keys", down && ev.mods == INPUT_MOD_SHIFT &&
          gui_wait(&ev, GUI_BUTTON, 1000) && ev.value == 0);
    INJECT(kb, EV(EV_KEY, KC_LEFTSHIFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    // Alt+F4 asks the window to close
    INJECT(kb, EV(EV_KEY, KC_LEFTALT, 1), EV(EV_KEY, KC_F4, 1), EV(EV_KEY, KC_F4, 0), EV(EV_KEY, KC_LEFTALT, 0),
           EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: Alt+F4 sends close", gui_wait(&ev, GUI_CLOSE, 1000) && ev.win == w->id);
    check("compositor: resize", gui_resize(w, 200, 100) == 0 && w->canvas.width == 200 && w->canvas.height == 100 &&
          gui_damage(w, 0, 0, 200, 100) == 0 && gui_wait(&ev, GUI_FRAME, 1000));
    // Full screen: the compositor says so, gives the size of the screen, and
    // copies this buffer to the screen
    fb_info_t fi;
    int fbr = open("/dev/fb", O_RDONLY);
    ioctl(fbr, FBIOGET_INFO, &fi);
    int st = gui_set_fullscreen(w, 1) == 0 && gui_wait(&ev, GUI_STATE, 1000) && ev.value == GUI_STATE_FULLSCREEN;
    check("compositor: full screen: GUI_STATE, the size of the screen", st && gui_wait(&ev, GUI_RESIZE, 1000) &&
          ev.w == (int) fi.width && ev.h == (int) fi.height && gui_resize(w, ev.w, ev.h) == 0);
    gui_fill(w, 0, 0, w->canvas.width, w->canvas.height, 0x00ABCDEF);
    int shown = gui_damage(w, 0, 0, 0, 0) == 0 && gui_wait(&ev, GUI_FRAME, 1000);
    // The GUI_FRAME that came may be the one of the new buffer (gui_resize), sent
    // before this damage was drawn: the next frames bring it
    int plain = fi.bpp != 32 || screen_becomes(fbr, &fi, (int) fi.width - 2, (int) fi.height - 2, 0xABCDEF, 1);
    check("compositor: full screen: the buffer is on the screen", shown && plain);
    // The pointer is where the click was: one pixel right of and below its tip
    int px = w->x + 11, py = w->y + 9;
    check("compositor: the pointer hides over a window that wants it", fi.bpp != 32 ||
          (screen_becomes(fbr, &fi, px, py, 0xABCDEF, 0) && gui_show_pointer(w, 0) == 0 &&
           screen_becomes(fbr, &fi, px, py, 0xABCDEF, 1) && gui_show_pointer(w, 1) == 0 &&
           screen_becomes(fbr, &fi, px, py, 0xABCDEF, 0)));
    close(fbr);
    // A picture of the screen: this window everywhere, without the pointer over it
    gui_buffer_t pic;
    int same = gui_capture(0, 0, w->canvas.width, w->canvas.height, &pic) == 0;
    for(int i = 0; same && i < pic.w * pic.h; i++)
        same = fi.bpp != 32 || (pic.pixels[i] & 0xFFFFFF) == 0xABCDEF;
    check("compositor: a picture of the screen, without the pointer", same);
    gui_buffer_free(&pic);
    check("compositor: no picture of what is outside", gui_capture((int) fi.width - 9, 0, 10, 10, &pic) < 0 &&
          errno == EINVAL);
    check("compositor: back to a window", gui_set_fullscreen(w, 0) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
          ev.value == 0 && gui_wait(&ev, GUI_RESIZE, 1000) && ev.w == 200 && ev.h == 100);
    gui_resize(w, 200, 100);
    // Maximized: the work area (the whole screen without panels) minus the frame
    check("compositor: maximize", gui_set_maximized(w, 1) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
          ev.value == GUI_STATE_MAXIMIZED && gui_wait(&ev, GUI_RESIZE, 1000) &&
          ev.w == (int) fi.width - 4 && ev.h == (int) fi.height - 30 - 28 && gui_resize(w, ev.w, ev.h) == 0);
    check("compositor: restore", gui_set_maximized(w, 0) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
          ev.value == 0 && gui_wait(&ev, GUI_RESIZE, 1000) && ev.w == 200 && ev.h == 100 &&
          gui_resize(w, 200, 100) == 0 && gui_damage(w, 0, 0, 0, 0) == 0);
    // Only the compositor's shell gets panels and the window list
    gui_window_t *panel = gui_create_panel("bar", 100, 20, GUI_EDGE_BOTTOM, 20);
    check("compositor: a panel needs the shell's connection", panel == NULL && errno == EPERM);
    check("compositor: so does the window list", gui_watch_windows(1) == 0 && gui_wait(&ev, GUI_ERROR, 1000) &&
          ev.code == EPERM && ev.value == GUI_WATCH);
    // A popup: placed in its parent, has the keyboard, stays for a click on
    // the parent's contents, goes on a click elsewhere
    gui_window_t *pop = gui_create_popup(w, 10, 20, 60, 40);
    check("compositor: a popup", pop != NULL && pop->x == w->x + 10 && pop->y == w->y + 20);
    INJECT(kb, EV(EV_KEY, KC_B, 1), EV(EV_KEY, KC_B, 0), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: the popup gets the keys", pop && gui_wait(&ev, GUI_KEY, 1000) && ev.win == pop->id);
    // the pointer is still in w
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    int kept = gui_wait(&ev, GUI_BUTTON, 1000) && ev.win == w->id;
    while(gui_event(&ev, 100) == 1)
        kept = kept && ev.type != GUI_POPUP_DONE;
    check("compositor: a click in its parent keeps it", kept);
    // A popup of the popup (a context menu in a menu): a click in it is no click outside
    gui_window_t *sub = pop ? gui_create_popup(pop, 0, 0, 30, 30) : NULL;
    kept = sub && gui_damage(sub, 0, 0, 0, 0) == 0 && gui_wait(&ev, GUI_FRAME, 1000);   // on the screen: can be clicked
    INJECT(ms, EV(EV_REL, REL_X, 5), EV(EV_REL, REL_Y, 20), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    kept = kept && gui_wait(&ev, GUI_BUTTON, 1000) && ev.win == sub->id;
    while(gui_event(&ev, 100) == 1)
        kept = kept && ev.type != GUI_POPUP_DONE;
    check("compositor: a click in a popup of the popup keeps both", kept);
    gui_destroy(sub);
    // To the desktop in the bottom right corner
    INJECT(ms, EV(EV_REL, REL_X, 5000), EV(EV_REL, REL_Y, 5000), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: a click elsewhere dismisses it", pop && gui_wait(&ev, GUI_POPUP_DONE, 1000) &&
          ev.win == pop->id);
    gui_destroy(pop);
    // Minimized by the program itself, back with GUI_MANAGE_ACTIVATE
    check("compositor: minimize", gui_minimize(w) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
          ev.value == GUI_STATE_MINIMIZED);
    check("compositor: activate", gui_manage(w->id, GUI_MANAGE_ACTIVATE) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
          ev.value == 0 && gui_wait(&ev, GUI_FOCUS, 1000) && ev.value == 1);
    check("compositor: no GUI_MANAGE on a window that isn't there", gui_manage(9999, GUI_MANAGE_CLOSE) == 0 &&
          gui_wait(&ev, GUI_ERROR, 1000) && ev.code == ENOENT);
    // Another window activated: the popup goes, the key held then is released
    // where it was pressed
    pop = gui_create_popup(w, 10, 20, 60, 40);
    INJECT(kb, EV(EV_KEY, KC_LEFTALT, 1), EV(EV_SYN, SYN_REPORT, 0));
    gui_wait(&ev, GUI_KEY, 1000);
    uint32_t pop_id = pop ? pop->id : 0;
    gui_window_t *other = gui_create("other", 50, 50, 0);
    check("compositor: a new window dismisses the popup of another one", pop && other &&
          gui_wait(&ev, GUI_POPUP_DONE, 1000) && ev.win == pop_id);
    INJECT(kb, EV(EV_KEY, KC_LEFTALT, 0), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: a release goes where the press went", gui_wait(&ev, GUI_KEY, 1000) &&
          ev.win == pop_id && ev.value == 0);
    if(pop)
        gui_destroy(pop);
    // More events than the channel holds, none read: the state comes through
    for(int i = 0; i < 200; i++)
        INJECT(kb, EV(EV_KEY, KC_A, 1), EV(EV_SYN, SYN_REPORT, 0), EV(EV_KEY, KC_A, 0), EV(EV_SYN, SYN_REPORT, 0));
    msleep(300);
    gui_set_maximized(other, 1);
    msleep(300);
    check("compositor: a state is not lost when the queue is full", gui_wait(&ev, GUI_STATE, 2000) &&
          ev.value == GUI_STATE_MAXIMIZED && gui_wait(&ev, GUI_RESIZE, 1000) && ev.win == other->id);
    gui_destroy(other);
    gui_destroy(w);
    /* Keep the registry connection for test_compositor_shell below. Reopening
     * it immediately here races the compositor's asynchronous peer-closed
     * cleanup and does not test anything needed by this desktop scenario. */

    mx_handle_close(kb);
    mx_handle_close(ms);
}

#define GUISHELL_READY  "/tmp/guishell.ready"
#define GUISHELL_RESULT "/tmp/guishell.result"
typedef struct desktop_result {
    int failed;
    unsigned long started;
} desktop_result_t;


/*
 * "systest guishell": started by the compositor as its shell (-s), with the
 * privileged connection: a panel, a popup above it, the window list. Waits for
 * the window "tracked" of test_compositor_shell to be maximized, minimizes and
 * activates it, sees it go. Writes how many checks failed to GUISHELL_RESULT
 */
static int gui_shell_child() {
    int failed0 = failed;
    gui_event_t ev;
    check("compositor shell: the privileged connection", gui_connect() == 0 && getenv(GUI_HANDLE_ENV) == NULL);
    gui_window_t *p = gui_create_panel("bar", 100, 30, GUI_EDGE_BOTTOM | GUI_EDGE_LEFT | GUI_EDGE_RIGHT, 30);
    int sw = 0, sh = 0;
    gui_screen_size(&sw, &sh);
    check("compositor shell: a panel as wide as the screen", p != NULL && gui_wait(&ev, GUI_RESIZE, 1000) &&
          ev.w == sw && ev.h == 30 && gui_resize(p, ev.w, ev.h) == 0);
    check("compositor shell: at the bottom", p != NULL && p->x == 0 && p->y == sh - 30);
    gui_window_t *pop = p ? gui_create_popup(p, 0, -100, 50, 100) : NULL;
    check("compositor shell: a popup above the panel", pop != NULL && pop->x == 0 && pop->y == sh - 130);
    gui_destroy(pop);
    check("compositor shell: the window list", gui_watch_windows(1) == 0);
    FILE *f = fopen(GUISHELL_READY, "w");
    if(f)
        fclose(f);
    uint32_t id = 0;
    int stage = 0, hotkeys = 0;
    unsigned long end = ticks() + 45000;
    while(stage < 4 && ticks() < end) {
        if(gui_event(&ev, 100) != 1)
            continue;
        if(ev.type == GUI_HOTKEY)
            hotkeys = hotkeys * 10 + (ev.code == KC_VOLUMEUP ? ev.value : 9);
        if(stage == 3 && ev.type == GUI_WINDOW_GONE && ev.code == id)
            stage = 4;
        if(ev.type != GUI_WINDOW || strcmp(ev.text, "tracked") != 0)
            continue;
        if(stage == 0 && (ev.value & GUI_STATE_MAXIMIZED)) {
            id = ev.code;
            gui_manage(id, GUI_MANAGE_MINIMIZE);
            stage = 1;
        } else if(stage == 1 && ev.code == id && (ev.value & GUI_STATE_MINIMIZED)) {
            gui_manage(id, GUI_MANAGE_ACTIVATE);
            stage = 2;
        } else if(stage == 2 && ev.code == id && !(ev.value & GUI_STATE_MINIMIZED) && (ev.value & GUI_WIN_FOCUSED)) {
            stage = 3;
        }
    }
    check("compositor shell: minimize and activate another program's window, see it go", stage == 4);
    check("compositor shell: a volume key comes as GUI_HOTKEY, pressed and repeated", hotkeys == 12);
    // Renamed when complete: the reader waits for the name
    f = fopen(GUISHELL_RESULT ".new", "w");
    if(f) {
        fprintf(f, "%d\n", failed - failed0);
        fclose(f);
        rename(GUISHELL_RESULT ".new", GUISHELL_RESULT);
    }
    while(gui_event(&ev, 1000) >= 0)      // until the compositor ends
        ;
    return 0;
}

static int wait_file(const char *path, int ms) {
    for(int i = 0; i < ms / 20; i++) {
        if(path_type(path) == STAT_FILE)
            return 1;
        msleep(20);
    }
    return 0;
}

/*
 * The compositor with a shell (compositor -s): the shell's panel keeps its
 * zone free of maximized windows, and it manages a window of another client
 */
static void compositor_quit(mx_handle_t kb) {
    INJECT(kb, EV(EV_KEY, KC_LEFTCTRL, 1), EV(EV_KEY, KC_LEFTALT, 1), EV(EV_KEY, KC_BACKSPACE, 1),
           EV(EV_KEY, KC_BACKSPACE, 0), EV(EV_KEY, KC_LEFTALT, 0), EV(EV_KEY, KC_LEFTCTRL, 0),
           EV(EV_SYN, SYN_REPORT, 0));
}

static void test_compositor_shell() {
    int ready = wait_file(GUISHELL_READY, 5000);
    check("compositor shell: init launched the privileged shell", ready);
    if(!ready)
        return;
    int connected = gui_connect() == 0;
    check("compositor shell: client connects through the service registry", connected);
    if(!connected)
        return;
    fb_info_t fi;
    int fbr = open("/dev/fb", O_RDONLY);
    int info_ok = fbr >= 0 && ioctl(fbr, FBIOGET_INFO, &fi) == 0;
    if(fbr >= 0)
        close(fbr);
    gui_event_t ev;
    gui_window_t *w = gui_create("tracked", 100, 80, 0);
    int st = info_ok && w && gui_set_maximized(w, 1) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
             ev.value == GUI_STATE_MAXIMIZED && gui_wait(&ev, GUI_RESIZE, 1000);
    check("compositor shell: a maximized window keeps out of the panel's zone",
          st && ev.w == (int) fi.width - 4 && ev.h == (int) fi.height - 30 - 28);
    if(st)
        gui_resize(w, ev.w, ev.h);
    check("compositor shell: the shell minimizes it", gui_wait(&ev, GUI_STATE, 3000) &&
          ev.value == (GUI_STATE_MAXIMIZED | GUI_STATE_MINIMIZED));
    check("compositor shell: and activates it", gui_wait(&ev, GUI_STATE, 3000) && ev.value == GUI_STATE_MAXIMIZED &&
          gui_wait(&ev, GUI_FOCUS, 1000) && ev.value == 1);
    mx_handle_t kb = MX_HANDLE_INVALID;
    int have_kb = mx_input_connect(MX_INPUT_KEYBOARD, 0, &kb) == 0;
    check("compositor: test can inject keys", have_kb);
    // The volume key goes to the shell only, F5 to the window
    if(have_kb)
        INJECT(kb, EV(EV_KEY, KC_VOLUMEUP, 1), EV(EV_KEY, KC_VOLUMEUP, 2), EV(EV_KEY, KC_VOLUMEUP, 0),
               EV(EV_KEY, KC_F5, 1), EV(EV_KEY, KC_F5, 0), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor shell: the window gets F5 but not the volume key",
          gui_wait(&ev, GUI_KEY, 1000) && ev.code == KC_F5 && ev.value == 1);
    if(w)
        gui_destroy(w);
    int result = -1;
    if(wait_file(GUISHELL_RESULT, 3000)) {
        FILE *f = fopen(GUISHELL_RESULT, "r");
        if(f) {
            char line[16] = "";
            fgets(line, sizeof(line), f);
            fclose(f);
            if(line[0] >= '0' && line[0] <= '9')
                result = atoi(line);
        }
    }
    check("compositor shell: privileged shell checks passed", result == 0);
    gui_disconnect();

    /*
     * init runs a verifier after the compositor exits. Save the client result
     * and the tick count before injecting Ctrl+Alt+Backspace: init may power
     * off immediately after the compositor returns, so this client must not
     * be responsible for printing the final PASS marker.
     */
    desktop_result_t saved_result = { failed, ticks() };
    FILE *saved = fopen("/tmp/desktop.result", "w");
    int wrote = saved && fwrite(&saved_result, sizeof(saved_result), 1, saved) == 1;
    if(saved)
        fclose(saved);
    if(!wrote)
        failed++;
    if(have_kb)
        compositor_quit(kb);
    if(have_kb)
        mx_handle_close(kb);
}

/* Runs by init after the compositor exits, before the desktop-test poweroff. */
static int desktop_verify(void) {
    desktop_result_t result = { -1, 0 };
    FILE *f = fopen("/tmp/desktop.result", "r");
    int read_ok = f && fread(&result, sizeof(result), 1, f) == 1;
    if(f)
        fclose(f);
    check("desktop client: saved all GUI assertions", read_ok && result.failed == 0);
    check("desktop compositor: Ctrl+Alt+Backspace stopped it promptly",
          read_ok && ticks() - result.started < 5000);
    printf("DESKTOP-E2E: %s (%d failed)\n", failed ? "FAIL" : "PASS", failed);
    return failed;
}

/*
 * init (pid 1): a user program (system/core/init) that signals can't end, adopts the
 * orphans and removes them; its configuration (system/core/init/init.cfg)
 */
static int run_capture(char **argv, char *buf, int size) {
    int p[2];
    if(pipe(p) < 0)
        return -1;
    int pid = fork();
    if(pid == 0) {
        close(p[0]);
        dup2(p[1], 1);
        dup2(p[1], 2);
        close(p[1]);
        execve(argv[0], argv, environ);
        exit(100 + errno);
    }
    close(p[1]);
    int total = 0;
    long n;
    while(total < size - 1 && (n = read(p[0], buf + total, size - 1 - total)) > 0)
        total += n;
    buf[total] = 0;
    close(p[0]);
    return fork_wait(pid);
}

/* ---- Handles (kernel/include/shared/handle.h, kernel/proc/handle.c) ---- */

static int h_test_event;            // signalled by h_test_thread

static void *h_test_signaller(void *arg) {
    (void) arg;
    msleep(40);
    h_signal(h_test_event, 0, H_SIGNAL_USER(3));
    return NULL;
}

static volatile int h_test_sigs;
static void h_test_on_usr1(int sig) {
    (void) sig;
    h_test_sigs++;
}

static void *h_test_killer(void *arg) {
    (void) arg;
    // Only the main thread can take it (blocked here)
    sigset_t s;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &s, NULL);
    msleep(40);
    kill(getpid(), SIGUSR1);
    return NULL;
}

static void test_handles(char *self) {
    mx_object_info_t in;
    uint32_t obs = 0xFFFFFFFF;

    int e = h_event_create(0);
    check("handles: event_create gives an odd handle above the fd range", e > 2048 && (e & 1));
    check("handles: event_create(bad flags) EINVAL", h_event_create(1) == -1 && errno == EINVAL);
    check("handles: h_info of an event",
          h_info(e, &in) == 0 && in.type == H_TYPE_EVENT && in.rights == H_RIGHTS_EVENT &&
          in.signals == 0 && in.handle_count == 1 && in.koid != 0);
    check("handles: h_info bad pointer EFAULT", h_info(e, (mx_object_info_t *) 0x10) == -1 && errno == EFAULT);
    check("handles: a handle is no file descriptor", close(e) == -1 && errno == EBADF && h_info(e, &in) == 0);
    check("handles: h_close of a bad handle EBADF",
          h_close(12345) == -1 && errno == EBADF && h_close(2) == -1 && errno == EBADF);

    // Waiting on one object
    check("handles: wait_one, timeout 0, not signalled: ETIMEDOUT",
          h_wait_one(e, H_SIGNAL_SIGNALED, 0, &obs) == -1 && errno == ETIMEDOUT && obs == 0);
    unsigned long t0 = ticks();
    int r = h_wait_one(e, H_SIGNAL_SIGNALED, 50000000LL, &obs);
    unsigned long dt = ticks() - t0;
    check("handles: wait_one 50 ms timeout", r == -1 && errno == ETIMEDOUT && dt >= 49 && dt < 1000);
    check("handles: h_signal SIGNALED", h_signal(e, 0, H_SIGNAL_SIGNALED) == 0);
    check("handles: wait_one on a signalled event returns at once",
          h_wait_one(e, H_SIGNAL_SIGNALED, H_TIMEOUT_INFINITE, &obs) == 0 && obs == H_SIGNAL_SIGNALED);
    check("handles: h_signal of a bit the type doesn't allow EINVAL",
          h_signal(e, 0, H_SIGNAL_READABLE) == -1 && errno == EINVAL);
    check("handles: user signal bits",
          h_signal(e, H_SIGNAL_SIGNALED, H_SIGNAL_USER(0) | H_SIGNAL_USER(7)) == 0 &&
          h_info(e, &in) == 0 && in.signals == (H_SIGNAL_USER(0) | H_SIGNAL_USER(7)));
    check("handles: h_signal can't clear bits the type doesn't allow either",
          h_signal(e, 0xFFFFFFFF, 0) == -1 && errno == EINVAL);
    check("handles: clear all", h_signal(e, H_SIGNAL_USER_ALL | H_SIGNAL_SIGNALED, 0) == 0 &&
          h_info(e, &in) == 0 && in.signals == 0);

    // Rights: a duplicate can only have fewer
    int d = h_duplicate(e, H_RIGHT_WAIT);
    mx_object_info_t din;
    check("handles: duplicate with fewer rights, same object",
          d > 0 && d != e && h_info(d, &din) == 0 && h_info(e, &in) == 0 && din.koid == in.koid &&
          din.rights == H_RIGHT_WAIT && in.handle_count == 2);
    check("handles: no SIGNAL right: h_signal EACCES", h_signal(d, 0, H_SIGNAL_SIGNALED) == -1 && errno == EACCES);
    check("handles: no DUPLICATE right: EACCES", h_duplicate(d, H_RIGHT_SAME_RIGHTS) == -1 && errno == EACCES);
    check("handles: more rights than the handle has EINVAL",
          h_duplicate(e, H_RIGHT_READ) == -1 && errno == EINVAL);
    check("handles: a duplicate sees the original's signals",
          h_signal(e, 0, H_SIGNAL_SIGNALED) == 0 && h_wait_one(d, H_SIGNAL_SIGNALED, 0, &obs) == 0);
    h_signal(e, H_SIGNAL_SIGNALED, 0);
    int d2 = h_replace(d, H_RIGHT_SAME_RIGHTS);
    check("handles: h_replace gives a new value, the old one is closed",
          d2 > 0 && d2 != d && h_info(d, &din) == -1 && errno == EBADF && h_info(d2, &din) == 0 &&
          din.rights == H_RIGHT_WAIT);
    check("handles: h_replace can't add rights", h_replace(d2, H_RIGHT_SIGNAL | H_RIGHT_WAIT) == -1 && errno == EINVAL);
    int d3 = h_replace(d2, 0);
    check("handles: h_replace to no rights: no WAIT, wait EACCES",
          d3 > 0 && h_wait_one(d3, H_SIGNAL_SIGNALED, 0, &obs) == -1 && errno == EACCES);
    check("handles: h_close, then the value is stale",
          h_close(d3) == 0 && h_close(d3) == -1 && errno == EBADF && h_info(e, &in) == 0 && in.handle_count == 1);

    // Waiting on several: another thread signals the second one
    int e2 = h_event_create(0);
    h_test_event = e2;
    h_wait_item_t items[2] = {
        {e, H_SIGNAL_SIGNALED, 0xFFFF, 0},
        {e2, H_SIGNAL_USER(3), 0xFFFF, 0},
    };
    pthread_t th;
    t0 = ticks();
    pthread_create(&th, NULL, h_test_signaller, NULL);
    r = h_wait_many(items, 2, 5000000000LL);
    dt = ticks() - t0;
    pthread_join(th, NULL);
    check("handles: wait_many woken by another thread's h_signal",
          r == 1 && items[0].pending == 0 && items[1].pending == H_SIGNAL_USER(3) && dt >= 30 && dt < 4000);
    h_wait_item_t bad[2] = {{e, H_SIGNAL_SIGNALED, 0, 0}, {e2 + 2048, 1, 0, 0}};
    check("handles: wait_many with a bad handle EBADF", h_wait_many(bad, 2, 0) == -1 && errno == EBADF);
    check("handles: wait_many with 0 or too many items EINVAL",
          h_wait_many(items, 0, 0) == -1 && errno == EINVAL &&
          h_wait_many(items, H_WAIT_MANY_MAX + 1, 0) == -1 && errno == EINVAL);
    check("handles: wait_many bad pointer EFAULT", h_wait_many((h_wait_item_t *) 0x10, 1, 0) == -1 && errno == EFAULT);
    items[0].waitfor = H_SIGNAL_SIGNALED;
    h_signal(e, 0, H_SIGNAL_SIGNALED);
    check("handles: wait_many counts every satisfied item", h_wait_many(items, 2, 0) == 2);
    h_signal(e, H_SIGNAL_SIGNALED, 0);

    // A signal handler ends a wait (EINTR)
    signal(SIGUSR1, h_test_on_usr1);
    h_test_sigs = 0;
    pthread_create(&th, NULL, h_test_killer, NULL);
    r = h_wait_one(e, H_SIGNAL_SIGNALED, H_TIMEOUT_INFINITE, &obs);
    int err = errno;
    pthread_join(th, NULL);
    signal(SIGUSR1, SIG_DFL);
    check("handles: a signal handler ends the wait with EINTR", r == -1 && err == EINTR && h_test_sigs == 1);

    // fork: the child has none; exec: the new program has none
    int pid = fork();
    if(pid == 0)
        exit(h_info(e, &in) == -1 && errno == EBADF ? 0 : 1);
    check("handles: not inherited by fork", fork_wait(pid) == 0 && h_info(e, &in) == 0);
    char num[16];
    snprintf(num, sizeof(num), "%d", e);
    char *a[] = {self, "hexec", num, NULL};
    check("handles: closed by exec", exec_child(self, a, environ) == 0);

    // The table is full at HANDLE_MAX (1024)
    static int many[1100];
    int n = 0;
    while(n < 1100 && (many[n] = h_duplicate(e, H_RIGHT_SAME_RIGHTS)) > 0)
        n++;
    err = errno;
    // (minus the startup handles: init gives systest its registry channel)
    check("handles: the table holds 1024, then EMFILE",
          n == 1024 - 2 - h_startup_handles(NULL, 0) && err == EMFILE);
    for(int i = 0; i < n; i++)
        h_close(many[i]);
    check("handles: all duplicates closed", h_info(e, &in) == 0 && in.handle_count == 1);

    // A closed entry's value doesn't come back
    int old = e2;
    h_close(e2);
    int e3 = h_event_create(0);
    check("handles: a new handle never has a closed one's value", e3 > 0 && e3 != old && h_info(old, &in) == -1);
    h_close(e3);
    h_close(e);
}

/* ---- The fd <-> handle bridge (kernel/proc/handle_fd.c) ---- */

static int hfd_fd;                  // the fd / handle the hfd_* threads use

static void *hfd_writer(void *arg) {
    (void) arg;
    msleep(40);
    write(hfd_fd, "w", 1);
    return NULL;
}

static void *hfd_closer(void *arg) {
    (void) arg;
    msleep(40);
    close(hfd_fd);
    return NULL;
}

static void *hfd_h_closer(void *arg) {
    (void) arg;
    msleep(40);
    h_close(hfd_fd);
    return NULL;
}

// The signals now (h_info), 0xFFFFFFFF on error
static uint32_t hfd_sigs(int h) {
    mx_object_info_t in;
    return h_info(h, &in) == 0 ? in.signals : 0xFFFFFFFF;
}

static void test_handle_fd() {
    mx_object_info_t in;
    uint32_t obs = 0;
    char buf[16];
    int p[2];
    pipe(p);

    int hr = h_from_fd(p[0], H_RIGHT_SAME_RIGHTS), hw = h_from_fd(p[1], H_RIGHT_SAME_RIGHTS);
    check("handle fd: h_from_fd of a pipe's read end, rights as opened",
          hr > 2048 && h_info(hr, &in) == 0 && in.type == H_TYPE_FD &&
          in.rights == (H_RIGHTS_FD | H_RIGHT_READ) && in.handle_count == 1);
    check("handle fd: write end", hw > 2048 && h_info(hw, &in) == 0 && in.rights == (H_RIGHTS_FD | H_RIGHT_WRITE));
    check("handle fd: h_from_fd of a closed fd / a handle EBADF",
          h_from_fd(60, H_RIGHT_SAME_RIGHTS) == -1 && errno == EBADF &&
          h_from_fd(hr, H_RIGHT_SAME_RIGHTS) == -1 && errno == EBADF);
    check("handle fd: rights beyond the open file EINVAL",
          h_from_fd(p[0], H_RIGHT_WRITE) == -1 && errno == EINVAL &&
          h_from_fd(p[0], H_RIGHT_SIGNAL) == -1 && errno == EINVAL);
    int hwait = h_from_fd(p[0], H_RIGHT_WAIT);
    check("handle fd: a subset of the rights", hwait > 0 && h_info(hwait, &in) == 0 && in.rights == H_RIGHT_WAIT);
    uint64_t koid = in.koid;
    check("handle fd: the object is the open file: two handles of one fd have one koid",
          h_info(hr, &in) == 0 && in.koid != 0 && in.koid == koid && in.handle_count == 2);

    // Signals follow poll
    check("handle fd: empty pipe: read end not readable, write end writable",
          hfd_sigs(hr) == 0 && hfd_sigs(hw) == H_SIGNAL_WRITABLE &&
          h_wait_one(hr, H_SIGNAL_READABLE, 0, &obs) == -1 && errno == ETIMEDOUT &&
          h_wait_one(hw, H_SIGNAL_WRITABLE, 0, &obs) == 0 && obs == H_SIGNAL_WRITABLE);
    check("handle fd: h_signal on an fd handle needs SIGNAL (EACCES)",
          h_signal(hr, 0, H_SIGNAL_USER(0)) == -1 && errno == EACCES);

    // h_wait_many on an event and a pipe: a write by another thread wakes it
    int e = h_event_create(0);
    h_wait_item_t it[3] = {
        {e, H_SIGNAL_SIGNALED, 0xFFFF, 0},
        {hr, H_SIGNAL_READABLE | H_SIGNAL_PEER_CLOSED, 0xFFFF, 0},
        {hwait, H_SIGNAL_PEER_CLOSED, 0xFFFF, 0},
    };
    pthread_t th;
    hfd_fd = p[1];
    unsigned long t0 = ticks();
    pthread_create(&th, NULL, hfd_writer, NULL);
    int r = h_wait_many(it, 3, 5000000000LL);
    unsigned long dt = ticks() - t0;
    pthread_join(th, NULL);
    check("handle fd: wait_many on an event + a pipe, woken by a write",
          r == 1 && it[0].pending == 0 && it[1].pending == H_SIGNAL_READABLE &&
          it[2].pending == H_SIGNAL_READABLE && dt >= 30 && dt < 4000);
    check("handle fd: poll sees the same", poll1(p[0], POLLIN, 0) == POLLIN);
    h_signal(e, 0, H_SIGNAL_SIGNALED);
    check("handle fd: the event and the pipe together", h_wait_many(it, 3, 0) == 2);
    h_signal(e, H_SIGNAL_SIGNALED, 0);

    // fd_from_h: a new fd for the same open file
    int fd = fd_from_h(hr, 0);
    check("handle fd: fd_from_h gives a new fd that reads the pipe",
          fd >= 0 && fd != p[0] && read(fd, buf, sizeof(buf)) == 1 && buf[0] == 'w' && hfd_sigs(hr) == 0);
    check("handle fd: the new fd has no FD_CLOEXEC", fcntl(fd, F_GETFD) == 0);
    close(fd);
    fd = fd_from_h(hr, O_CLOEXEC);
    check("handle fd: fd_from_h O_CLOEXEC", fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC);
    close(fd);
    check("handle fd: fd_from_h bad flags EINVAL / not an fd object EINVAL / bad handle EBADF",
          fd_from_h(hr, 1) == -1 && errno == EINVAL && fd_from_h(e, 0) == -1 && errno == EINVAL &&
          fd_from_h(p[0], 0) == -1 && errno == EBADF);
    int nodup = h_duplicate(hr, H_RIGHT_READ | H_RIGHT_WAIT);
    int noread = h_duplicate(hr, H_RIGHT_DUPLICATE | H_RIGHT_WAIT);
    check("handle fd: fd_from_h needs DUPLICATE and the file's access rights (EACCES)",
          fd_from_h(nodup, 0) == -1 && errno == EACCES && fd_from_h(noread, 0) == -1 && errno == EACCES &&
          fd_from_h(hwait, 0) == -1 && errno == EACCES);
    h_close(nodup);
    h_close(noread);

    // A handle keeps the file open: the reader sees the end only when the last goes
    close(p[1]);
    check("handle fd: the fd closed, the handle still writes", hfd_sigs(hr) == 0 && hfd_sigs(hw) == H_SIGNAL_WRITABLE);
    int wfd = fd_from_h(hw, 0);
    check("handle fd: fd_from_h of the handle after close(fd)",
          wfd >= 0 && write(wfd, "z", 1) == 1 && read(p[0], buf, 1) == 1 && buf[0] == 'z');
    close(wfd);
    hfd_fd = hw;
    t0 = ticks();
    pthread_create(&th, NULL, hfd_h_closer, NULL);
    r = h_wait_one(hr, H_SIGNAL_PEER_CLOSED, 5000000000LL, &obs);
    dt = ticks() - t0;
    pthread_join(th, NULL);
    check("handle fd: h_close of the last writer: PEER_CLOSED (POLLHUP), woken",
          r == 0 && (obs & H_SIGNAL_PEER_CLOSED) && dt >= 30 && dt < 4000 &&
          (poll1(p[0], POLLIN, 0) & POLLHUP) && read(p[0], buf, 1) == 0);
    h_close(hr);
    h_close(hwait);
    close(p[0]);

    // The write end sees ERROR when the reader is gone (like POLLERR)
    pipe(p);
    hw = h_from_fd(p[1], H_RIGHT_SAME_RIGHTS);
    hfd_fd = p[0];
    pthread_create(&th, NULL, hfd_closer, NULL);
    r = h_wait_one(hw, H_SIGNAL_ERROR, 5000000000LL, &obs);
    pthread_join(th, NULL);
    check("handle fd: pipe reader closed: ERROR on the write end", r == 0 && obs == H_SIGNAL_ERROR);
    h_close(hw);
    close(p[1]);

    // A pty: master and slave
    int m, s;
    if(openpty(&m, &s, NULL, NULL, NULL) == 0) {
        int hm = h_from_fd(m, H_RIGHT_SAME_RIGHTS), hs = h_from_fd(s, H_RIGHT_SAME_RIGHTS);
        check("handle fd: pty: nothing to read yet",
              hm > 0 && hs > 0 && hfd_sigs(hs) == H_SIGNAL_WRITABLE && hfd_sigs(hm) == H_SIGNAL_WRITABLE);
        hfd_fd = m;
        h_wait_item_t pt[2] = {{hm, H_SIGNAL_READABLE, 0, 0}, {hs, H_SIGNAL_READABLE, 0, 0}};
        pthread_create(&th, NULL, hfd_writer, NULL);
        // "w" echoes on the master at once; the slave gets it only after the newline
        r = h_wait_many(pt, 2, 5000000000LL);
        pthread_join(th, NULL);
        check("handle fd: pty: typed key echoes: master READABLE, slave not (no line yet)",
              r == 1 && (pt[0].pending & H_SIGNAL_READABLE) && !(pt[1].pending & H_SIGNAL_READABLE));
        write(m, "\n", 1);
        check("handle fd: pty: a line: slave READABLE",
              h_wait_one(hs, H_SIGNAL_READABLE, 1000000000LL, &obs) == 0 && read(s, buf, sizeof(buf)) == 2);
        drain(m, buf, sizeof(buf));
        // The master's last reference goes: the slave hangs up
        close(m);
        check("handle fd: pty: the handle keeps the master", !(hfd_sigs(hs) & H_SIGNAL_PEER_CLOSED));
        hfd_fd = hm;
        pthread_create(&th, NULL, hfd_h_closer, NULL);
        r = h_wait_one(hs, H_SIGNAL_PEER_CLOSED, 5000000000LL, &obs);
        pthread_join(th, NULL);
        check("handle fd: pty: master handle closed: slave PEER_CLOSED", r == 0 && (obs & H_SIGNAL_PEER_CLOSED));
        h_close(hs);
        close(s);
    } else
        check("handle fd: openpty", 0);

    // A unix socket pair
    int sv[2];
    if(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
        int h0 = h_from_fd(sv[0], H_RIGHT_SAME_RIGHTS);
        check("handle fd: socket: writable, not readable",
              h0 > 0 && h_info(h0, &in) == 0 && in.rights == (H_RIGHTS_FD | H_RIGHT_READ | H_RIGHT_WRITE) &&
              hfd_sigs(h0) == H_SIGNAL_WRITABLE);
        hfd_fd = sv[1];
        pthread_create(&th, NULL, hfd_writer, NULL);
        r = h_wait_one(h0, H_SIGNAL_READABLE, 5000000000LL, &obs);
        pthread_join(th, NULL);
        check("handle fd: socket: the peer writes: READABLE", r == 0 && (obs & H_SIGNAL_READABLE) &&
              read(sv[0], buf, sizeof(buf)) == 1);
        pthread_create(&th, NULL, hfd_closer, NULL);
        r = h_wait_one(h0, H_SIGNAL_PEER_CLOSED, 5000000000LL, &obs);
        pthread_join(th, NULL);
        check("handle fd: socket: the peer closes: PEER_CLOSED + ERROR",
              r == 0 && (obs & H_SIGNAL_PEER_CLOSED) && (obs & H_SIGNAL_ERROR));
        int fd2 = fd_from_h(h0, 0);
        check("handle fd: socket: fd_from_h gives a socket",
              fd2 >= 0 && fstat(fd2, &(struct stat){0}) == 0 && read(fd2, buf, 1) == 0);
        close(fd2);
        h_close(h0);
        close(sv[0]);
    } else
        check("handle fd: socketpair", 0);

    // One event loop: a channel (step 2 object) and a pipe in one h_wait_many
    int ch[2];
    pipe(p);
    if(h_channel_create(0, ch) == 0) {
        int hp = h_from_fd(p[0], H_RIGHT_SAME_RIGHTS);
        h_wait_item_t mix[2] = {{ch[1], H_SIGNAL_READABLE, 0, 0}, {hp, H_SIGNAL_READABLE, 0, 0}};
        int ok1 = h_channel_write(ch[0], "m", 1, NULL, 0) == 0 && h_wait_many(mix, 2, 1000000000LL) == 1 &&
                  (mix[0].pending & H_SIGNAL_READABLE) && !(mix[1].pending & H_SIGNAL_READABLE);
        uint32_t nb = 0, nh = 0;
        h_channel_read(ch[1], buf, sizeof(buf), NULL, 0, &nb, &nh);
        write(p[1], "p", 1);
        int ok2 = h_wait_many(mix, 2, 1000000000LL) == 1 && !(mix[0].pending & H_SIGNAL_READABLE) &&
                  (mix[1].pending & H_SIGNAL_READABLE);
        check("handle fd: a channel and a pipe in one h_wait_many", ok1 && ok2 && nb == 1);
        h_close(hp);
        h_close(ch[0]);
        h_close(ch[1]);
    } else
        check("handle fd: h_channel_create", 0);
    close(p[0]);
    close(p[1]);

    // A file without a poll hook (the console here) works too
    int hf = h_from_fd(1, H_RIGHT_WAIT);
    check("handle fd: stdout", hf > 0);
    h_close(hf);
    h_close(e);
}

static void test_init(char *self) {
    static char buf[4096];
    char path[64];
    read_text("/proc/1/status", buf, sizeof(buf));
    check("init: pid 1 is the program init, leads session 1",
          has(buf, "init") && has(buf, "Type:           program") && number_after(buf, "Pgid:") == 1);
    int alive = kill(1, SIGKILL) == 0 && kill(1, SIGHUP) == 0 && kill(1, SIGINT) == 0;
    msleep(100);
    read_text("/proc/1/status", buf, sizeof(buf));
    check("init: SIGKILL and the signals it doesn't catch don't end it",
          alive && has(buf, "Type:           program") && !has(buf, "State:          stopped"));

    // A child whose parent ended belongs to init, which removes it when it ends
    int p[2], g = 0;
    pipe(p);
    int pid = fork();
    if(pid == 0) {
        int c = fork();
        if(c == 0) {
            msleep(300);
            exit(0);
        }
        write(p[1], &c, sizeof(c));
        exit(0);
    }
    read(p[0], &g, sizeof(g));
    close(p[0]);
    close(p[1]);
    fork_wait(pid);
    snprintf(path, sizeof(path), "/proc/%d/status", g);
    read_text(path, buf, sizeof(buf));
    check("init: adopts an orphan", g > 0 && number_after(buf, "PPid:") == 1);
    int gone = 0;
    for(int i = 0; i < 60 && !gone; i++) {
        msleep(50);
        gone = path_type(path) == STAT_NONE;
    }
    check("init: removes the orphan that ended", gone);

    if(path_type("/system/core/init") != STAT_FILE) {
        printf("init: no /system/core/init, the configuration is not checked\n");
        return;
    }
    static char conf[1024];
    snprintf(conf, sizeof(conf),
             "# a test configuration\n"
             "  :  t          : wait     : %s code 5\n"
             "  :  t,/no/such : wait     : %s code 6\n"
             "  :  t,!/tmp    : wait     : %s code 6\n"
             "  :  default    : once     : %s code 7\n"
             "  :  t, other   : wait     : \"%s\" say \"two words\"\n"
             "  :  t          : wait     : systest say via-PATH\n"
             "ttyS0 : t       : respawn  : %s code 8\n"
             "bad line\n"
             "  :  t          : poweroff :\n",
             self, self, self, self, self, self);
    write_file("/tmp/init-test.cfg", conf);
    char *dry[] = {"/system/core/init", "-n", "-f", "/tmp/init-test.cfg", "x", "t", NULL};
    int code = run_capture(dry, buf, sizeof(buf));
    check("init -n: the mode, the entries for it, a bad line reported",
          code == 0 && has(buf, "mode t") && has(buf, "console:wait:") && has(buf, "code 5") &&
          !has(buf, "code 6") && !has(buf, "code 7") && has(buf, "ttyS0:respawn:") &&
          has(buf, "line 9") && has(buf, "console:poweroff:"));
    char *run[] = {"/system/core/init", "-f", "/tmp/init-test.cfg", "t", NULL};
    code = run_capture(run, buf, sizeof(buf));
    check("init: wait entries in order, then power off (not pid 1: it ends)",
          code == 0 && has(buf, "code 5 ended with code 5") && has(buf, "two words\n") &&
          has(buf, "init: power off") && !has(buf, "code 8"));
    check("init: a name is looked for in PATH (MYOS_PATH from the kernel)",
          has(buf, "via-PATH\n") && getenv("PATH") && strstr(getenv("PATH"), MYOS_PATH));
    check("find_program: a name or a directory in /apps is the program inside",
          find_program("term", buf, sizeof(buf)) && strcmp(buf, "/apps/term/term") == 0 &&
          find_program("/apps/term", buf, sizeof(buf)) && strcmp(buf, "/apps/term/term") == 0);
    // Without its .desktop a program is missing in the Start menu
    check("the .desktop files with another name than their program are on the disk",
          access("/apps/term/terminal.desktop", R_OK) == 0 &&
          access("/apps/fileman/files.desktop", R_OK) == 0);
    remove("/tmp/init-test.cfg");
}

static void test_bad_pointers() {
    // The kernel must refuse pointers that are not in the program's memory
    check("open with a kernel address", fopen((char *) 0x100000, "r") == NULL);
    // read() directly: fread copies through its own buffer in the program
    int fd = open("/proc/version", O_RDONLY);
    if(fd >= 0) {
        check("read into kernel memory refused", read(fd, (void *) 0x100000, 16) == -1 && errno == EFAULT);
        check("read into unmapped memory refused", read(fd, (void *) 0x7000000000, 16) == -1 && errno == EFAULT);
        close(fd);
    }
    check("clock_gettime into kernel memory refused",
          clock_gettime(CLOCK_REALTIME, (struct timespec *) 0x200000) == -1 && errno == EFAULT);
}

/* ------------------------------------------------------------------------- */
/* Ground work for threads: thread pointer (TLS), auxiliary vector, futex     */
/* ------------------------------------------------------------------------- */

static char **start_envp;       // main's envp: the auxiliary vector follows it

static unsigned long fs_read0() {
    unsigned long v;
    asm volatile("mov %%fs:0, %0" : "=r" (v));
    return v;
}

static unsigned long aux_get(unsigned long type) {
    char **e = start_envp;
    while(*e)
        e++;
    for(unsigned long *a = (unsigned long *) (e + 1); a[0] != 0; a += 2)
        if(a[0] == type)
            return a[1];
    return 0;
}

// Run after execve: a new program gets its own TLS block from crt0
static int exec_tls_ok() {
    unsigned long fs = 0;
    if(arch_prctl(ARCH_GET_FS, (unsigned long) &fs) != 0 || fs == 0 || fs_read0() != fs)
        return 0;
    errno = 0;
    return open("/no/such/file", O_RDONLY) < 0 && errno == ENOENT;
}

static long fwait(int *w, int val, long ms, int priv) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    return futex(w, FUTEX_WAIT | (priv ? FUTEX_PRIVATE_FLAG : 0), val, ms >= 0 ? &ts : NULL, NULL, 0);
}

static void test_threads_prep(char *self) {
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
        char *a[] = { "systest", "exectls", NULL };
        execve(self, a, environ);
        exit(99);
    }
    check("tls: exec starts with a TLS block of its own", fork_wait(pid) == 0);

    // The auxiliary vector after envp
    extern void _start();
    unsigned long phdr = aux_get(3), phnum = aux_get(5), rnd = aux_get(25);
    int has_tls = 0;
    for(unsigned long i = 0; phdr && i < phnum; i++)
        if(*(unsigned int *) (phdr + i * aux_get(4)) == 7)
            has_tls = 1;
    check("auxv: AT_PAGESZ, AT_ENTRY, AT_RANDOM, AT_PHDR with PT_TLS",
          aux_get(6) == 4096 && aux_get(9) == (unsigned long) &_start && rnd != 0 &&
          (((unsigned long *) rnd)[0] | ((unsigned long *) rnd)[1]) != 0 && has_tls);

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
    pid = fork();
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

// Run explicitly with "systest mmbench". Reserve and release the raw break
// without calling libc allocation routines while the reservation is live.
static int memory_bench(void) {
    const char *names[] = {"brk-sparse", "brk-full", "map-private", "map-shared", "many-vmas"};
    const long size = 16 * MB;
    mx_memory_info_t before, reserved, touched;
    mem_info(&before);
    volatile char *sample = raw_sbrk(size);
    if(sample == MAP_FAILED)
        return 1;
    mem_info(&reserved);
    for(long i = 0; i < size; i += MB)
        sample[i] = 1;
    mem_info(&touched);
    if(raw_sbrk(-size) == (void *)-1)
        return 1;
    printf("mmbench RAM: reserved %ld KiB, after 16 touches %ld KiB\n",
           (long)before.free_kb - (long)reserved.free_kb,
           (long)before.free_kb - (long)touched.free_kb);
    for(int mode = 0; mode < 5; mode++) {
        long times[9];
        for(int pass = -1; pass < 9; pass++) {
            long t = now_ns(CLOCK_MONOTONIC);
            if(mode == 4) {
                void *maps[128];
                for(int i = 0; i < 128; i++) {
                    maps[i] = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                   MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
                    if(maps[i] == MAP_FAILED)
                        return 1;
                    *(volatile char *)maps[i] = 1;
                }
                for(int i = 127; i >= 0; i--)
                    if(munmap(maps[i], 4096))
                        return 1;
            } else {
                void *ptr = mode < 2 ? raw_sbrk(size) :
                    mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS |
                         (mode == 2 ? MAP_PRIVATE : MAP_SHARED), -1, 0);
                if(ptr == MAP_FAILED)
                    return 1;
                volatile char *p = ptr;
                for(long i = 0; i < size; i += mode ? 4096 : MB) {
                    if(p[i] != 0)
                        return 1;
                    p[i] = 1;
                }
                if(mode < 2 ? raw_sbrk(-size) == (void *)-1 : munmap(ptr, size) != 0)
                    return 1;
            }
            t = now_ns(CLOCK_MONOTONIC) - t;
            if(pass >= 0) {
                int i = pass;
                while(i && times[i-1] > t) {
                    times[i] = times[i-1];
                    i--;
                }
                times[i] = t;
            }
        }
        printf("mmbench %s median %ld us (min %ld, max %ld)\n",
               names[mode], times[4]/1000, times[0]/1000, times[8]/1000);
    }
    return 0;
}

/*
 * The groups of tests, in this order. None needs what another one leaves behind, so each
 * can run alone and several machines can share them (test/run.py)
 */
typedef void check_t(char *what, int ok);
static const struct test_group {
    const char *name;
    union {
        void (*plain)(void);
        void (*self)(char *self);
        void (*check)(check_t *check);
        void (*both)(char *self, check_t *check);
    } run;
    enum { PLAIN, SELF, CHECK, BOTH } takes;
} test_groups[] = {
    { "files", { .plain = test_files }, PLAIN },
    { "spawn", { .self = test_spawn }, SELF },
    { "fork", { .plain = test_fork }, PLAIN },
    { "ids", { .plain = test_smp_prep }, PLAIN },
    { "tls", { .self = test_threads_prep }, SELF },
    { "threads", { .both = test_threads }, BOTH },
    { "exec", { .self = test_exec }, SELF },
    { "vfs", { .plain = test_vfs }, PLAIN },
    { "posix", { .plain = test_posix_files }, PLAIN },
    { "io", { .self = test_io }, SELF },
    { "proc", { .plain = test_hw }, PLAIN },
    { "tree", { .plain = test_tree }, PLAIN },
    { "float", { .self = test_float }, SELF },
    { "stack", { .self = test_stack }, SELF },
    { "signals", { .self = test_signals }, SELF },
    { "abi", { .self = test_abi }, SELF },
    { "linux", { .plain = test_linux_calls }, PLAIN },
    { "musl", { .self = test_musl }, SELF },
    { "dynamic", { .self = test_dynamic }, SELF },
    { "cpp", { .self = test_cpp }, SELF },
    { "env", { .self = test_env }, SELF },
    { "time", { .self = test_time }, SELF },
    { "cpus", { .plain = test_cpus }, PLAIN },
    { "parallel", { .plain = test_cpus_parallel }, PLAIN },
    { "affinity", { .plain = test_smp_affinity_width }, PLAIN },
    { "sched", { .plain = test_sched }, PLAIN },
    { "pointers", { .plain = test_bad_pointers }, PLAIN },
    { "mmap", { .self = test_mmap }, SELF },
    { "fb", { .plain = test_fb }, PLAIN },
    { "input", { .plain = test_input }, PLAIN },
    { "poll", { .self = test_poll }, SELF },
    { "shm", { .self = test_shm }, SELF },
    { "sockets", { .plain = test_sockets }, PLAIN },
    { "inet", { .plain = test_inet }, PLAIN },
    { "pty", { .plain = test_pty }, PLAIN },
    { "pty-apps", { .plain = test_pty_apps }, PLAIN },
    { "console", { .plain = test_console }, PLAIN },
    { "screen", { .plain = test_keys_screen }, PLAIN },
    { "seat", { .plain = test_seat }, PLAIN },
    { "handles", { .self = test_handles }, SELF },
    { "kobjects", { .both = test_kobjects }, BOTH },
    { "ports", { .check = test_ports }, CHECK },
    { "handle-fd", { .plain = test_handle_fd }, PLAIN },
    { "tasks", { .both = test_tasks }, BOTH },
    { "subjects", { .both = test_subjects }, BOTH },
    { "drivers", { .check = test_drivers }, CHECK },
    { "audio", { .check = test_audio }, CHECK },
    { "init", { .self = test_init }, SELF },
    { "wpa2", { .check = test_wpa2 }, CHECK },
};

// Is name one of the words of list, which has commas between them?
static int in_list(const char *name, const char *list) {
    unsigned n = strlen(name);
    for(; list; list = strchr(list, ',') ? strchr(list, ',') + 1 : NULL)
        if(strncmp(list, name, n) == 0 && (list[n] == ',' || list[n] == 0))
            return 1;
    return 0;
}

static int group_wanted(const char *name, const char *only) {
    return only[0] == '-' ? !in_list(name, only + 1) : in_list(name, only);
}

// A wrong name must not pass as a test that found nothing
static int groups_known(const char *only) {
    int words = 1, known = 0;
    for(const char *p = only; *p; p++)
        words += *p == ',';
    for(unsigned i = 0; i < sizeof(test_groups) / sizeof(test_groups[0]); i++)
        known += in_list(test_groups[i].name, only + (only[0] == '-'));
    if(known == words)
        return 1;
    printf("systest: not all of these are groups of tests: %s\nThe groups:", only);
    for(unsigned i = 0; i < sizeof(test_groups) / sizeof(test_groups[0]); i++)
        printf(" %s", test_groups[i].name);
    printf("\n");
    return 0;
}

static void call_group(const struct test_group *g, char *self) {
    switch(g->takes) {
        case PLAIN: g->run.plain(); break;
        case SELF:  g->run.self(self); break;
        case CHECK: g->run.check(check); break;
        case BOTH:  g->run.both(self, check); break;
    }
}

/*
 * These count free memory, and the first use of some things takes a page or two that stay
 * taken. After the groups before them that has happened; chosen alone they would count it as
 * lost, so they run once without a word first (what is really lost is lost every time)
 */
#define REHEARSED "io,shm,sockets,pty"

static void rehearse(const struct test_group *g, char *self) {
    int out = dup(1), before = failed, null = open("/dev/null", O_WRONLY);
    dup2(null, 1);
    close(null);
    call_group(g, self);
    dup2(out, 1);
    close(out);
    failed = before;
}

static void run_group(const struct test_group *g, char *self) {
    unsigned long start = ticks();
    call_group(g, self);
    printf("systest: group %s took %lu ms\n", g->name, ticks() - start);
}

int main(int argc, char **argv, char **envp) {
    // Tests fork, change descriptor 1 and are killed: nothing may wait in a buffer
    setvbuf(stdout, NULL, _IONBF, 0);
    if(argc == 2 && strcmp(argv[1], "mmbench") == 0)
        return memory_bench();
    if(argc > 1 && strcmp(argv[1], "drvbench") == 0)
        return driver_bench(argv[0], argv[2]);
    if(argc == 2 && strcmp(argv[1], "smp-check") == 0) {
        test_smp_affinity_width();
        printf("%d tests failed\n", failed);
        return failed != 0;
    }
    start_envp = envp;
    if(argc > 1 && strcmp(argv[1], "desktop-client") == 0) {
        test_compositor();
        test_compositor_shell();
        return failed;
    }
    if(argc > 1 && strcmp(argv[1], "desktop-verify") == 0)
        return desktop_verify();
    if(argc > 1 && strcmp(argv[1], "desktop-shell") == 0)
        return gui_shell_child();
    if(argc > 1 && strcmp(argv[1], "loop") == 0) {
        for(int i = 0; ; i++) {
            printf("[%d] %d\n", getpid(), i);
            sleep(1);
        }
    }
    if(argc > 1 && strcmp(argv[1], "guishell") == 0)
        return gui_shell_child();
    if(argc > 2 && strcmp(argv[1], "code") == 0)
        return atoi(argv[2]);
    if(argc > 2 && strcmp(argv[1], "fpu") == 0)
        return spin(atof(argv[2])) ? 0 : 1;
    if(argc > 2 && strcmp(argv[1], "say") == 0) {
        printf("%s\n", argv[2]);
        return 0;
    }
    if(argc > 1 && strcmp(argv[1], "flood") == 0) {
        while(1)
            printf("flood flood flood flood flood flood flood flood\n");
    }
    if(argc > 1 && strcmp(argv[1], "spin") == 0) {
        while(1);   // no system calls at all
    }
    if(argc > 1 && strcmp(argv[1], "ls") == 0) {
        list(argc > 2 ? argv[2] : ".");
        return 0;
    }
    if(argc > 1 && strcmp(argv[1], "catch") == 0) {
        signal(SIGTERM, exit_on_signal);
        while(1)
            msleep(1000);
    }
    if(argc > 1 && strcmp(argv[1], "segv") == 0) {
        signal(SIGSEGV, exit_on_signal);
        *(volatile int *) 0x100000 = 1;
        return 0;
    }
    if(argc > 1 && strcmp(argv[1], "fpe") == 0) {
        volatile int zero = 0;
        return 10 / zero;
    }
    if(argc > 1 && strcmp(argv[1], "noint") == 0) {
        signal(SIGINT, SIG_IGN);
        while(1)
            msleep(1000);
    }
    if(argc > 2 && strcmp(argv[1], "busy") == 0) {
        spin_ms(strtol(argv[2], NULL, 10));
        return 0;
    }
    if(argc > 2 && strcmp(argv[1], "getenv") == 0) {
        char *v = getenv(argv[2]);
        return v ? atoi(v) : 0;
    }
    // Run by test_exec in a new program after execve
    if(argc > 2 && strcmp(argv[1], "execpid") == 0)
        return getpid() == atoi(argv[2]) ? 0 : 1;
    if(argc > 1 && strcmp(argv[1], "execargs") == 0) {
        int n = 0;
        while(environ && environ[n])
            n++;
        int ok = argc == 5 && strcmp(argv[0], "first") == 0 && strcmp(argv[2], "with space") == 0 &&
                 argv[3][0] == 0 && strcmp(argv[4], "last") == 0 && argv[5] == NULL && n == 2 &&
                 strcmp(getenv("MYOS_A"), "1") == 0 && strcmp(getenv("MYOS_B"), "two words") == 0;
        return ok ? 0 : 1;
    }
    if(argc > 2 && strcmp(argv[1], "execargc") == 0) {
        // argv[2]: the expected argc (0: also an empty environment)
        int want = atoi(argv[2]);
        if(want == 0)
            return (argc == 3 && (environ == NULL || environ[0] == NULL)) ? 0 : 1;
        return (argc == want && argv[argc] == NULL) ? 0 : 1;
    }
    if(argc > 1 && strcmp(argv[1], "execmaps") == 0)
        return count_maps(EXEC_MAP, 4096) == 0 ? 0 : 1;
    if(argc > 3 && strcmp(argv[1], "execfds") == 0) {
        // argv[2] had FD_CLOEXEC (closed now), argv[3] didn't (still open)
        return (fcntl(atoi(argv[2]), F_GETFD) == -1 && errno == EBADF && fcntl(atoi(argv[3]), F_GETFD) == 0) ? 0 : 1;
    }
    if(argc > 1 && strcmp(argv[1], "execcwd") == 0) {
        char cwd[256];
        return (getcwd(cwd, sizeof(cwd)) != NULL && strcmp(cwd, "/tmp") == 0) ? 0 : 1;
    }
    if(argc > 2 && strcmp(argv[1], "execready") == 0) {
        int fd = atoi(argv[2]);
        write(fd, "r", 1);
        close(fd);
        while(1)
            msleep(1000);
    }
    if(argc > 2 && strcmp(argv[1], "hexec") == 0) {
        mx_object_info_t in;
        return (h_info(atoi(argv[2]), &in) == -1 && errno == EBADF) ? 0 : 1;
    }
    if(argc > 1 && strcmp(argv[1], "htask") == 0)
        return task_child(argc, argv);
    if(argc > 1 && strcmp(argv[1], "subject") == 0)
        return subject_child(argc, argv);
    if(argc > 1 && strcmp(argv[1], "exectls") == 0)
        return exec_tls_ok() ? 0 : 1;
    if(argc > 1 && strcmp(argv[1], "overflow") == 0)
        return deep(1000000);
    if(argc > 1 && strcmp(argv[1], "crash") == 0) {
        *(volatile int *) 0x100000 = 1;
        return 0;
    }

    printf("pid %d\n", getpid());
    time_t now = time(NULL);
    struct tm *t = gmtime(&now);
    check("time: the clock is set", t != NULL && t->tm_year >= 124);

    unsigned long t0 = ticks();
    msleep(500);
    unsigned long dt = ticks() - t0;
    check("msleep(500)", dt >= 500 && dt < 700);

    check("100KB of stack", deep(100) == 5050);

    touch_own_memory();
    const char *only = argc > 1 ? argv[1] : getenv("systest");
    if(only && !groups_known(only))
        return 1;
    for(unsigned i = 0; i < sizeof(test_groups) / sizeof(test_groups[0]); i++)
        if(!only || group_wanted(test_groups[i].name, only)) {
            if(only && in_list(test_groups[i].name, REHEARSED))
                rehearse(&test_groups[i], argv[0]);
            run_group(&test_groups[i], argv[0]);
        }

    printf("%d tests failed\n", failed);
    return failed;
}
