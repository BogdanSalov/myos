#ifndef SYS_UIO_H
#define SYS_UIO_H

/*
 * Scatter/gather I/O (shared by the kernel and the C library): readv/writev
 * (Linux 19/20), preadv/pwritev (295/296), sendmsg/recvmsg
 */

#include <types.h>

struct iovec {
    void *iov_base;
    size_t iov_len;
};

#define UIO_MAXIOV  1024        // entries in one call (Linux IOV_MAX)
#define IOV_MAX     UIO_MAXIOV

#endif
