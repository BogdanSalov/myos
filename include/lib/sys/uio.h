#ifndef SYS_UIO_H
#define SYS_UIO_H

/*
 * Scatter/gather I/O (shared by the kernel and the C library): readv/writev
 * (Linux 19/20), preadv/pwritev (295/296), sendmsg/recvmsg
 */

#include "../../types.h"

struct iovec {
    void *iov_base;
    size_t iov_len;
};

#define UIO_MAXIOV  1024        // entries in one call (Linux IOV_MAX)
#define IOV_MAX     UIO_MAXIOV

#ifndef __MYOS_KERNEL__
long readv(int fd, const struct iovec *iov, int iovcnt);
long writev(int fd, const struct iovec *iov, int iovcnt);
long preadv(int fd, const struct iovec *iov, int iovcnt, long off);
long pwritev(int fd, const struct iovec *iov, int iovcnt, long off);
#endif

#endif
