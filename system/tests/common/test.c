/*
 * The part that all test programs have: main, the helpers of test.h
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <pty.h>
#include <system_calls.h>
#include <signal.h>
#include <time.h>
#include <fcntl.h>
#include <poll.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <myos.h>
#include <libsys.h>
#include "test.h"

char *test_self;
const char *test_name;
int test_failed;

void check(const char *what, int ok) {
    printf("%s: %s\n", what, ok ? "ok" : "FAILED");
    if(!ok)
        test_failed++;
}

// A file of /proc into buf, "" if it can't be read
void read_text(const char *path, char *buf, int max) {
    int fd = open(path, O_RDONLY), len = 0;
    long n;
    while(fd >= 0 && len < max - 1 && (n = read(fd, buf + len, max - 1 - len)) > 0)
        len += (int) n;
    if(fd >= 0)
        close(fd);
    buf[len] = 0;
}

// Reads the master until want appears (or ms pass): 1 if it did
int read_until(int fd, char *buf, long size, const char *want, int ms) {
    long total = 0;
    buf[0] = 0;
    unsigned long end = ticks() + ms;
    while(ticks() < end && !strstr(buf, want) && total < size - 1) {
        if(poll1(fd, POLLIN, 50) > 0) {
            long n = read(fd, buf + total, size - 1 - total);
            if(n <= 0)
                break;
            total += n;
            buf[total] = 0;
        }
    }
    return strstr(buf, want) != NULL;
}

// A child running argv on the slave side of a new pty, as a new session
int run_on_pty(int *master, char **argv) {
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

long drain(int fd, char *buf, long size) {
    long total = 0, n;
    int fl = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    while(total < size - 1 && (n = read(fd, buf + total, size - 1 - total)) > 0)
        total += n;
    fcntl(fd, F_SETFL, fl);
    buf[total] = 0;
    return total;
}

// The break moved with the bare system call: musl's sbrk refuses to, and its malloc
// has its own idea of the break, so it goes back before anything is allocated
void *raw_sbrk(long increment) {
    char *old = (char *) syscall(SYS_BRK, 0);
    if(increment && (char *) syscall(SYS_BRK, old + increment) != old + increment)
        return (void *) -1;
    return old;
}

sigset_t sigmask(int sig) {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, sig);
    return set;
}

void alarm_ms(long ms) {
    struct itimerval v = { { 0, 0 }, { ms / 1000, ms % 1000 * 1000 } };
    setitimer(ITIMER_REAL, &v, NULL);
}

/*
 * Free memory and the used kernel heap, for the checks that nothing is lost.
 * Without malloc or stdio: the C library's heap is made of mappings, and one more
 * of them would count as a loss. The page cache grows with every file that is read and
 * gives its pages back: they count as free
 */
void mem_info(mx_memory_info_t *s) {
    mx_handle_t system = MX_HANDLE_INVALID;
    memset(s, 0, sizeof(*s));
    mx_system_open(&system);
    mx_object_query(system, MX_INFO_MEMORY, s, sizeof(*s), NULL, NULL);
    mx_handle_close(system);
    s->free_kb += s->page_cache_kb;
}

void *system_records(uint32_t topic, uint32_t *n) {
    mx_handle_t system = MX_HANDLE_INVALID;
    uint32_t avail = 0, size = topic >> 16;
    *n = 0;
    mx_system_open(&system);
    mx_object_query(system, topic, NULL, 0, NULL, &avail);
    uint64_t bytes = ((uint64_t) avail + 16) * size;        // (it may grow meanwhile)
    void *list = calloc(1, bytes);
    mx_object_query(system, topic, list, bytes, n, NULL);
    mx_handle_close(system);
    return list;
}

// The heap is given in whole KB: a few bytes of another program can turn the last one
int nothing_lost(const mx_memory_info_t *before, const mx_memory_info_t *after) {
    return after->free_kb >= before->free_kb && after->kernel_heap_used_kb <= before->kernel_heap_used_kb + 1;
}

/*
 * The memory of the test itself comes on the first touch too: its zeroed data and
 * some of the stack now, so that they don't count as a loss later
 */
static void __attribute__((noinline)) touch_own_memory(void) {
    extern char __bss_start[], _end[];
    volatile char stack[64 * 1024];
    for(volatile char *p = __bss_start; p < _end; p += 4096)
        (void) *p;
    for(unsigned i = 0; i < sizeof(stack); i += 4096)
        stack[i] = 0;
}

// The kernel frees the last program that ended a moment later: waits for that
void mem_settled(const mx_memory_info_t *before, mx_memory_info_t *after) {
    for(int i = 0; i < 20; i++) {
        mem_info(after);
        if(nothing_lost(before, after))
            return;
        msleep(10);
    }
    printf("memory: %ld KB free, before %ld; kernel heap %ld KB, before %ld\n", (long) after->free_kb,
           (long) before->free_kb, (long) after->kernel_heap_used_kb, (long) before->kernel_heap_used_kb);
}

// The type of a path: STAT_NONE missing, STAT_DIR a directory, STAT_FILE anything else
int path_type(const char *path) {
    struct stat st;
    if(stat(path, &st) < 0)
        return STAT_NONE;
    return S_ISDIR(st.st_mode) ? STAT_DIR : STAT_FILE;
}

/**
 * Entry name of directory dir: its type (DT_*), -1 if it is not listed
 */
int dir_type_of(const char *dir, const char *name) {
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

int dir_has(const char *dir, const char *name, int is_dir) {
    int t = dir_type_of(dir, name);
    return t >= 0 && (t == DT_DIR) == is_dir;
}

// Entries of a directory without "." and "..", -1 if it can't be opened
int dir_count(const char *dir) {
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

// The exit code of the child, -1000 - sig if a signal ended it, -1 on error
int fork_wait(int pid) {
    int status = -1;
    if(pid <= 0 || waitpid(pid, &status, 0) != pid)
        return -1;
    return WIFSIGNALED(status) ? -1000 - WTERMSIG(status) : WEXITSTATUS(status);
}

// A forked child runs path: its exit code (100 + errno if execve failed)
int exec_child(char *path, char **argv, char **envp) {
    int pid = fork();
    if(pid == 0) {
        execve(path, argv, envp);
        exit(100 + errno);      // execve failed
    }
    return fork_wait(pid);
}

void exit_on_signal(int sig) {
    exit(40 + sig);
}

// The events that fd has, 0 when the time is over
int poll1(int fd, int events, int timeout) {
    struct pollfd p = { fd, (short) events, 0 };
    int r = poll(&p, 1, timeout);
    return r == 1 ? p.revents : r;
}

long now_ns(int clock) {
    struct timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec * 1000000000L + ts.tv_nsec;
}

// The number after label in text (-1 if missing)
long number_after(const char *text, const char *label) {
    int n = strlen(label);
    for(; *text; text++)
        if(strncmp(text, label, n) == 0)
            return strtol(text + n, NULL, 10);
    return -1;
}

// Computes (in the program, no system calls) for about ms milliseconds
void spin_ms(long ms) {
    long start = now_ns(CLOCK_MONOTONIC);
    volatile unsigned long x = 1;
    while(now_ns(CLOCK_MONOTONIC) - start < ms * 1000000L)
        for(int i = 0; i < 200000; i++)
            x = x * 6364136223846793005UL + 1442695040888963407UL;
}

// Runs fn in a child that catches SIGSEGV: its exit code (40 + SIGSEGV: it faulted)
int in_child(void (*fn)(void *), void *arg) {
    int pid = fork();
    if(pid == 0) {
        signal(SIGSEGV, exit_on_signal);
        fn(arg);
        exit(0);
    }
    return fork_wait(pid);
}

void touch_read(void *p) {
    volatile char c = *(volatile char *) p;
    (void) c;
}

void touch_write(void *p) {
    *(volatile char *) p = 1;
}

// A new file with this text
int write_file(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(fd < 0)
        return 0;
    long n = write(fd, text, strlen(text));
    close(fd);
    return n == (long) strlen(text);
}

// At most size bytes of a file, -1 if it can't be opened
int read_all(const char *path, char *buf, int size) {
    int fd = open(path, O_RDONLY);
    if(fd < 0)
        return -1;
    int n = (int) read(fd, buf, size);
    close(fd);
    return n;
}

// The whole file is this text
int file_is(const char *path, const char *want) {
    int n = strlen(want);
    char *buf = malloc(n + 2);
    int fd = open(path, O_RDONLY);
    long r = (fd >= 0) ? read(fd, buf, n + 1) : -1;
    close(fd);
    int ok = r == n && memcmp(buf, want, n) == 0;
    free(buf);
    return ok;
}

// Runs argv with stdout and stderr on a pipe: the exit code, the output in out
int run_output(char **argv, char **envp, char *out, int size) {
    int o[2];
    if(pipe(o) < 0)
        return -1;
    int pid = fork();
    if(pid == 0) {
        dup2(o[1], 1);
        dup2(o[1], 2);
        close(o[0]);
        close(o[1]);
        execve(argv[0], argv, envp);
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

static int mode_code(int argc, char **argv) {
    return argc > 2 ? atoi(argv[2]) : 1;
}

static int mode_say(int argc, char **argv) {
    printf("%s\n", argc > 2 ? argv[2] : "");
    return 0;
}

static int mode_sleep(int argc, char **argv) {
    (void) argc;
    (void) argv;
    while(1)
        msleep(1000);
}

// After exec: 0 if the pid is still argv[2]
static int mode_execpid(int argc, char **argv) {
    return argc > 2 && getpid() == atoi(argv[2]) ? 0 : 1;
}

static const test_mode_t common_modes[] = {
    { "code", mode_code },
    { "say", mode_say },
    { "sleep", mode_sleep },
    { "execpid", mode_execpid },
    { 0 }
};

static const test_mode_t *find_mode(const test_mode_t *m, const char *name) {
    for(; m->name; m++)
        if(strcmp(m->name, name) == 0)
            return m;
    return NULL;
}

// The next name of a list with commas, its length in len; NULL at the end
static const char *next_name(const char **list, int *len) {
    while(**list == ',')
        (*list)++;
    const char *name = *list;
    *len = strcspn(name, ",");
    *list += *len;
    return *len ? name : NULL;
}

static int is_name(const test_group_t *g, const char *name, int len) {
    return strncmp(g->name, name, len) == 0 && g->name[len] == 0;
}

static int groups_known(const char *list) {
    const char *name;
    int len;
    while((name = next_name(&list, &len)) != NULL) {
        const test_group_t *g = test_groups;
        while(g->name && !is_name(g, name, len))
            g++;
        if(g->name)
            continue;
        printf("%s: no group %.*s; there are:", test_name, len, name);
        for(g = test_groups; g->name; g++)
            printf(" %s", g->name);
        printf("\n");
        return 0;
    }
    return 1;
}

static int is_wanted(const test_group_t *g, const char *list) {
    const char *name;
    int len;
    if(list == NULL)
        return 1;
    while((name = next_name(&list, &len)) != NULL)
        if(is_name(g, name, len))
            return 1;
    return 0;
}

static void rehearse(const test_group_t *g) {
    int out = dup(1), before = test_failed, null = open("/dev/null", O_WRONLY);
    dup2(null, 1);
    close(null);
    g->run();
    dup2(out, 1);
    close(out);
    test_failed = before;
}

int main(int argc, char **argv) {
    // Tests fork, change descriptor 1 and are killed: nothing may wait in a buffer
    setvbuf(stdout, NULL, _IONBF, 0);
    test_self = argv[0];
    test_name = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];

    if(argc > 1) {
        const test_mode_t *m = find_mode(test_modes, argv[1]);
        if(m == NULL)
            m = find_mode(common_modes, argv[1]);
        if(m)
            return m->run(argc, argv);
    }
    const char *only = argc > 1 ? argv[1] : NULL;
    if(only && !groups_known(only))
        return 1;

    touch_own_memory();
    for(const test_group_t *g = test_groups; g->name; g++)
        if(is_wanted(g, only)) {
            unsigned long start = ticks();
            if(g->rehearse)
                rehearse(g);
            g->run();
            printf("%s: group %s took %lu ms\n", test_name, g->name, ticks() - start);
        }
    printf("%s: %d failed\n", test_name, test_failed);
    return test_failed < 100 ? test_failed : 100;
}
