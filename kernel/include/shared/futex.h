#ifndef LIB_FUTEX_H
#define LIB_FUTEX_H

/*
 * futex(uaddr, op, val, timeout, uaddr2, val3) (system call 73, kernel/proc/futex.c):
 * waiting on and waking a 32 bit word of memory, the base of mutexes, condition
 * variables and thread join. The values are Linux's (musl uses them).
 *   FUTEX_WAIT: sleeps if *uaddr == val (else EAGAIN), until FUTEX_WAKE on the
 *       same word, the relative timeout (struct timespec *, NULL: none; ETIMEDOUT)
 *       or a signal (EINTR)
 *   FUTEX_WAKE: wakes at most val sleepers -> how many woke
 *   FUTEX_REQUEUE: wakes val, moves at most (long) timeout others to uaddr2
 *   FUTEX_CMP_REQUEUE: the same if *uaddr == val3 (else EAGAIN)
 * FUTEX_PRIVATE_FLAG: the word is not shared with other processes (keyed by
 * address space + address); without it a word in MAP_SHARED memory is found by
 * its physical page, so other processes mapping it meet on it too.
 */
#define FUTEX_WAIT          0
#define FUTEX_WAKE          1
#define FUTEX_REQUEUE       3
#define FUTEX_CMP_REQUEUE   4
#define FUTEX_PRIVATE_FLAG  128
#define FUTEX_CLOCK_REALTIME 256

#define FUTEX_WAIT_PRIVATE  (FUTEX_WAIT | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAKE_PRIVATE  (FUTEX_WAKE | FUTEX_PRIVATE_FLAG)

#endif
