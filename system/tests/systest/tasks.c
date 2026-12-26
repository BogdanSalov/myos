/*
 * systest: process and thread handles (kernel/include/shared/handle.h, kernel/proc/task.c).
 * test_tasks(self, check) is called by main in systest.c; task_child() runs
 * the "htask ..." modes of the children it starts
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <handle.h>
#include <system_calls.h>
#include <sys/stat.h>
#include <termios.h>
#include <pty.h>
#include <sys/wait.h>
#include <myos.h>

typedef void (*check_fn)(char *what, int ok);
static check_fn check;

static void sleep_ms(long ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while(nanosleep(&ts, &ts) == -1 && errno == EINTR);
}

static int my_tid() {
    return (int) syscall(SYS_GETTID, 0, 0, 0, 0, 0);
}

static mx_object_info_t info_of(int h) {
    mx_object_info_t in;
    memset(&in, 0, sizeof(in));
    if(h_info(h, &in) < 0)
        in.type = 0xFFFF;
    return in;
}

static int closed(int h) {
    mx_object_info_t in;
    return h_info(h, &in) == -1 && errno == EBADF;
}

// Spawns "self htask <mode> [arg]" with the handles hv; the process handle
static int spawn_mode(char *self, char *mode, char *arg, int32_t *hv, uint32_t n) {
    char *argv[] = { self, "htask", mode, arg, NULL };
    return h_process_spawn(self, argv, NULL, hv, n, 0);
}

// Waits for TERMINATED (at most ms) and gives the info; 0 if it didn't end
static int wait_end(int h, int ms, mx_process_info_t *pi) {
    uint32_t obs = 0;
    if(h_wait_one(h, H_SIGNAL_TERMINATED, ms * 1000000LL, &obs) < 0 || !(obs & H_SIGNAL_TERMINATED))
        return 0;
    return h_process_info(h, pi) == 0 && (pi->flags & H_TASK_EXITED);
}

static int exists(int pid) {
    char path[32];
    struct stat st;
    snprintf(path, sizeof(path), "/proc/%d", pid);
    return stat(path, &st) == 0;
}

/* ------------------------------------------------------------------------- */
/* The children                                                              */
/* ------------------------------------------------------------------------- */

static int child_boot(void) {
    // The handles it was given, in order: a channel end and an event
    int32_t hv[4];
    int n = h_startup_handles(hv, 4);
    if(n != 2 || h_startup_handles(NULL, 0) != 2)
        return 10;
    if(info_of(hv[0]).type != H_TYPE_CHANNEL || info_of(hv[1]).type != H_TYPE_EVENT)
        return 11;
    // Only those: the values next to them are free
    if(!closed(hv[0] + 4) || !closed(hv[1] + 2))
        return 12;
    if(strcmp(getenv("HT") ? getenv("HT") : "", "1") != 0 || getenv("PATH") != NULL)
        return 13;
    char buf[16];
    uint32_t nb = 0, nh = 0;
    if(h_wait_one(hv[0], H_SIGNAL_READABLE, 2000000000LL, NULL) < 0 ||
       h_channel_read(hv[0], buf, sizeof(buf), NULL, 0, &nb, &nh) < 0 || nb != 4 || memcmp(buf, "ping", 4))
        return 14;
    // A handle to itself goes back with the answer
    int self = h_process_self();
    int32_t sent[1] = { self };
    if(self < 0 || h_channel_write(hv[0], "pong", 4, sent, 1) < 0)
        return 15;
    if(h_signal(hv[1], 0, H_SIGNAL_SIGNALED) < 0)
        return 16;
    return 0;
}

// Only stdin, stdout and stderr came with it
static int child_fds(void) {
    for(int fd = 3; fd < 64; fd++)
        if(fcntl(fd, F_GETFD) != -1 || errno != EBADF)
            return 20;
    return fcntl(1, F_GETFD) >= 0 ? 0 : 21;
}

// Started by spawn_handles (1000 with SPAWN_HANDLES): one channel end as startup handle 0
static int child_oldspawn(void) {
    int32_t hv[2];
    if(h_startup_handles(hv, 2) != 1 || info_of(hv[0]).type != H_TYPE_CHANNEL)
        return 50;
    return h_channel_write(hv[0], "hi", 2, NULL, 0) == 0 ? 0 : 51;
}

// Started with H_SPAWN_NEW_SESSION on a pty: leads a session and a group, the pty its terminal
static int child_session(void) {
    int me = getpid();
    if(getsid(0) != me || getpgrp() != me)
        return 60;
    if(tcgetsid(0) != me || tcgetpgrp(0) != me)
        return 61;
    return 0;
}

int task_child(int argc, char **argv) {
    char *mode = argc > 2 ? argv[2] : "";
    if(strcmp(mode, "exit") == 0)
        return atoi(argv[3]);
    if(strcmp(mode, "sleep") == 0) {
        sleep_ms(atoi(argv[3]));
        return 4;
    }
    if(strcmp(mode, "spin") == 0) {
        while(1)
            sleep_ms(1000);
    }
    if(strcmp(mode, "boot") == 0)
        return child_boot();
    if(strcmp(mode, "fds") == 0)
        return child_fds();
    if(strcmp(mode, "args") == 0)
        return (argc == 5 && strcmp(argv[3], "two words") == 0 && strcmp(argv[4], "x") == 0) ? 0 : 30;
    if(strcmp(mode, "exec") == 0) {
        // The startup handles end with the program that got them
        char *nargv[] = { argv[0], "htask", "nostartup", NULL };
        execve(argv[0], nargv, NULL);
        return 40;
    }
    if(strcmp(mode, "oldspawn") == 0)
        return child_oldspawn();
    if(strcmp(mode, "session") == 0)
        return child_session();
    if(strcmp(mode, "nostartup") == 0)
        return (h_startup_handles(NULL, 0) == 0 && closed(2049)) ? 0 : 41;
    return 99;
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                     */
/* ------------------------------------------------------------------------- */

static void test_self() {
    int p = h_process_self(), p2 = h_process_self(), t = h_thread_self();
    mx_object_info_t pi = info_of(p), ti = info_of(t);
    mx_process_info_t ppi;
    mx_thread_info_t tti;
    check("task: process_self is a process handle with its rights",
          p > 2048 && pi.type == H_TYPE_PROCESS && pi.rights == H_RIGHTS_PROCESS &&
          info_of(p2).koid == pi.koid && pi.signals == 0);
    check("task: process_info of self: pid, not ended",
          h_process_info(p, &ppi) == 0 && ppi.pid == getpid() && ppi.flags == 0);
    check("task: thread_self: tid and pid",
          t > 2048 && ti.type == H_TYPE_THREAD && ti.rights == H_RIGHTS_THREAD &&
          h_thread_info(t, &tti) == 0 && tti.tid == my_tid() && tti.pid == getpid() && tti.flags == 0);
    check("task: wrong type and missing rights",
          h_thread_info(p, &tti) == -1 && errno == EINVAL &&
          h_process_kill(t) == -1 && errno == EINVAL &&
          h_process_info(t, &ppi) == -1 && errno == EINVAL);
    int ro = h_duplicate(p, H_RIGHT_WAIT);
    check("task: kill and info need DESTROY / READ",
          ro > 0 && h_process_kill(ro) == -1 && errno == EACCES &&
          h_process_info(ro, &ppi) == -1 && errno == EACCES);
    h_close(ro);
    h_close(p);
    h_close(p2);
    h_close(t);
}

static void *thread_main(void *arg) {
    int *out = arg;
    out[0] = h_thread_self();
    out[1] = my_tid();
    sleep_ms(50);
    return NULL;
}

static void test_thread_end() {
    int out[2] = { -1, -1 };
    pthread_t th;
    if(pthread_create(&th, NULL, thread_main, out) != 0) {
        check("task: thread handle ends with its thread", 0);
        return;
    }
    while(__atomic_load_n(&out[0], __ATOMIC_SEQ_CST) == -1)
        sleep_ms(1);
    int h = out[0];
    mx_thread_info_t ti;
    int alive = h_thread_info(h, &ti) == 0 && ti.flags == 0 && !(info_of(h).signals & H_SIGNAL_TERMINATED);
    uint32_t obs = 0;
    int r = h_wait_one(h, H_SIGNAL_TERMINATED, 3000000000LL, &obs);
    pthread_join(th, NULL);
    check("task: thread handle ends with its thread",
          h > 0 && alive && r == 0 && (obs & H_SIGNAL_TERMINATED) &&
          h_thread_info(h, &ti) == 0 && (ti.flags & H_TASK_EXITED) && ti.tid == out[1] && ti.pid == getpid());
    h_close(h);
    // The main thread's handle is not terminated
    int m = h_thread_self();
    check("task: own thread not terminated", m > 0 && !(info_of(m).signals & H_SIGNAL_TERMINATED));
    h_close(m);
}

static void test_spawn_wait(char *self) {
    // TERMINATED and the exit code through the handle; the zombie goes with the handle
    mx_process_info_t pi;
    int h = spawn_mode(self, "exit", "7", NULL, 0);
    int ok = h > 0 && wait_end(h, 3000, &pi) && WIFEXITED(pi.status) && WEXITSTATUS(pi.status) == 7;
    int pid = pi.pid;
    check("task: spawn, TERMINATED, exit code 7", ok && pid > 0);
    check("task: an ended child stays until its handle closes", exists(pid));
    h_close(h);
    int st;
    check("task: closing the last handle reaps it", !exists(pid) && waitpid(pid, &st, WNOHANG) == -1 && errno == ECHILD);

    // waitpid works on a spawned child too, and the handle keeps the status
    h = spawn_mode(self, "exit", "5", NULL, 0);
    ok = h > 0 && h_process_info(h, &pi) == 0;
    pid = pi.pid;
    st = -1;
    int w = ok ? waitpid(pid, &st, 0) : -1;
    check("task: waitpid reaps a spawned child", w == pid && WIFEXITED(st) && WEXITSTATUS(st) == 5);
    check("task: the handle keeps the status after waitpid",
          wait_end(h, 100, &pi) && WEXITSTATUS(pi.status) == 5 && pi.pid == pid);
    h_close(h);

    // The handle closed while the child still runs: the kernel reaps it when it ends
    h = spawn_mode(self, "sleep", "100", NULL, 0);
    ok = h > 0 && h_process_info(h, &pi) == 0;
    pid = pi.pid;
    h_close(h);
    for(int i = 0; i < 100 && exists(pid); i++)
        sleep_ms(20);
    check("task: child whose handle was closed is reaped when it ends (no waitpid)", ok && !exists(pid));
    check("task: then waitpid has no such child", waitpid(pid, &st, WNOHANG) == -1 && errno == ECHILD);

    // h_wait_many: the process beside an event
    int ev = h_event_create(0);
    h = spawn_mode(self, "sleep", "50", NULL, 0);
    h_wait_item_t it[2] = { { ev, H_SIGNAL_SIGNALED, 0, 0 }, { h, H_SIGNAL_TERMINATED, 0, 0 } };
    int n = h_wait_many(it, 2, 3000000000LL);
    check("task: h_wait_many wakes on a process ending",
          n == 1 && it[1].pending & H_SIGNAL_TERMINATED && !(it[0].pending & H_SIGNAL_SIGNALED) &&
          h_process_info(h, &pi) == 0 && WEXITSTATUS(pi.status) == 4);
    h_close(h);
    h_close(ev);
}

static void test_spawn_kill(char *self) {
    mx_process_info_t pi;
    int h = spawn_mode(self, "spin", NULL, NULL, 0);
    sleep_ms(50);
    int alive = h > 0 && h_process_info(h, &pi) == 0 && pi.flags == 0;
    int r = h_process_kill(h);
    int ended = wait_end(h, 3000, &pi);
    check("task: h_process_kill ends it like SIGKILL",
          alive && r == 0 && ended && WIFSIGNALED(pi.status) && WTERMSIG(pi.status) == SIGKILL);
    check("task: kill of an ended process is 0", h_process_kill(h) == 0);
    h_close(h);
}

static void test_spawn_handles(char *self) {
    int ch[2];
    int ev = h_event_create(0);
    if(h_channel_create(0, ch) < 0 || ev < 0) {
        check("task: spawn passes handles", 0);
        return;
    }
    int32_t hv[2] = { ch[1], ev };
    // A failure keeps every handle with the caller
    char *argv[] = { self, "htask", "boot", NULL };
    char *envp[] = { "HT=1", NULL };
    int bad = h_process_spawn("/nonexistent/prog", argv, envp, hv, 2, 0);
    int keep = bad == -1 && errno == ENOENT && !closed(ch[1]) && !closed(ev);
    int32_t dup[2] = { ev, ev };
    bad = h_process_spawn(self, argv, envp, dup, 2, 0);
    keep = keep && bad == -1 && errno == EINVAL && !closed(ev);
    int nt = h_duplicate(ev, H_RIGHT_WAIT | H_RIGHT_DUPLICATE);
    int32_t nontr[2] = { ev, nt };
    bad = h_process_spawn(self, argv, envp, nontr, 2, 0);
    keep = keep && bad == -1 && errno == EACCES && !closed(ev) && !closed(nt);
    h_close(nt);
    bad = h_process_spawn(self, argv, envp, hv, 2, 0x80);
    keep = keep && bad == -1 && errno == EINVAL;
    bad = h_process_spawn("/config/init/init.cfg", argv, envp, hv, 2, 0);
    keep = keep && bad == -1 && errno == ENOEXEC && !closed(ch[1]) && !closed(ev);
    check("task: a failed spawn keeps the handles (ENOENT, twice, no TRANSFER, flags, no program)", keep);

    int ev_wait = h_duplicate(ev, H_RIGHT_WAIT);
    int h = h_process_spawn(self, argv, envp, hv, 2, 0);
    check("task: spawn moves the handles out of the caller", h > 0 && closed(ch[1]) && closed(ev));
    h_channel_write(ch[0], "ping", 4, NULL, 0);
    char buf[8];
    int32_t got[2] = { 0, 0 };
    uint32_t nb = 0, nh = 0;
    int r = h_wait_one(ch[0], H_SIGNAL_READABLE, 3000000000LL, NULL);
    if(r == 0)
        r = h_channel_read(ch[0], buf, sizeof(buf), got, 2, &nb, &nh);
    mx_process_info_t pi, pi2;
    int ended = wait_end(h, 3000, &pi);
    uint32_t obs = 0;
    check("task: the child gets its handles in order, talks on the channel, signals the event",
          r == 0 && nb == 4 && memcmp(buf, "pong", 4) == 0 && nh == 1 &&
          h_wait_one(ev_wait, H_SIGNAL_SIGNALED, 0, &obs) == 0 && ended && WIFEXITED(pi.status) &&
          WEXITSTATUS(pi.status) == 0);
    // The handle the child sent of itself is the same object
    check("task: a process_self handle from the child names the same process",
          nh == 1 && info_of(got[0]).koid == info_of(h).koid && h_process_info(got[0], &pi2) == 0 &&
          pi2.pid == pi.pid);
    // The channel end it got is closed once it ended (init or waitpid sweeps
    // the handles of ended processes)
    check("task: the child's handles close when it ends",
          h_wait_one(ch[0], H_SIGNAL_PEER_CLOSED, 3000000000LL, NULL) == 0);
    int pid = pi.pid;
    h_close(h);
    check("task: one handle left (the one it sent): not reaped yet", exists(pid));
    h_close(got[0]);
    check("task: the last handle closed: reaped", !exists(pid));
    h_close(ch[0]);
    h_close(ev_wait);

    // Only descriptors 0-2, argv as given, startup handles gone after exec
    int fd = open("/tmp/htask.txt", O_CREAT | O_WRONLY, 0644);
    h = spawn_mode(self, "fds", NULL, NULL, 0);
    check("task: the child has only descriptors 0, 1, 2",
          fd >= 3 && h > 0 && wait_end(h, 3000, &pi) && WEXITSTATUS(pi.status) == 0);
    h_close(h);
    close(fd);
    unlink("/tmp/htask.txt");
    char *av[] = { self, "htask", "args", "two words", "x", NULL };
    h = h_process_spawn(self, av, NULL, NULL, 0, 0);
    check("task: argv reaches the child as given",
          h > 0 && wait_end(h, 3000, &pi) && WEXITSTATUS(pi.status) == 0);
    h_close(h);
    ev = h_event_create(0);
    int32_t one[1] = { ev };
    h = spawn_mode(self, "exec", NULL, one, 1);
    check("task: exec drops the startup handles",
          h > 0 && wait_end(h, 3000, &pi) && WEXITSTATUS(pi.status) == 0);
    h_close(h);
}

// spawn (1000) with handles: they move like with process_spawn, waitpid still reaps
static void test_old_spawn(char *self) {
    int ch[2];
    if(h_channel_create(0, ch) < 0) {
        check("task: spawn_handles", 0);
        return;
    }
    int32_t one[1] = { ch[1] };
    int bad = spawn_handles("/nonexistent/prog", "x", SPAWN_BACKGROUND, 0, one, 1);
    check("task: spawn_handles that fails keeps the handle", bad == -1 && !closed(ch[1]));
    int pid = spawn_handles(self, "htask oldspawn", SPAWN_BACKGROUND, 0, one, 1);
    char buf[4];
    uint32_t nb = 0, nh = 0;
    int r = h_wait_one(ch[0], H_SIGNAL_READABLE, 3000000000LL, NULL);
    if(r == 0)
        r = h_channel_read(ch[0], buf, sizeof(buf), NULL, 0, &nb, &nh);
    int st = -1;
    check("task: spawn_handles moves the handle to the child's startup handles",
          pid > 0 && closed(ch[1]) && r == 0 && nb == 2 && memcmp(buf, "hi", 2) == 0);
    check("task: a spawn_handles child is reaped by waitpid",
          pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    h_close(ch[0]);
}

// process_spawn H_SPAWN_NEW_SESSION: the child leads a session on the terminal of fd 0
static void test_new_session(char *self) {
    int m = -1, sl = -1;
    char *argv[] = { self, "htask", "session", NULL };
    int saved = dup(0);
    int null = open("/dev/null", O_RDONLY);
    dup2(null, 0);
    int bad = h_process_spawn(self, argv, NULL, NULL, 0, H_SPAWN_NEW_SESSION);
    int notty = bad == -1 && errno == ENOTTY;
    int h = -1;
    mx_process_info_t pi;
    int ok = 0;
    if(openpty(&m, &sl, NULL, NULL, NULL) == 0) {
        dup2(sl, 0);
        h = h_process_spawn(self, argv, NULL, NULL, 0, H_SPAWN_NEW_SESSION);
        ok = h > 0 && wait_end(h, 3000, &pi) && WIFEXITED(pi.status) && WEXITSTATUS(pi.status) == 0;
    }
    dup2(saved, 0);
    close(saved);
    close(null);
    check("task: spawn in a new session: ENOTTY without a terminal on fd 0", notty);
    check("task: spawn in a new session: leads it, the pty is its terminal", ok);
    if(h > 0)
        h_close(h);
    if(sl >= 0)
        close(sl);
    if(m >= 0)
        close(m);
}

static void test_fork_handle() {
    // A forked child kills itself through a handle to itself. Its handle was
    // made by process_self, not spawn: it never reaps, waitpid still does
    int pid = fork();
    if(pid == 0) {
        int me = h_process_self();
        h_process_kill(me);
        sleep_ms(3000);     // the kill ends it at the end of the call
        exit(1);
    }
    sleep_ms(100);
    int st = -1;
    check("task: process_self + kill in a forked child; waitpid still reaps it",
          pid > 0 && exists(pid) && waitpid(pid, &st, 0) == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);
}

void test_tasks(char *self, check_fn chk) {
    check = chk;
    test_self();
    test_thread_end();
    test_spawn_wait(self);
    test_spawn_kill(self);
    test_spawn_handles(self);
    test_old_spawn(self);
    test_new_session(self);
    test_fork_handle();
}
