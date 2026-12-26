#ifndef NET_SOCKET_H
#define NET_SOCKET_H

#include <types.h>
#include <fs/vfs.h>
#include <shared/sys/socket.h>

/*
 * The generic socket layer (kernel/net/socket.c), like Linux's kernel/net/socket.c: a
 * socket is an open file of the pathless "sockfs"; what it does comes from
 * its address family (AF_UNIX: kernel/net/unix.c, AF_INET: kernel/net/ipv4/af_inet.c)
 * through proto_ops. The system calls (kernel/net/socket_syscalls.c) copy and check
 * the program's arguments, then call these.
 *
 * Addresses reach the families as kernel copies (struct sockaddr, at most
 * sizeof(struct sockaddr_storage)); data buffers stay the program's, already
 * checked by the system call (iovecs in sock_msg_t).
 */
typedef struct socket socket_t;

typedef struct sock_msg {
    const struct iovec *iov;    // checked buffers of the program
    uint64_t niov;
    struct sockaddr *name;      // send: destination (NULL: connected); recv: room for the source
    socklen_t namelen;          // send: its length; recv: room in, length out (0: none)
    vfile_t **files;            // SCM_RIGHTS (AF_UNIX): send: files; recv: room for them
    int nfds;                   // send: how many; recv: room in, got out
    int flags;                  // recv out: MSG_TRUNC, MSG_CTRUNC
} sock_msg_t;

typedef struct proto_ops {
    int family;
    int (*bind)(socket_t *s, const struct sockaddr *addr, socklen_t len);
    int (*connect)(socket_t *s, const struct sockaddr *addr, socklen_t len);
    int (*listen)(socket_t *s, int backlog);
    int (*accept)(socket_t *s, socket_t *ns, int nonblock);    // ns: a new socket of the family
    int (*getname)(socket_t *s, struct sockaddr *addr, socklen_t *len, int peer);
    int (*shutdown)(socket_t *s, int how);
    int64_t (*sendmsg)(socket_t *s, sock_msg_t *m, int flags);
    int64_t (*recvmsg)(socket_t *s, sock_msg_t *m, int flags);
    int (*poll)(socket_t *s);
    sigsrc_t *(*source)(socket_t *s);   // file_ops_t.source: the same as long as the socket has its file
    int (*ioctl)(socket_t *s, uint64_t req, void *uarg);        // -ENOIOCTLCMD: not its own
    int (*setsockopt)(socket_t *s, int level, int name, const void *val, socklen_t len);  // kernel copy
    int (*getsockopt)(socket_t *s, int level, int name, void *val, socklen_t *len);
    int (*socketpair)(socket_t *a, socket_t *b);
    void (*release)(socket_t *s);   // the last close
} proto_ops_t;

struct socket {
    int family, type, protocol;
    const proto_ops_t *ops;
    void *sk;                   // the family's state
    vfile_t *file;              // its open file (no reference)
    uint64_t rcvtimeo_ns;       // SO_RCVTIMEO (0: none)
    uint64_t sndtimeo_ns;
};

typedef struct net_proto_family {
    int family;
    // Sets s->ops and s->sk for (s->type, protocol). 0 or -errno
    int (*create)(socket_t *s, int protocol);
} net_proto_family_t;

void sock_register(const net_proto_family_t *fam);
int sock_create(int family, int type, int protocol, socket_t **out);    // with its file
socket_t *sock_from_file(vfile_t *f);           // NULL: not a socket
// Blocking? (O_NONBLOCK on the file or MSG_DONTWAIT)
int sock_nonblock(socket_t *s, int flags);
// Copies between iovecs (program buffers, already checked) and the kernel
uint64_t iov_total(const struct iovec *iov, uint64_t niov);
void iov_from(const struct iovec *iov, uint64_t niov, void *dst, uint64_t len);     // first len bytes
uint64_t iov_to(const struct iovec *iov, uint64_t niov, const void *src, uint64_t len); // copied

// The calls (fd already turned into a socket)
int sock_bind(socket_t *s, const struct sockaddr *a, socklen_t len);
int sock_connect(socket_t *s, const struct sockaddr *a, socklen_t len);
int sock_listen(socket_t *s, int backlog);
int sock_accept(socket_t *s, socket_t **out);
int sock_getname(socket_t *s, struct sockaddr *a, socklen_t *len, int peer);
int sock_shutdown(socket_t *s, int how);
int64_t sock_sendmsg(socket_t *s, sock_msg_t *m, int flags);
int64_t sock_recvmsg(socket_t *s, sock_msg_t *m, int flags);
int sock_setsockopt(socket_t *s, int level, int name, const void *val, socklen_t len);
int sock_getsockopt(socket_t *s, int level, int name, void *val, socklen_t *len);
int sock_socketpair(int family, int type, int protocol, socket_t **a, socket_t **b);

void unix_init();               // AF_UNIX (kernel/net/unix.c)

#endif
