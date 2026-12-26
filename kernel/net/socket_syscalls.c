/*
 * Socket system calls: check and copy the program's arguments (addresses
 * into kernel copies, buffers checked in place), turn descriptors into
 * sockets and call the generic layer (kernel/net/socket.c). Nothing here knows an
 * address family.
 */
#include <net/socket_syscalls.h>
#include <net/socket.h>
#include <fs/vfs.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/fd.h>
#include <mm/paging.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>

#define E(code) ((uint64_t) (int64_t) -(code))
#define R(v)    ((uint64_t) (int64_t) (v))
#define MAX_IOV 64
#define ADDR_MAX ((socklen_t) sizeof(struct sockaddr_storage))

static process_t *cur() {
    return get_cur_proc();
}

static int buf_ok(uint64_t p, uint64_t len, int write) {
    return vmm_user_ok(proc_pdir(cur()), p, len, write);
}

// The socket of a descriptor, borrowed for this call (kernel/proc/fd.c)
static socket_t *get_sock(uint64_t fd, int *err) {
    vfile_t *f = fd < PROC_MAX_FILES ? fd_borrow((int) fd) : NULL;
    socket_t *s = sock_from_file(f);
    *err = f == NULL ? -EBADF : s == NULL ? -ENOTSOCK : 0;
    return s;
}

// A kernel copy of an address from the program
static int get_addr(uint64_t uaddr, uint64_t len, struct sockaddr_storage *out) {
    if(len < sizeof(sa_family_t) || len > ADDR_MAX)
        return -EINVAL;
    if(!buf_ok(uaddr, len, 0))
        return -EFAULT;
    memset(out, 0, sizeof(*out));
    memcpy(out, (void *) uaddr, len);
    return 0;
}

// An address back to the program: as much as fits, *ulen = the full length
static int put_addr(const struct sockaddr_storage *a, socklen_t len, uint64_t uaddr, uint64_t ulen) {
    if(ulen == 0)
        return 0;
    if(!buf_ok(ulen, sizeof(socklen_t), 1))
        return -EFAULT;
    socklen_t room = *(socklen_t *) ulen;
    if((int) room < 0)
        return -EINVAL;
    socklen_t k = room < len ? room : len;
    if(k && (uaddr == 0 || !buf_ok(uaddr, k, 1)))
        return -EFAULT;
    if(k)
        memcpy((void *) uaddr, a, k);
    *(socklen_t *) ulen = len;
    return 0;
}

static int install(socket_t *s, int cloexec) {
    int fd = fd_install(cur(), 0, s->file, cloexec);
    if(fd < 0)
        vfs_close(s->file);
    return fd;
}

/* socket(domain, type | SOCK_NONBLOCK | SOCK_CLOEXEC, protocol) */
uint64_t sys_socket(uint64_t domain, uint64_t type, uint64_t proto) {
    int flags = (int) (type & (SOCK_NONBLOCK | SOCK_CLOEXEC));
    socket_t *s;
    int r = sock_create((int) domain, (int) (type & ~(uint64_t) (SOCK_NONBLOCK | SOCK_CLOEXEC)), (int) proto, &s);
    if(r < 0)
        return R(r);
    if(flags & SOCK_NONBLOCK)
        s->file->mode |= VFS_NONBLOCK;
    int fd = install(s, (flags & SOCK_CLOEXEC) != 0);
    return fd < 0 ? E(EMFILE) : (uint64_t) fd;
}

/* socketpair(domain, type, protocol, sv[2]) */
uint64_t sys_socketpair(uint64_t domain, uint64_t type, uint64_t proto, uint64_t sv) {
    int flags = (int) (type & (SOCK_NONBLOCK | SOCK_CLOEXEC));
    if(!buf_ok(sv, 2 * sizeof(int), 1))
        return E(EFAULT);
    socket_t *a, *b;
    int r = sock_socketpair((int) domain, (int) (type & ~(uint64_t) (SOCK_NONBLOCK | SOCK_CLOEXEC)), (int) proto, &a, &b);
    if(r < 0)
        return R(r);
    if(flags & SOCK_NONBLOCK) {
        a->file->mode |= VFS_NONBLOCK;
        b->file->mode |= VFS_NONBLOCK;
    }
    int fa = install(a, (flags & SOCK_CLOEXEC) != 0);
    int fb = install(b, (flags & SOCK_CLOEXEC) != 0);
    if(fa < 0 || fb < 0) {
        if(fa >= 0)
            vfs_close(fd_remove(cur(), fa));
        if(fb >= 0)
            vfs_close(fd_remove(cur(), fb));
        return E(EMFILE);
    }
    ((int *) sv)[0] = fa;
    ((int *) sv)[1] = fb;
    return 0;
}

/* bind(fd, addr, len) */
uint64_t sys_bind(uint64_t fd, uint64_t addr, uint64_t len) {
    int r;
    struct sockaddr_storage a;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL || (r = get_addr(addr, len, &a)) < 0)
        return R(r);
    return R(sock_bind(s, (struct sockaddr *) &a, (socklen_t) len));
}

/* connect(fd, addr, len) */
uint64_t sys_connect(uint64_t fd, uint64_t addr, uint64_t len) {
    int r;
    struct sockaddr_storage a;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL || (r = get_addr(addr, len, &a)) < 0)
        return R(r);
    return R(sock_connect(s, (struct sockaddr *) &a, (socklen_t) len));
}

/* listen(fd, backlog) */
uint64_t sys_listen(uint64_t fd, uint64_t backlog) {
    int r;
    socket_t *s = get_sock(fd, &r);
    return s ? R(sock_listen(s, (int) backlog)) : R(r);
}

/* accept(fd, addr, len *): a new descriptor for the next connection */
uint64_t sys_accept(uint64_t fd, uint64_t addr, uint64_t lenp) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    if(lenp && !buf_ok(lenp, sizeof(socklen_t), 1))
        return E(EFAULT);
    socket_t *ns;
    if((r = sock_accept(s, &ns)) < 0)
        return R(r);
    struct sockaddr_storage a;
    socklen_t alen = ADDR_MAX;
    memset(&a, 0, sizeof(a));
    if(sock_getname(ns, (struct sockaddr *) &a, &alen, 1) < 0) {
        a.ss_family = (sa_family_t) s->family;
        alen = sizeof(sa_family_t);
    }
    int nfd = install(ns, 0);
    if(nfd < 0)
        return E(EMFILE);
    if(lenp)
        put_addr(&a, alen, addr, lenp);
    return (uint64_t) nfd;
}

static uint64_t getname(uint64_t fd, uint64_t addr, uint64_t lenp, int peer) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    struct sockaddr_storage a;
    socklen_t alen = ADDR_MAX;
    memset(&a, 0, sizeof(a));
    if((r = sock_getname(s, (struct sockaddr *) &a, &alen, peer)) < 0)
        return R(r);
    return R(put_addr(&a, alen, addr, lenp));
}

/* getsockname(fd, addr, len *), getpeername(fd, addr, len *) */
uint64_t sys_getsockname(uint64_t fd, uint64_t addr, uint64_t lenp) {
    return getname(fd, addr, lenp, 0);
}

uint64_t sys_getpeername(uint64_t fd, uint64_t addr, uint64_t lenp) {
    return getname(fd, addr, lenp, 1);
}

/* shutdown(fd, how) */
uint64_t sys_shutdown(uint64_t fd, uint64_t how) {
    int r;
    socket_t *s = get_sock(fd, &r);
    return s ? R(sock_shutdown(s, (int) how)) : R(r);
}

/* Copies a msghdr and its iovec array from the program, checking every buffer */
static int get_msghdr(uint64_t umsg, struct msghdr *m, struct iovec *iov, int write) {
    if(!buf_ok(umsg, sizeof(struct msghdr), 0))
        return -EFAULT;
    memcpy(m, (void *) umsg, sizeof(*m));
    if(m->msg_iovlen > MAX_IOV)
        return -EMSGSIZE;
    if(m->msg_iovlen && !buf_ok((uint64_t) m->msg_iov, m->msg_iovlen * sizeof(struct iovec), 0))
        return -EFAULT;
    memcpy(iov, m->msg_iov, m->msg_iovlen * sizeof(struct iovec));
    uint64_t total = 0;
    for(uint64_t i = 0; i < m->msg_iovlen; i++) {
        if(iov[i].iov_len > 0x7FFFFFFF || (total += iov[i].iov_len) > 0x7FFFFFFF)
            return -EINVAL;
        if(!buf_ok((uint64_t) iov[i].iov_base, iov[i].iov_len, write))
            return -EFAULT;
    }
    if(m->msg_controllen && !buf_ok((uint64_t) m->msg_control, m->msg_controllen, write))
        return -EFAULT;
    return 0;
}

static int64_t do_send(socket_t *s, struct iovec *iov, uint64_t niov, uint64_t uaddr, uint64_t alen,
                       vfile_t **files, int nfds, int flags) {
    struct sockaddr_storage a;
    sock_msg_t m = {.iov = iov, .niov = niov, .files = files, .nfds = nfds};
    if(uaddr && alen) {
        int r = get_addr(uaddr, alen, &a);
        if(r < 0)
            return r;
        m.name = (struct sockaddr *) &a;
        m.namelen = (socklen_t) alen;
    }
    return sock_sendmsg(s, &m, flags);
}

/* sendmsg(fd, msg, flags): the iovecs to msg_name (datagrams) + descriptors in
 * one SCM_RIGHTS block (at most SCM_MAX_FD, AF_UNIX) */
uint64_t sys_sendmsg(uint64_t fd, uint64_t umsg, uint64_t flags) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    struct msghdr m;
    struct iovec iov[MAX_IOV];
    if((r = get_msghdr(umsg, &m, iov, 0)) < 0)
        return R(r);
    vfile_t *files[SCM_MAX_FD];
    int nfds = 0;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    if(c) {
        if(c->cmsg_len < CMSG_LEN(0) || c->cmsg_len > m.msg_controllen)
            return E(EINVAL);
        if(c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            uint64_t n = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            if(n > SCM_MAX_FD)
                return E(EINVAL);
            for(uint64_t i = 0; i < n; i++) {
                int d = ((int *) CMSG_DATA(c))[i];
                if(d < 0 || d >= PROC_MAX_FILES || (files[i] = fd_borrow(d)) == NULL)
                    return E(EBADF);
            }
            nfds = (int) n;
        }
    }
    return R(do_send(s, iov, m.msg_iovlen, (uint64_t) m.msg_name, m.msg_namelen, files, nfds, (int) flags));
}

/* sendto(fd, buf, len, flags, addr, alen) */
uint64_t sys_sendto(uint64_t fd, uint64_t buf, uint64_t len, uint64_t flags, uint64_t addr, uint64_t alen) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    if(len > 0x7FFFFFFF)
        return E(EINVAL);
    if(!buf_ok(buf, len, 0))
        return E(EFAULT);
    struct iovec iov = {(void *) buf, len};
    return R(do_send(s, &iov, 1, addr, addr ? alen : 0, NULL, 0, (int) flags));
}

/*
 * Receives into the iovecs; the source address to uaddr/ulen, the descriptors
 * that came with the data (AF_UNIX) installed in this process
 */
static int64_t do_recv(socket_t *s, struct iovec *iov, uint64_t niov, uint64_t uaddr, uint64_t ulen,
                       int *fds, int room, int *nfds, int *mflags, int flags) {
    struct sockaddr_storage a;
    vfile_t *files[SCM_MAX_FD];
    sock_msg_t m = {.iov = iov, .niov = niov, .name = (struct sockaddr *) &a, .namelen = ADDR_MAX,
                    .files = room ? files : NULL, .nfds = room};
    memset(&a, 0, sizeof(a));
    int64_t n = sock_recvmsg(s, &m, flags);
    *nfds = 0;
    if(n < 0)
        return n;
    for(int i = 0; i < m.nfds; i++) {
        int d = fd_install(cur(), 0, files[i], (flags & MSG_CMSG_CLOEXEC) != 0);
        if(d < 0) {
            vfs_close(files[i]);
            m.flags |= MSG_CTRUNC;
            continue;
        }
        fds[(*nfds)++] = d;
    }
    *mflags = m.flags;
    if(uaddr || ulen) {
        int r = put_addr(&a, m.namelen, uaddr, ulen);
        if(r < 0)
            return r;
    }
    return n;
}

/* recvmsg(fd, msg, flags): data into the iovecs, the source into msg_name;
 * descriptors that came with it as one SCM_RIGHTS block in msg_control */
uint64_t sys_recvmsg(uint64_t fd, uint64_t umsg, uint64_t flags) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    struct msghdr m;
    struct iovec iov[MAX_IOV];
    if((r = get_msghdr(umsg, &m, iov, 1)) < 0)
        return R(r);
    int room = 0;
    if(m.msg_control && m.msg_controllen >= CMSG_LEN(sizeof(int))) {
        room = (int) ((m.msg_controllen - CMSG_LEN(0)) / sizeof(int));
        if(room > SCM_MAX_FD)
            room = SCM_MAX_FD;
    }
    struct msghdr *um = (struct msghdr *) umsg;
    int fds[SCM_MAX_FD], nfds, mflags = 0;
    uint64_t ulen = m.msg_name ? (uint64_t) &um->msg_namelen : 0;
    int64_t n = do_recv(s, iov, m.msg_iovlen, (uint64_t) m.msg_name, ulen, fds, room, &nfds, &mflags, (int) flags);
    if(n < 0)
        return R(n);
    if(!m.msg_name)
        um->msg_namelen = 0;
    um->msg_flags = mflags;
    if(nfds > 0) {
        struct cmsghdr *c = (struct cmsghdr *) m.msg_control;
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(nfds * sizeof(int));
        memcpy(CMSG_DATA(c), fds, nfds * sizeof(int));
        um->msg_controllen = CMSG_SPACE(nfds * sizeof(int));
        if(um->msg_controllen > m.msg_controllen)
            um->msg_controllen = m.msg_controllen;
    } else {
        um->msg_controllen = 0;
    }
    return R(n);
}

/* recvfrom(fd, buf, len, flags, addr, alen *). Descriptors sent with the data
 * are closed (recvmsg takes them) */
uint64_t sys_recvfrom(uint64_t fd, uint64_t buf, uint64_t len, uint64_t flags, uint64_t addr, uint64_t alen) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    if(len > 0x7FFFFFFF)
        return E(EINVAL);
    if(!buf_ok(buf, len, 1))
        return E(EFAULT);
    struct iovec iov = {(void *) buf, len};
    int fds[SCM_MAX_FD], nfds, mflags;
    return R(do_recv(s, &iov, 1, addr, alen, fds, 0, &nfds, &mflags, (int) flags));
}

/* setsockopt(fd, level, name, val, len) */
uint64_t sys_setsockopt(uint64_t fd, uint64_t level, uint64_t name, uint64_t val, uint64_t len) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    uint8_t k[64];
    if(len > sizeof(k))
        return E(EINVAL);
    if(len && !buf_ok(val, len, 0))
        return E(EFAULT);
    memcpy(k, (void *) val, len);
    return R(sock_setsockopt(s, (int) level, (int) name, k, (socklen_t) len));
}

/* getsockopt(fd, level, name, val, len *) */
uint64_t sys_getsockopt(uint64_t fd, uint64_t level, uint64_t name, uint64_t val, uint64_t lenp) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    if(!buf_ok(lenp, sizeof(socklen_t), 1))
        return E(EFAULT);
    uint8_t k[64];
    socklen_t len = *(socklen_t *) lenp;
    if(len > sizeof(k))
        len = sizeof(k);
    if((r = sock_getsockopt(s, (int) level, (int) name, k, &len)) < 0)
        return R(r);
    if(len && !buf_ok(val, len, 1))
        return E(EFAULT);
    memcpy((void *) val, k, len);
    *(socklen_t *) lenp = len;
    return 0;
}
