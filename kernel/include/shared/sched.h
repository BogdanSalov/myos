#ifndef SCHED_USER_H
#define SCHED_USER_H

#include <types.h>

/*
 * clone() flags: the Linux values (shared by the kernel, kernel/proc/thread.c, and the
 * C library). A thread is CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND |
 * CLONE_THREAD (all five: MyOS has no other kind of sharing); without
 * CLONE_VM clone is fork (exit signal SIGCHLD or 0, optional child stack).
 */
#define CSIGNAL                 0x000000ff  // exit signal (fork-like clone)
#define CLONE_VM                0x00000100
#define CLONE_FS                0x00000200
#define CLONE_FILES             0x00000400
#define CLONE_SIGHAND           0x00000800
#define CLONE_VFORK             0x00004000  // the parent waits until the child runs exec or ends
#define CLONE_THREAD            0x00010000
#define CLONE_SYSVSEM           0x00040000  // accepted, nothing to share
#define CLONE_SETTLS            0x00080000  // tls = the new thread's %fs base
#define CLONE_PARENT_SETTID     0x00100000  // *ptid = tid (in the caller's memory)
#define CLONE_CHILD_CLEARTID    0x00200000  // at exit: *ctid = 0 + futex wake
#define CLONE_DETACHED          0x00400000  // ignored (like Linux)
#define CLONE_CHILD_SETTID      0x01000000  // *ctid = tid (threads only)

#define CLONE_THREAD_FLAGS      (CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD)


/*
 * CPU affinity like glibc/Linux: a set of CPUs (bit i: CPU i). The kernel
 * keeps 64 CPUs (MAX_CPUS); the set has room for 1024 like glibc's.
 *
 *     cpu_set_t set;
 *     CPU_ZERO(&set);
 *     CPU_SET(2, &set);
 *     sched_setaffinity(0, sizeof(set), &set);    // this thread on CPU 2 only
 */
#define CPU_SETSIZE 1024

typedef struct {
    unsigned long bits[CPU_SETSIZE / 64];
} cpu_set_t;

#define CPU_ZERO(s)         do { for(int __i = 0; __i < CPU_SETSIZE / 64; __i++) (s)->bits[__i] = 0; } while(0)
#define CPU_SET(c, s)       ((void) ((c) < CPU_SETSIZE ? ((s)->bits[(c) / 64] |= 1UL << ((c) % 64)) : 0))
#define CPU_CLR(c, s)       ((void) ((c) < CPU_SETSIZE ? ((s)->bits[(c) / 64] &= ~(1UL << ((c) % 64))) : 0))
#define CPU_ISSET(c, s)     ((c) < CPU_SETSIZE && ((s)->bits[(c) / 64] >> ((c) % 64)) & 1)
#define CPU_COUNT(s)        __cpu_count(s)

#ifndef __MYOS_KERNEL__
int __cpu_count(const cpu_set_t *s);
// pid: a thread id (0: the calling thread). 0, -1 with errno
int sched_setaffinity(int pid, size_t size, const cpu_set_t *set);
int sched_getaffinity(int pid, size_t size, cpu_set_t *set);
int sched_yield();
int sched_getcpu();         // the CPU running the caller now (getcpu), -1 on error
int getcpu(unsigned *cpu, unsigned *node);
#endif

#endif
