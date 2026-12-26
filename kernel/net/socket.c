/*
 * The generic socket layer: sockets as open files of "sockfs", the table of
 * address families and the dispatch of every call to the family's proto_ops.
 * SOL_SOCKET options that mean the same for all families (timeouts, type)
 * are handled here; interface ioctls (SIOCGIF*) go to kernel/net/core/dev.c when the
 * family doesn't take them.
 */
#include <net/socket.h>
#include <net/netdev.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <proc/spinlock.h>
#include <proc/mutex.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>

#define MAX_FAMILIES    4

static const net_proto_family_t *families[MAX_FAMILIES];
static int nfamilies;
static mount_t *sock_mnt;
static spinlock_t sockfs_lock = SPINLOCK_INIT("sockfs");
static uint64_t next_ino = 1;

void sock_register(const net_proto_family_t *fam) {
    if(nfamilies < MAX_FAMILIES)
        families[nfamilies++] = fam;
}

static const net_proto_family_t *find_family(int family) {
    for(int i = 0; i < nfamilies; i++)
        if(families[i]->family == family)
            return families[i];
    return NULL;
}

int sock_nonblock(socket_t *s, int flags) {
    return (s->file && (s->file->mode & VFS_NONBLOCK)) || (flags & MSG_DONTWAIT);
}

uint64_t iov_total(const struct iovec *iov, uint64_t niov) {
    uint64_t n = 0;
    for(uint64_t i = 0; i < niov; i++)
        n += iov[i].iov_len;
    return n;
}

void iov_from(const struct iovec *iov, uint64_t niov, void *dst, uint64_t len) {
    uint8_t *d = (uint8_t *) dst;
    for(uint64_t i = 0; i < niov && len; i++) {
        uint64_t k = iov[i].iov_len < len ? iov[i].iov_len : len;
        memcpy(d, iov[i].iov_base, k);
        d += k;
        len -= k;
    }
}

uint64_t iov_to(const struct iovec *iov, uint64_t niov, const void *src, uint64_t len) {
    const uint8_t *s = (const uint8_t *) src;
    uint64_t done = 0;
    for(uint64_t i = 0; i < niov && done < len; i++) {
        uint64_t k = iov[i].iov_len < len - done ? iov[i].iov_len : len - done;
        memcpy(iov[i].iov_base, s + done, k);
        done += k;
    }
    return done;
}

/* ------------------------------------------------------------------------- */
/* Files                                                                     */
/* ------------------------------------------------------------------------- */

static socket_t *sock_of(vfile_t *f) {
    return (socket_t *) f->vn->priv;
}

static int64_t sockf_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) off;
    struct iovec iov = {buf, n};
    sock_msg_t m = {.iov = &iov, .niov = 1};
    return sock_recvmsg(sock_of(f), &m, 0);
}

static int64_t sockf_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) off;
    struct iovec iov = {(void *) buf, n};
    sock_msg_t m = {.iov = &iov, .niov = 1};
    return sock_sendmsg(sock_of(f), &m, 0);
}

static int sockf_poll(vfile_t *f) {
    socket_t *s = sock_of(f);
    return s->ops->poll(s);
}

static sigsrc_t *sockf_source(vfile_t *f) {
    socket_t *s = sock_of(f);
    return s->ops->source(s);
}

static int sockf_ioctl(vfile_t *f, uint64_t req, void *arg) {
    socket_t *s = sock_of(f);
    int r = s->ops->ioctl ? s->ops->ioctl(s, req, arg) : -ENOIOCTLCMD;
    if(r == -ENOIOCTLCMD)
        r = netdev_ioctl(req, arg);
    return r == -ENOIOCTLCMD ? -ENOTTY : r;
}

// The last open of the socket went away (sockfs mount lock held)
static void sockf_close(vfile_t *f) {
    socket_t *s = sock_of(f);
    if(s->ops->release)
        s->ops->release(s);
    s->sk = NULL;
    s->file = NULL;
}

static void sock_vn_release(vnode_t *vn) {
    kfree(vn->priv);
}

static const vnode_ops_t sock_vnode_ops = { .release = sock_vn_release };
static const file_ops_t sock_file_ops = {
    .read = sockf_read,
    .write = sockf_write,
    .close = sockf_close,
    .poll = sockf_poll,
    .source = sockf_source,
    .ioctl = sockf_ioctl,
    .stream = 1,
};
static const vnode_ops_t sock_root_ops = { 0 };
static const file_ops_t sock_root_fops = { 0 };

static int sockfs_mount(mount_t *m, void *data) {
    (void) data;
    strcpy(m->fsname, "sockfs");
    m->root = vnode_new(m, 0, FS_DIR, &sock_root_ops, &sock_root_fops, NULL);
    return m->root ? VFS_OK : VFS_ENOMEM;
}

static fs_type_t sockfs_type = {
    .name = "sockfs",
    .mount = sockfs_mount,
    .flags = FS_IO_UNLOCKED,
};

socket_t *sock_from_file(vfile_t *f) {
    return f && sock_mnt && f->vn->mnt == sock_mnt && f->vn != sock_mnt->root ? sock_of(f) : NULL;
}

/**
 * An open file for s (which it then owns: freed with its vnode). On failure
 * s is still the caller's
 */
static int sock_file(socket_t *s) {
    if(sock_mnt == NULL) {
        mount_t *m = vfs_kern_mount(&sockfs_type, "socket", NULL);
        if(m == NULL)
            return VFS_ENOMEM;
        uint64_t flags = spin_lock_irqsave(&sockfs_lock);
        if(sock_mnt == NULL)
            sock_mnt = m;
        spin_unlock_irqrestore(&sockfs_lock, flags);
    }
    mutex_lock(sock_mnt->lock);
    vnode_t *vn = vnode_new(sock_mnt, ++next_ino, FS_FILE, &sock_vnode_ops, &sock_file_ops, s);
    mutex_unlock(sock_mnt->lock);
    if(vn == NULL)
        return VFS_ENOMEM;
    int err;
    s->file = vfs_open_vnode(vn, VFS_READ | VFS_WRITE, &err);
    mutex_lock(sock_mnt->lock);
    if(s->file == NULL)
        vn->priv = NULL;    // s stays the caller's
    vnode_put(vn);          // the open file holds it now
    mutex_unlock(sock_mnt->lock);
    return s->file ? VFS_OK : err;
}

static socket_t *sock_alloc(int family, int type, int protocol) {
    socket_t *s = kmalloc(sizeof(socket_t));
    if(s) {
        memset(s, 0, sizeof(*s));
        s->family = family;
        s->type = type;
        s->protocol = protocol;
    }
    return s;
}

// A socket the family made (ops, sk) gets its file; on failure the family releases it
static int sock_attach_file(socket_t *s) {
    int r = sock_file(s);
    if(r < 0) {
        if(s->ops && s->ops->release)
            s->ops->release(s);
        kfree(s);
    }
    return r;
}

int sock_create(int family, int type, int protocol, socket_t **out) {
    const net_proto_family_t *fam = find_family(family);
    if(fam == NULL)
        return -EAFNOSUPPORT;
    socket_t *s = sock_alloc(family, type, protocol);
    if(s == NULL)
        return -ENOMEM;
    int r = fam->create(s, protocol);
    if(r < 0) {
        kfree(s);
        return r;
    }
    if((r = sock_attach_file(s)) < 0)
        return r;
    *out = s;
    return 0;
}

int sock_socketpair(int family, int type, int protocol, socket_t **pa, socket_t **pb) {
    const net_proto_family_t *fam = find_family(family);
    if(fam == NULL)
        return -EAFNOSUPPORT;
    socket_t *a = sock_alloc(family, type, protocol), *b = sock_alloc(family, type, protocol);
    int r = (a && b) ? 0 : -ENOMEM;
    if(r == 0 && (r = fam->create(a, protocol)) == 0 && (r = fam->create(b, protocol)) < 0)
        a->ops->release(a);
    if(r == 0 && !a->ops->socketpair) {
        r = -EOPNOTSUPP;
        a->ops->release(a);
        b->ops->release(b);
    }
    if(r == 0 && (r = a->ops->socketpair(a, b)) < 0) {
        a->ops->release(a);
        b->ops->release(b);
    }
    if(r < 0) {
        kfree(a);
        kfree(b);
        return r;
    }
    if((r = sock_attach_file(a)) < 0) {
        b->ops->release(b);     // like a peer that closed
        kfree(b);
        return r;
    }
    if((r = sock_attach_file(b)) < 0) {
        vfs_close(a->file);
        return r;
    }
    *pa = a;
    *pb = b;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Calls                                                                     */
/* ------------------------------------------------------------------------- */

#define CALL(op, ...) (s->ops->op ? s->ops->op(__VA_ARGS__) : -EOPNOTSUPP)

int sock_bind(socket_t *s, const struct sockaddr *a, socklen_t len) {
    return CALL(bind, s, a, len);
}

int sock_connect(socket_t *s, const struct sockaddr *a, socklen_t len) {
    return CALL(connect, s, a, len);
}

int sock_listen(socket_t *s, int backlog) {
    return CALL(listen, s, backlog);
}

int sock_getname(socket_t *s, struct sockaddr *a, socklen_t *len, int peer) {
    return CALL(getname, s, a, len, peer);
}

int sock_shutdown(socket_t *s, int how) {
    if(how < SHUT_RD || how > SHUT_RDWR)
        return -EINVAL;
    return CALL(shutdown, s, how);
}

int64_t sock_sendmsg(socket_t *s, sock_msg_t *m, int flags) {
    return CALL(sendmsg, s, m, flags);
}

int64_t sock_recvmsg(socket_t *s, sock_msg_t *m, int flags) {
    return CALL(recvmsg, s, m, flags);
}

int sock_accept(socket_t *s, socket_t **out) {
    if(!s->ops->accept)
        return -EOPNOTSUPP;
    socket_t *ns = sock_alloc(s->family, s->type, s->protocol);
    if(ns == NULL)
        return -ENOMEM;
    ns->ops = s->ops;
    int r = s->ops->accept(s, ns, sock_nonblock(s, 0));
    if(r < 0) {
        kfree(ns);
        return r;
    }
    if((r = sock_attach_file(ns)) < 0)
        return r;
    *out = ns;
    return 0;
}

// struct timeval as the program has it
typedef struct {
    int64_t sec, usec;
} k_timeval_t;

int sock_setsockopt(socket_t *s, int level, int name, const void *val, socklen_t len) {
    if(level == SOL_SOCKET && (name == SO_RCVTIMEO || name == SO_SNDTIMEO)) {
        if(len < sizeof(k_timeval_t))
            return -EINVAL;
        const k_timeval_t *tv = (const k_timeval_t *) val;
        if(tv->sec < 0 || tv->usec < 0 || tv->usec >= 1000000)
            return -EINVAL;
        uint64_t ns = (uint64_t) tv->sec * NSEC_PER_SEC + (uint64_t) tv->usec * 1000;
        if(name == SO_RCVTIMEO)
            s->rcvtimeo_ns = ns;
        else
            s->sndtimeo_ns = ns;
        return 0;
    }
    return s->ops->setsockopt ? s->ops->setsockopt(s, level, name, val, len) : -ENOPROTOOPT;
}

int sock_getsockopt(socket_t *s, int level, int name, void *val, socklen_t *len) {
    if(level == SOL_SOCKET) {
        if(name == SO_TYPE) {
            if(*len < sizeof(int))
                return -EINVAL;
            *(int *) val = s->type;
            *len = sizeof(int);
            return 0;
        }
        if(name == SO_RCVTIMEO || name == SO_SNDTIMEO) {
            if(*len < sizeof(k_timeval_t))
                return -EINVAL;
            uint64_t ns = name == SO_RCVTIMEO ? s->rcvtimeo_ns : s->sndtimeo_ns;
            k_timeval_t *tv = (k_timeval_t *) val;
            tv->sec = (int64_t) (ns / NSEC_PER_SEC);
            tv->usec = (int64_t) (ns % NSEC_PER_SEC / 1000);
            *len = sizeof(k_timeval_t);
            return 0;
        }
    }
    int r = s->ops->getsockopt ? s->ops->getsockopt(s, level, name, val, len) : -ENOPROTOOPT;
    if(r == -ENOPROTOOPT && level == SOL_SOCKET && name == SO_ERROR && *len >= sizeof(int)) {
        *(int *) val = 0;
        *len = sizeof(int);
        r = 0;
    }
    return r;
}
