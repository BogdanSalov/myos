/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#include <lib/string.h>
#include <lib/stdlib.h>
#include <lib/system_calls.h>
#include <lib/errno.h>
#include <lib/termios.h>
#include <lib/unistd.h>

/*
 * The x86_64 Linux system call ABI: the syscall instruction, number in rax,
 * arguments in rdi, rsi, rdx, r10, r8, r9; the CPU overwrites rcx (return
 * address) and r11 (rflags), the kernel keeps every other register.
 */

/**
 * The kernel returns -errno on error: errno gets the number and the result is -1
 */
long syscall(long n, long a1, long a2, long a3, long a4, long a5) {
    long ret;
    register long r10 asm("r10") = a4;
    register long r8 asm("r8") = a5;
    asm volatile("syscall"
                 : "=a" (ret)
                 : "a" (n), "D" (a1), "S" (a2), "d" (a3), "r" (r10), "r" (r8)
                 : "rcx", "r11", "memory");
    if(ret < 0 && ret >= -ERRNO_MAX) {
        errno = (int) -ret;
        return -1;
    }
    return ret;
}

/**
 * Without errno (the TLS block may not exist yet: crt0): returns -errno on error
 */
long __syscall_raw(long n, long a1, long a2, long a3) {
    long ret;
    asm volatile("syscall" : "=a" (ret) : "a" (n), "D" (a1), "S" (a2), "d" (a3) : "rcx", "r11", "memory");
    return ret;
}

/**
 * Six arguments (mmap): the sixth in r9
 */
long syscall6(long n, long a1, long a2, long a3, long a4, long a5, long a6) {
    long ret;
    register long r10 asm("r10") = a4;
    register long r8 asm("r8") = a5;
    register long r9 asm("r9") = a6;
    asm volatile("syscall"
                 : "=a" (ret)
                 : "a" (n), "D" (a1), "S" (a2), "d" (a3), "r" (r10), "r" (r8), "r" (r9)
                 : "rcx", "r11", "memory");
    if(ret < 0 && ret >= -ERRNO_MAX) {
        errno = (int) -ret;
        return -1;
    }
    return ret;
}

void *syscall_call(int n) {
    return (void *) syscall(n, 0, 0, 0, 0, 0);
}

void system(char *arg) {
    if(strcmp(arg, "clear") == 0) {
        // Every terminal understands ANSI (consoled, term, the serial line)
        write(1, "\x1b[H\x1b[2J", 7);
    }
}

char *pwd() {
    char *buf = (char *) malloc(256);
    if(buf && syscall(SYS_GETCWD, (long) buf, 256, 0, 0, 0) < 0)
        buf[0] = 0;
    return buf;
}
