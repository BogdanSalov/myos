#ifndef MM_UACCESS_H
#define MM_UACCESS_H

#include <types.h>
#include <shared/sys/uio.h>

/*
 * The only way to the memory of a program: another thread of it may unmap a buffer
 * at any moment, also after a check, so only a copy that recovers from the page fault
 * is safe. Any other kernel access to a user address is a bug: the exception handler
 * panics (and with SMAP the CPU refuses it).
 *
 * 0 on success, -EFAULT for an inaccessible range (part of it may be copied).
 * 4 and 8 bytes at an aligned address are copied in one access. May map or copy
 * pages (page faults): not with mmap_lock or as->lock held.
 */
int copy_from_user(void *dst, const void *src, size_t len);
int copy_to_user(void *dst, const void *src, size_t len);
// The length with the NUL; -EFAULT, or -ENAMETOOLONG: no NUL in max bytes
int64_t copy_from_user_string(char *dst, const char *src, size_t max);
int copy_from_user_u64(uint64_t *dst, const uint64_t *src);
int copy_to_user_u64(uint64_t *dst, uint64_t value);
int copy_from_user_int(int *dst, const int *src);
int copy_to_user_int(int *dst, int value);
// Whether the range can be accessed now. Only to refuse a bad address before the call
// does anything: the copy later can fail all the same
int user_ok(const void *addr, size_t len, int write);

/*
 * A kernel buffer for data that goes between a program and code that takes kernel
 * memory only (files, sockets, drivers). Long data goes through it in pieces
 */
#define UBUF_SMALL  512
#define UBUF_MAX    (128 * 1024)
typedef struct ubuf {
    uint8_t *data;
    size_t size;                // of a piece
    uint8_t small[UBUF_SMALL];
} ubuf_t;

// For want bytes, in pieces if that is a lot or memory is short. 0 or -ENOMEM
int ubuf_get(ubuf_t *b, uint64_t want);
void ubuf_put(ubuf_t *b);

/*
 * The buffers of a program one after the other: the iovecs are a kernel copy, what they
 * point to is not. uiov_init checks them: 0 or -errno
 */
#define UIOV_SMALL  8
typedef struct uiov {
    struct iovec *iov;
    uint64_t n, i, off;         // the next byte: off in iov[i]
    uint64_t total;
    struct iovec small[UIOV_SMALL];
} uiov_t;

int uiov_init(uiov_t *u, uint64_t uiov, uint64_t cnt, int write);
int uiov_init_one(uiov_t *u, uint64_t buf, uint64_t len, int write);
void uiov_free(uiov_t *u);
// The next len bytes from or to the program. 0 or -EFAULT
int uiov_copy(uiov_t *u, void *kernel, uint64_t len, int to_user);

#endif
