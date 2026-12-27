/*
 * Socket system calls: copy the program's arguments and data in and out (the
 * layers below see kernel memory only), turn descriptors into sockets and call the generic layer (kernel/net/socket.c). Nothing here knows an
 * address family.
 */
#include <net/socket_syscalls.h>
#include <net/socket.h>
#include <fs/vfs.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/fd.h>
#include <mm/uaccess.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>

#define E(code) ((uint64_t) (int64_t) -(code))
#define R(v)    ((uint64_t) (int64_t) (v))
#define MAX_IOV 64
#define DGRAM_MAX (64 * 1024)       // no datagram is longer
#define ADDR_MAX ((socklen_t) sizeof(struct sockaddr_storage))

static process_t *cur() {
    return get_cur_proc();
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
    memset(out, 0, sizeof(*out));
    return copy_from_user(out, (void *) uaddr, len);
}

// An address back to the program: as much as fits, *ulen = the full length
static int put_addr(const struct sockaddr_storage *a, socklen_t len, uint64_t uaddr, uint64_t ulen) {
    if(ulen == 0)
        return 0;
    socklen_t room;
    if(copy_from_user(&room, (void *) ulen, sizeof(room)) < 0)
        return -EFAULT;
    if((int) room < 0)
        return -EINVAL;
    socklen_t k = room < len ? room : len;
    if(copy_to_user((void *) uaddr, a, k) < 0)
        return -EFAULT;
    return copy_to_user((void *) ulen, &len, sizeof(len));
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
    if(!user_ok((void *) sv, 2 * sizeof(int), 1))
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
    int fds[2] = { fa, fb };
    int err = fa < 0 || fb < 0 ? -EMFILE : copy_to_user((void *) sv, fds, sizeof(fds));
    for(int i = 0; i < 2 && err < 0; i++) {
        vfile_t *f = fds[i] >= 0 ? fd_remove(cur(), fds[i]) : NULL;
        if(f)
            vfs_close(f);
    }
    return R(err);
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
    if(lenp && !user_ok((void *) lenp, sizeof(socklen_t), 1))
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

/* Copies a msghdr from the program, and its iovec array into data (checked) */
static int get_msghdr(uint64_t umsg, struct msghdr *m, uiov_t *data, int write) {
    if(copy_from_user(m, (void *) umsg, sizeof(*m)) < 0)
        return -EFAULT;
    if(m->msg_iovlen > MAX_IOV)
        return -EMSGSIZE;
    if(!user_ok(m->msg_control, m->msg_controllen, write))
        return -EFAULT;
    int r = uiov_init(data, (uint64_t) m->msg_iov, m->msg_iovlen, write);
    if(r == 0 && data->total > 0x7FFFFFFF) {
        uiov_free(data);
        return -EINVAL;
    }
    return r;
}

// The kernel buffer for a message of total bytes. A datagram has to fit in one piece
static int get_ubuf(socket_t *s, ubuf_t *b, uint64_t total) {
    if(ubuf_get(b, total) < 0)
        return -ENOMEM;
    if(b->size >= total || s->type == SOCK_STREAM)
        return 0;
    int r = total > UBUF_MAX ? -EMSGSIZE : -ENOMEM;
    ubuf_put(b);
    return r;
}

/*
 * Sends the data piece by piece (the descriptors with the first one); a short write
 * ends it. files are the kernel's
 */
static int64_t do_send(socket_t *s, uiov_t *data, uint64_t uaddr, uint64_t alen, vfile_t **files, int nfds,
                       int flags) {
    struct sockaddr_storage a;
    struct iovec iov;
    sock_msg_t m = {.iov = &iov, .niov = 1, .files = files, .nfds = nfds};
    int64_t r = 0;
    if(uaddr && alen) {
        if((r = get_addr(uaddr, alen, &a)) < 0)
            return r;
        m.name = (struct sockaddr *) &a;
        m.namelen = (socklen_t) alen;
    }
    ubuf_t b;
    if((r = get_ubuf(s, &b, data->total)) < 0)
        return r;
    uint64_t done = 0, n;
    do {
        n = data->total - done < b.size ? data->total - done : b.size;
        if((r = uiov_copy(data, b.data, n, 0)) < 0)
            break;
        iov = (struct iovec) { b.data, n };
        if((r = sock_sendmsg(s, &m, flags)) < 0)
            break;
        m.files = NULL;
        m.nfds = 0;
        done += r;
    } while((uint64_t) r == n && done < data->total);
    ubuf_put(&b);
    return done ? (int64_t) done : r;
}

// The descriptors of a control block of the program, borrowed: how many, or -errno
static int get_rights(const struct msghdr *m, vfile_t **files) {
    struct cmsghdr c;
    if(m->msg_control == NULL || m->msg_controllen < sizeof(c))
        return 0;
    if(copy_from_user(&c, m->msg_control, sizeof(c)) < 0)
        return -EFAULT;
    if(c.cmsg_len < CMSG_LEN(0) || c.cmsg_len > m->msg_controllen)
        return -EINVAL;
    if(c.cmsg_level != SOL_SOCKET || c.cmsg_type != SCM_RIGHTS)
        return 0;
    uint64_t n = (c.cmsg_len - CMSG_LEN(0)) / sizeof(int);
    int fds[SCM_MAX_FD];
    if(n > SCM_MAX_FD)
        return -EINVAL;
    if(copy_from_user(fds, CMSG_DATA((struct cmsghdr *) m->msg_control), n * sizeof(int)) < 0)
        return -EFAULT;
    for(uint64_t i = 0; i < n; i++)
        if(fds[i] < 0 || fds[i] >= PROC_MAX_FILES || (files[i] = fd_borrow(fds[i])) == NULL)
            return -EBADF;
    return (int) n;
}

/* sendmsg(fd, msg, flags): the iovecs to msg_name (datagrams) + descriptors in
 * one SCM_RIGHTS block (at most SCM_MAX_FD, AF_UNIX) */
uint64_t sys_sendmsg(uint64_t fd, uint64_t umsg, uint64_t flags) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    struct msghdr m;
    uiov_t data;
    if((r = get_msghdr(umsg, &m, &data, 0)) < 0)
        return R(r);
    vfile_t *files[SCM_MAX_FD];
    int64_t n = get_rights(&m, files);
    if(n >= 0)
        n = do_send(s, &data, (uint64_t) m.msg_name, m.msg_namelen, files, (int) n, (int) flags);
    uiov_free(&data);
    return R(n);
}

/* sendto(fd, buf, len, flags, addr, alen) */
uint64_t sys_sendto(uint64_t fd, uint64_t buf, uint64_t len, uint64_t flags, uint64_t addr, uint64_t alen) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    if(len > 0x7FFFFFFF)
        return E(EINVAL);
    uiov_t data;
    if((r = uiov_init_one(&data, buf, len, 0)) < 0)
        return R(r);
    return R(do_send(s, &data, addr, addr ? alen : 0, NULL, 0, (int) flags));
}

/*
 * Receives into the buffers; the source address to uaddr/ulen, the descriptors
 * that came with the data (AF_UNIX) installed in this process
 */
static int64_t do_recv(socket_t *s, uiov_t *data, uint64_t uaddr, uint64_t ulen,
                       int *fds, int room, int *nfds, int *mflags, int flags) {
    struct sockaddr_storage a;
    vfile_t *files[SCM_MAX_FD];
    struct iovec iov;
    if(s->family != AF_UNIX)
        room = 0;               // nobody fills files
    sock_msg_t m = {.iov = &iov, .niov = 1, .name = (struct sockaddr *) &a, .namelen = ADDR_MAX,
                    .files = room ? files : NULL, .nfds = room};
    memset(&a, 0, sizeof(a));
    *nfds = 0;
    // One piece, as much as a socket holds; more only if the program waits for all of it
    int more = s->type == SOCK_STREAM && (flags & MSG_WAITALL) && !(flags & MSG_PEEK);
    ubuf_t b;
    int64_t r = get_ubuf(s, &b, s->type == SOCK_STREAM || data->total < DGRAM_MAX ? data->total : DGRAM_MAX);
    if(r < 0)
        return r;
    uint64_t done = 0, n;
    do {
        n = data->total - done < b.size ? data->total - done : b.size;
        iov = (struct iovec) { b.data, n };
        if((r = sock_recvmsg(s, &m, flags)) < 0)
            break;
        for(int i = 0; i < m.nfds; i++) {
            int d = fd_install(cur(), 0, files[i], (flags & MSG_CMSG_CLOEXEC) != 0);
            if(d < 0) {
                vfs_close(files[i]);
                m.flags |= MSG_CTRUNC;
                continue;
            }
            fds[(*nfds)++] = d;
        }
        m.files = NULL;
        m.nfds = 0;
        // MSG_TRUNC: r is the size of the datagram, which may be more than came
        int64_t e = uiov_copy(data, b.data, (uint64_t) r < n ? (uint64_t) r : n, 1);
        if(e < 0) {
            r = e;
            break;
        }
        done += r;
    } while(more && (uint64_t) r == n && done < data->total);
    ubuf_put(&b);
    if(r < 0 && done == 0)
        return r;
    *mflags = m.flags;
    if(uaddr || ulen) {
        r = put_addr(&a, m.namelen, uaddr, ulen);
        if(r < 0)
            return r;
    }
    return (int64_t) done;
}

/* recvmsg(fd, msg, flags): data into the iovecs, the source into msg_name;
 * descriptors that came with it as one SCM_RIGHTS block in msg_control */
uint64_t sys_recvmsg(uint64_t fd, uint64_t umsg, uint64_t flags) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    struct msghdr m;
    uiov_t data;
    if((r = get_msghdr(umsg, &m, &data, 1)) < 0)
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
    int64_t n = do_recv(s, &data, (uint64_t) m.msg_name, ulen, fds, room, &nfds, &mflags, (int) flags);
    uiov_free(&data);
    if(n < 0)
        return R(n);
    uint64_t clen = 0;
    if(nfds > 0) {
        struct cmsghdr *uc = (struct cmsghdr *) m.msg_control;
        struct cmsghdr c;
        memset(&c, 0, sizeof(c));
        c.cmsg_level = SOL_SOCKET;
        c.cmsg_type = SCM_RIGHTS;
        c.cmsg_len = CMSG_LEN(nfds * sizeof(int));
        if(copy_to_user(uc, &c, sizeof(c)) < 0 || copy_to_user(CMSG_DATA(uc), fds, nfds * sizeof(int)) < 0)
            return E(EFAULT);
        clen = CMSG_SPACE(nfds * sizeof(int));
        if(clen > m.msg_controllen)
            clen = m.msg_controllen;
    }
    // (msg_namelen is written with the name)
    socklen_t none = 0;
    if((!m.msg_name && copy_to_user(&um->msg_namelen, &none, sizeof(none)) < 0) ||
       copy_to_user_int(&um->msg_flags, mflags) < 0 ||
       copy_to_user(&um->msg_controllen, &clen, sizeof(um->msg_controllen)) < 0)
        return E(EFAULT);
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
    uiov_t data;
    if((r = uiov_init_one(&data, buf, len, 1)) < 0)
        return R(r);
    int fds[SCM_MAX_FD], nfds, mflags;
    return R(do_recv(s, &data, addr, alen, fds, 0, &nfds, &mflags, (int) flags));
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
    if(copy_from_user(k, (void *) val, len) < 0)
        return E(EFAULT);
    return R(sock_setsockopt(s, (int) level, (int) name, k, (socklen_t) len));
}

/* getsockopt(fd, level, name, val, len *) */
uint64_t sys_getsockopt(uint64_t fd, uint64_t level, uint64_t name, uint64_t val, uint64_t lenp) {
    int r;
    socket_t *s = get_sock(fd, &r);
    if(s == NULL)
        return R(r);
    uint8_t k[64];
    socklen_t len;
    if(copy_from_user(&len, (void *) lenp, sizeof(len)) < 0)
        return E(EFAULT);
    if(len > sizeof(k))
        len = sizeof(k);
    if((r = sock_getsockopt(s, (int) level, (int) name, k, &len)) < 0)
        return R(r);
    if(copy_to_user((void *) val, k, len) < 0 || copy_to_user((void *) lenp, &len, sizeof(len)) < 0)
        return E(EFAULT);
    return 0;
}
