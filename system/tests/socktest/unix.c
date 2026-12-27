/*
 * AF_UNIX: stream sockets with and without a name, descriptors sent over them
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <myos.h>
#include "socktest.h"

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

void test_unix(void) {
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
    struct sockaddr_un addr = sun_of("/tmp/socktest.sock");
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
        struct sockaddr_un rel = sun_of("socktest.sock");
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
