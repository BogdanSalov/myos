/*
 * Descriptors: pipes, /dev, tmpfs, the vectored and positioned calls, poll, select, fcntl
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/sendfile.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <system_calls.h>
#include <myos.h>
#include "fstest.h"

/*
 * errno, pipes, dup2, /dev, /tmp
 */
void test_io(void) {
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
    int pid = spawn(test_self, "say from-child", SPAWN_BACKGROUND);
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
    pid = spawn(test_self, "flood", SPAWN_BACKGROUND);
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
    FILE *f = fopen("/tmp/fstest.bin", "w");
    char *big = (char *) malloc(1024 * 1024);
    for(int i = 0; i < 1024 * 1024; i++)
        big[i] = (char) (i * 13);
    check("tmpfs write 1MB", f && fwrite(big, 1, 1024 * 1024, f) == 1024 * 1024);
    fclose(f);
    memset(big, 0, 1024 * 1024);
    f = fopen("/tmp/fstest.bin", "r");
    int same = f && fread(big, 1, 1024 * 1024, f) == 1024 * 1024 && fsize(f) == 1024 * 1024;
    for(int i = 0; same && i < 1024 * 1024; i++)
        if(big[i] != (char) (i * 13))
            same = 0;
    fclose(f);
    free(big);
    check("tmpfs read back", same);
    check("tmpfs mkdir, remove", mkdir("/tmp/fstest.d", 0755) == 0 && remove("/tmp/fstest.d") == 0 &&
          remove("/tmp/fstest.bin") == 0);
    mem_settled(&before, &after);
    check("tmpfs memory released", after.free_kb >= before.free_kb);
}

/*
 * readv/writev (one pass, a short transfer ends it), pread/pwrite, sendfile, pipe2, dup3, select
 */
void test_vectors(void) {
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

    int q[2];
    int ok = pipe2(q, O_CLOEXEC | O_NONBLOCK) == 0 && (fcntl(q[0], F_GETFD) & FD_CLOEXEC) &&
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
}

static volatile int alarm_hit = 0;
static void on_alarm(int sig) {
    (void) sig;
    alarm_hit = 1;
}

void test_poll(void) {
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
    signal(SIGALRM, on_alarm);
    alarm_hit = 0;
    alarm_ms(100);
    r = poll1(p[0], POLLIN, -1);
    check("poll: a signal interrupts it (EINTR)", r == -1 && errno == EINTR && alarm_hit);
    signal(SIGALRM, SIG_DFL);
    int f = open("/tmp/poll.txt", O_RDONLY);
    check("poll: a file is always ready", (poll1(f, POLLIN | POLLOUT, 0) & POLLIN) != 0);
    check("a file is no terminal: ENOTTY", !isatty(f) && errno == ENOTTY);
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
        char *a[] = {test_self, "execfds", a1, a2, NULL};
        execve(test_self, a, environ);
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

// Writes until its reader is gone
int mode_flood(int argc, char **argv) {
    (void) argc;
    (void) argv;
    while(1)
        printf("flood flood flood flood flood flood flood flood\n");
}

// After exec: argv[2] had FD_CLOEXEC (closed now), argv[3] didn't (still open)
int mode_execfds(int argc, char **argv) {
    return (argc > 3 && fcntl(atoi(argv[2]), F_GETFD) == -1 && errno == EBADF &&
            fcntl(atoi(argv[3]), F_GETFD) == 0) ? 0 : 1;
}
