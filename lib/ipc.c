/*
 * Talking between programs: fcntl, poll, sockets (local ones with descriptor
 * passing, UDP and ping), shared memory (shm_open, memfd_create) and ftruncate.
 * include/lib/fcntl.h, poll.h, sys/socket.h, sys/mman.h
 */

#include <types.h>
#include <lib/string.h>
#include <lib/errno.h>
#include <lib/unistd.h>
#include <lib/stdio.h>
#include <lib/stdlib.h>
#include <lib/system_calls.h>
#include <lib/fcntl.h>
#include <lib/poll.h>
#include <lib/sys/socket.h>
#include <lib/sys/mman.h>

int fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    long arg = va_arg(ap, long);
    va_end(ap);
    return (int) syscall(SYS_FCNTL, fd, cmd, arg, 0, 0);
}

int poll(struct pollfd *fds, nfds_t nfds, int timeout_ms) {
    return (int) syscall(SYS_POLL, (long) fds, (long) nfds, timeout_ms, 0, 0);
}

int ftruncate(int fd, long size) {
    return (int) syscall(SYS_FTRUNCATE, fd, size, 0, 0, 0);
}

/* ------------------------------------------------------------------------- */
/* Sockets                                                                   */
/* ------------------------------------------------------------------------- */

int socket(int domain, int type, int protocol) {
    return (int) syscall(SYS_SOCKET, domain, type, protocol, 0, 0);
}

int bind(int fd, const struct sockaddr *addr, socklen_t len) {
    return (int) syscall(SYS_BIND, fd, (long) addr, len, 0, 0);
}

int listen(int fd, int backlog) {
    return (int) syscall(SYS_LISTEN, fd, backlog, 0, 0, 0);
}

int accept(int fd, struct sockaddr *addr, socklen_t *len) {
    return (int) syscall(SYS_ACCEPT, fd, (long) addr, (long) len, 0, 0);
}

int connect(int fd, const struct sockaddr *addr, socklen_t len) {
    return (int) syscall(SYS_CONNECT, fd, (long) addr, len, 0, 0);
}

int socketpair(int domain, int type, int protocol, int sv[2]) {
    return (int) syscall(SYS_SOCKETPAIR, domain, type, protocol, (long) sv, 0);
}

int shutdown(int fd, int how) {
    return (int) syscall(SYS_SHUTDOWN, fd, how, 0, 0, 0);
}

long send(int fd, const void *buf, size_t len, int flags) {
    return syscall6(SYS_SENDTO, fd, (long) buf, (long) len, flags, 0, 0);
}

long recv(int fd, void *buf, size_t len, int flags) {
    return syscall6(SYS_RECVFROM, fd, (long) buf, (long) len, flags, 0, 0);
}

long sendto(int fd, const void *buf, size_t len, int flags, const struct sockaddr *to, socklen_t tolen) {
    return syscall6(SYS_SENDTO, fd, (long) buf, (long) len, flags, (long) to, tolen);
}

long recvfrom(int fd, void *buf, size_t len, int flags, struct sockaddr *from, socklen_t *fromlen) {
    return syscall6(SYS_RECVFROM, fd, (long) buf, (long) len, flags, (long) from, (long) fromlen);
}

int getsockname(int fd, struct sockaddr *addr, socklen_t *len) {
    return (int) syscall(SYS_GETSOCKNAME, fd, (long) addr, (long) len, 0, 0);
}

int getpeername(int fd, struct sockaddr *addr, socklen_t *len) {
    return (int) syscall(SYS_GETPEERNAME, fd, (long) addr, (long) len, 0, 0);
}

int setsockopt(int fd, int level, int name, const void *val, socklen_t len) {
    return (int) syscall(SYS_SETSOCKOPT, fd, level, name, (long) val, len);
}

int getsockopt(int fd, int level, int name, void *val, socklen_t *len) {
    return (int) syscall(SYS_GETSOCKOPT, fd, level, name, (long) val, (long) len);
}

long sendmsg(int fd, const struct msghdr *msg, int flags) {
    return syscall(SYS_SENDMSG, fd, (long) msg, flags, 0, 0);
}

long recvmsg(int fd, struct msghdr *msg, int flags) {
    return syscall(SYS_RECVMSG, fd, (long) msg, flags, 0, 0);
}

// Data with descriptors: sendmsg with one SCM_RIGHTS block
long send_fds(int fd, const void *buf, size_t len, const int *fds, int nfds) {
    if(nfds < 0 || nfds > SCM_MAX_FD) {
        errno = EINVAL;
        return -1;
    }
    union {
        struct cmsghdr c;
        char space[CMSG_SPACE(SCM_MAX_FD * sizeof(int))];
    } ctl;
    struct iovec iov = { (void *) buf, len };
    struct msghdr m;
    memset(&m, 0, sizeof(m));
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    if(nfds > 0) {
        ctl.c.cmsg_len = CMSG_LEN(nfds * sizeof(int));
        ctl.c.cmsg_level = SOL_SOCKET;
        ctl.c.cmsg_type = SCM_RIGHTS;
        memcpy(CMSG_DATA(&ctl.c), fds, nfds * sizeof(int));
        m.msg_control = &ctl;
        m.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
    }
    return sendmsg(fd, &m, 0);
}

// *nfds in: room in fds, out: the descriptors received with the data
long recv_fds(int fd, void *buf, size_t len, int *fds, int *nfds) {
    int room = nfds ? *nfds : 0;
    if(room > SCM_MAX_FD)
        room = SCM_MAX_FD;
    union {
        struct cmsghdr c;
        char space[CMSG_SPACE(SCM_MAX_FD * sizeof(int))];
    } ctl;
    struct iovec iov = { buf, len };
    struct msghdr m;
    memset(&m, 0, sizeof(m));
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    if(room > 0) {
        m.msg_control = &ctl;
        m.msg_controllen = CMSG_SPACE(room * sizeof(int));
    }
    long r = recvmsg(fd, &m, 0);
    if(r < 0)
        return r;
    int got = 0;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    if(c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
        got = (int) ((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        memcpy(fds, CMSG_DATA(c), got * sizeof(int));
    }
    if(nfds)
        *nfds = got;
    return r;
}

/* ------------------------------------------------------------------------- */
/* Shared memory                                                             */
/* ------------------------------------------------------------------------- */

#define SHM_DIR "/dev/shm/"

/**
 * "/name" -> "/dev/shm/name". 0, or -1 with EINVAL / ENAMETOOLONG
 */
static int shm_path(const char *name, char *out, size_t size) {
    if(name == NULL)
        goto bad;
    if(name[0] == '/')
        name++;
    if(name[0] == 0 || strchr(name, '/'))
        goto bad;
    if((size_t) (strlen(SHM_DIR) + strlen(name) + 1) > size) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(out, SHM_DIR);
    strcat(out, name);
    return 0;
bad:
    errno = EINVAL;
    return -1;
}

int shm_open(const char *name, int oflag, int mode) {
    char path[128];
    if(shm_path(name, path, sizeof(path)) < 0)
        return -1;
    if((oflag & O_ACCMODE) == O_WRONLY || (oflag & ~(O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC))) {
        errno = EINVAL;
        return -1;
    }
    // POSIX: shm descriptors close on exec
    return open(path, oflag | O_CLOEXEC | O_NOFOLLOW, mode);
}

int shm_unlink(const char *name) {
    char path[128];
    if(shm_path(name, path, sizeof(path)) < 0)
        return -1;
    return unlink(path);
}

static void put_num(char *s, unsigned long v) {
    char tmp[24];
    int n = 0;
    do {
        tmp[n++] = '0' + v % 10;
        v /= 10;
    } while(v);
    s += strlen(s);
    while(n)
        *s++ = tmp[--n];
    *s = 0;
}

/**
 * An anonymous file in memory: a /dev/shm file deleted at once, so it lives as
 * long as a descriptor or a mapping of it (send it to another program to share)
 */
int memfd_create(const char *name, unsigned int flags) {
    static unsigned long counter = 0;
    if(flags & ~(unsigned int) MFD_CLOEXEC) {
        errno = EINVAL;
        return -1;
    }
    char path[128];
    for(int tries = 0; tries < 100; tries++) {
        strcpy(path, SHM_DIR ".memfd-");
        put_num(path, (unsigned long) getpid());
        strcat(path, "-");
        put_num(path, ++counter);
        if(name && (size_t) (strlen(path) + 1 + strlen(name)) < sizeof(path) && !strchr(name, '/')) {
            strcat(path, "-");
            strcat(path, name);
        }
        int fd = open(path, O_RDWR | O_CREAT | O_EXCL | ((flags & MFD_CLOEXEC) ? O_CLOEXEC : 0), 0600);
        if(fd < 0) {
            if(errno == EEXIST)
                continue;   // taken (by a program that died): the next number
            return -1;
        }
        unlink(path);
        return fd;
    }
    errno = EEXIST;
    return -1;
}
