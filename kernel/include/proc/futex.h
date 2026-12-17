#ifndef PROC_FUTEX_H
#define PROC_FUTEX_H

#include <types.h>
#include <shared/futex.h>

// The futex system call of the current thread (kernel/include/shared/futex.h): >= 0 or -errno
int64_t futex_op(uint64_t uaddr, int op, uint32_t val, uint64_t timeout, uint64_t uaddr2, uint32_t val3);

#endif
