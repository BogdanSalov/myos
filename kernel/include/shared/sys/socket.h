#ifndef SYS_SOCKET_H
#define SYS_SOCKET_H

#include <types.h>
#include "uio.h"

/*
 * Sockets (shared with the kernel: kernel/net/socket.c is the generic layer).
 * AF_INET (IPv4): kernel/include/shared/netinet/in.h, net/ipv4/af_inet.c.
 *
 * Local sockets (AF_UNIX, SOCK_STREAM, kernel/net/unix.c): the channel between programs,
 * like a pipe in both directions, plus open descriptors passed along
 *
 *   server:  s = socket(AF_UNIX, SOCK_STREAM, 0); bind(s, name); listen(s, 8);
 *            c = accept(s, NULL, NULL);       // one descriptor per client
 *   client:  s = socket(AF_UNIX, SOCK_STREAM, 0); connect(s, name);
 *   both:    read / write (send / recv), poll; close: the other end reads 0 (EOF)
 *            and gets POLLHUP, its writes fail with EPIPE (and SIGPIPE)
 *
 * Names ("/run/wm" in sun_path) are kept by the kernel, not on a disk: a name
 * exists while the socket bound to it is open (bind gives EADDRINUSE meanwhile).
 * connect doesn't wait for accept: it fails with ECONNREFUSED if nobody listens,
 * EAGAIN if the queue of the listener (listen backlog) is full.
 *
 * Descriptors travel with the data: sendmsg with SCM_RIGHTS (or send_fds) attaches
 * up to SCM_MAX_FD of them to the first byte sent; recvmsg (recv_fds) gets them
 * with that byte, as new descriptors of the receiver (the same open files: a shared
 * memory buffer, a pipe...). A plain read of that byte closes them. A read never
 * goes past the start of the next message that carries descriptors.
 */

#define AF_UNSPEC       0
#define AF_UNIX         1
#define AF_LOCAL        AF_UNIX
#define AF_INET         2           // IPv4 (kernel/include/shared/netinet/in.h)
#define PF_UNSPEC       AF_UNSPEC
#define PF_UNIX         AF_UNIX
#define PF_INET         AF_INET
#define SOCK_STREAM     1
#define SOCK_DGRAM      2           // AF_INET: UDP, or ICMP echo with IPPROTO_ICMP
#define SOCK_RAW        3
#define SOCK_NONBLOCK   04000       // socket type flags: O_NONBLOCK, O_CLOEXEC
#define SOCK_CLOEXEC    02000000

#define SOMAXCONN       64
#define SOCK_BUF_SIZE   65536       // bytes buffered in each direction
#define SCM_MAX_FD      8

typedef uint32_t socklen_t;
typedef uint16_t sa_family_t;

struct sockaddr {
    sa_family_t sa_family;
    char sa_data[14];
};

// Room for any address (the kernel copies at most this much)
struct sockaddr_storage {
    sa_family_t ss_family;
    char __ss_data[126];
};

struct sockaddr_un {
    sa_family_t sun_family;         // AF_UNIX
    char sun_path[108];             // the name, ends with 0
};

// sendmsg / recvmsg: struct iovec is in sys/uio.h

struct msghdr {
    void *msg_name;                 // datagrams: the address (sendmsg: to, recvmsg: from)
    socklen_t msg_namelen;
    struct iovec *msg_iov;
    size_t msg_iovlen;
    void *msg_control;              // struct cmsghdr with SCM_RIGHTS
    size_t msg_controllen;
    int msg_flags;                  // recvmsg: MSG_CTRUNC if descriptors were lost
};

struct cmsghdr {
    size_t cmsg_len;                // CMSG_LEN(data bytes)
    int cmsg_level;                 // SOL_SOCKET
    int cmsg_type;                  // SCM_RIGHTS: the data is an int array of descriptors
};

#define SOL_SOCKET      1
#define SCM_RIGHTS      1
#define MSG_PEEK        0x02        // datagram sockets: leave it in the queue
#define MSG_CTRUNC      0x08
#define MSG_TRUNC       0x20        // the datagram was longer than the buffer
#define MSG_DONTWAIT    0x40
#define MSG_WAITALL     0x100       // stream sockets: wait for the whole buffer
#define MSG_NOSIGNAL    0x4000
#define MSG_CMSG_CLOEXEC 0x40000000 // received descriptors get FD_CLOEXEC

// setsockopt / getsockopt, level SOL_SOCKET (Linux values)
#define SO_REUSEADDR    2
#define SO_TYPE         3
#define SO_ERROR        4
#define SO_BROADCAST    6
#define SO_SNDBUF       7
#define SO_RCVBUF       8
#define SO_KEEPALIVE    9           // TCP: probe an idle connection (TCP_KEEPIDLE/INTVL/CNT)
#define SO_LINGER       13          // struct linger; l_onoff with l_linger 0: close sends RST
#define SO_BINDTODEVICE 25          // interface name ("eth0"; "" undoes it): send and receive only there
#define SO_RCVTIMEO     20          // struct timeval: recv gives EAGAIN after it
#define SO_SNDTIMEO     21

struct linger {
    int l_onoff;
    int l_linger;
};

// shutdown
#define SHUT_RD         0
#define SHUT_WR         1           // the other side reads the end of the data
#define SHUT_RDWR       2

#define CMSG_ALIGN(len)     (((len) + sizeof(size_t) - 1) & ~(sizeof(size_t) - 1))
#define CMSG_SPACE(len)     (CMSG_ALIGN(sizeof(struct cmsghdr)) + CMSG_ALIGN(len))
#define CMSG_LEN(len)       (CMSG_ALIGN(sizeof(struct cmsghdr)) + (len))
#define CMSG_DATA(c)        ((unsigned char *) (c) + CMSG_ALIGN(sizeof(struct cmsghdr)))
#define CMSG_FIRSTHDR(m)    ((m)->msg_controllen >= sizeof(struct cmsghdr) ? \
                             (struct cmsghdr *) (m)->msg_control : (struct cmsghdr *) 0)
#define CMSG_NXTHDR(m, c)   ((struct cmsghdr *) 0)     // one SCM_RIGHTS block at most

#ifndef __MYOS_KERNEL__
int socket(int domain, int type, int protocol);
int bind(int fd, const struct sockaddr *addr, socklen_t len);
int listen(int fd, int backlog);
int accept(int fd, struct sockaddr *addr, socklen_t *len);
int connect(int fd, const struct sockaddr *addr, socklen_t len);
int socketpair(int domain, int type, int protocol, int sv[2]);
long send(int fd, const void *buf, size_t len, int flags);
long recv(int fd, void *buf, size_t len, int flags);
long sendto(int fd, const void *buf, size_t len, int flags, const struct sockaddr *to, socklen_t tolen);
long recvfrom(int fd, void *buf, size_t len, int flags, struct sockaddr *from, socklen_t *fromlen);
long sendmsg(int fd, const struct msghdr *msg, int flags);
long recvmsg(int fd, struct msghdr *msg, int flags);
int shutdown(int fd, int how);
int getsockname(int fd, struct sockaddr *addr, socklen_t *len);
int getpeername(int fd, struct sockaddr *addr, socklen_t *len);
int setsockopt(int fd, int level, int name, const void *val, socklen_t len);
int getsockopt(int fd, int level, int name, void *val, socklen_t *len);
// Simpler: data with descriptors. recv_fds: *nfds in = room in fds, out = got
long send_fds(int fd, const void *buf, size_t len, const int *fds, int nfds);
long recv_fds(int fd, void *buf, size_t len, int *fds, int *nfds);
#endif

#endif
