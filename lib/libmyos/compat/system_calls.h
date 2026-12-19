/*
 * <system_calls.h> of lib/libc for code built with musl (lib/libc/handle.c in
 * libmyos): the MyOS system call numbers and syscall/syscall6 over musl's
 * syscall(), which has the same result (-1 and errno on error)
 */
#ifndef SYSTEM_CALLS_H
#define SYSTEM_CALLS_H

#include <unistd.h>
#include <syscall_nr.h>

#define syscall6(n, a1, a2, a3, a4, a5, a6) syscall(n, a1, a2, a3, a4, a5, a6)

#endif
