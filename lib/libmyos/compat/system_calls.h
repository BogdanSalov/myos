/*
 * Raw system calls: the numbers of the kernel (syscall_nr.h: SYS_READ, the MyOS
 * ones like SYS_SPAWN) for musl's syscall(), which gives -1 and errno on error
 */
#ifndef SYSTEM_CALLS_H
#define SYSTEM_CALLS_H

#include <unistd.h>
#include <syscall_nr.h>

// syscall() reads each argument as a long, and an int among the "..." has anything in
// its upper half: every argument is made a long here
#define syscall6(n, a1, a2, a3, a4, a5, a6) \
    syscall(n, (long) (a1), (long) (a2), (long) (a3), (long) (a4), (long) (a5), (long) (a6))
#define syscall5(n, a1, a2, a3, a4, a5) syscall6(n, a1, a2, a3, a4, a5, 0)

#endif
