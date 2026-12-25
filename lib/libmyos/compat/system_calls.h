/*
 * Raw system calls: the numbers of the kernel (syscall_nr.h: SYS_READ, the MyOS
 * ones like SYS_SPAWN) for musl's syscall(), which gives -1 and errno on error
 */
#ifndef SYSTEM_CALLS_H
#define SYSTEM_CALLS_H

#include <unistd.h>
#include <syscall_nr.h>

#define syscall6(n, a1, a2, a3, a4, a5, a6) syscall(n, a1, a2, a3, a4, a5, a6)

#endif
