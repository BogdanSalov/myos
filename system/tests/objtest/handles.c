/*
 * Handles (kernel/include/shared/handle.h, kernel/proc/handle.c) and the bridge between
 * them and descriptors (kernel/proc/handle_fd.c)
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <pty.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <pthread.h>
#include <handle.h>
#include <myos.h>
#include "objtest.h"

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

void test_handles(void) {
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
    char *a[] = {test_self, "hexec", num, NULL};
    check("handles: closed by exec", exec_child(test_self, a, environ) == 0);

    // The table is full at HANDLE_MAX (1024)
    static int many[1100];
    int n = 0;
    while(n < 1100 && (many[n] = h_duplicate(e, H_RIGHT_SAME_RIGHTS)) > 0)
        n++;
    err = errno;
    // (minus the startup handles: systest gives its programs a registry channel)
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

void test_handle_fd(void) {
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

// After exec: the handle argv[2] of the old program is closed
int mode_hexec(int argc, char **argv) {
    mx_object_info_t in;
    return (argc > 2 && h_info(atoi(argv[2]), &in) == -1 && errno == EBADF) ? 0 : 1;
}
