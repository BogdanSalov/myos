/*
 * Making and ending processes: spawn, fork, waitpid, ids, the environment
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <system_calls.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <myos.h>
#include "proctest.h"

void test_spawn(void) {
    // 100 programs one after the other: the memory must be the same afterwards
    mx_memory_info_t before, after;
    mem_info(&before);
    int ok = 1;
    for(int i = 0; i < 100 && ok; i++) {
        int pid = spawn(test_self, "code 7", SPAWN_BACKGROUND);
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

    int pid = spawn(test_self, "spin", SPAWN_BACKGROUND);
    int status = 0;
    msleep(50);
    check("kill a child (SIGTERM)", pid > 0 && kill(pid, SIGTERM) == 0 && waitpid(pid, &status, 0) == pid &&
          WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
    check("waitpid without children", waitpid(-1, &status, WNOHANG) == -1);
    check("spawn a missing program fails", spawn("no/such/program", "", 0) == -1);
}

/*
 * Process ids, waitpid, zombies
 */
void test_ids(void) {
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
    // reader of its pipe sees the end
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

    // kill by id while the process ends and is removed: never a crash, ESRCH after
    a = fork();
    if(a == 0)
        exit(0);
    for(int i = 0; i < 200; i++)
        (void)kill(a, 0);
    fork_wait(a);
    check("kill: a removed process is ESRCH", kill(a, 0) == -1 && errno == ESRCH && kill(a, SIGTERM) == -1);
}

static int fork_global = 1;
static char fork_buf[3 * 4096];

void test_fork(void) {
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
 * Environment: given to the programs started with spawn
 */
void test_env(void) {
    setenv("MYOS_TEST", "42", 1);
    int status = 0;
    int pid = spawn(test_self, "getenv MYOS_TEST", SPAWN_BACKGROUND);
    check("a child gets the environment", pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 42);
    unsetenv("MYOS_TEST");
    pid = spawn(test_self, "getenv MYOS_TEST", SPAWN_BACKGROUND);
    check("a variable that was unset is not there", pid > 0 && waitpid(pid, &status, 0) == pid && status == 0);
}

// Ends with the number that a variable holds
int mode_getenv(int argc, char **argv) {
    char *v = argc > 2 ? getenv(argv[2]) : NULL;
    return v ? atoi(v) : 0;
}
