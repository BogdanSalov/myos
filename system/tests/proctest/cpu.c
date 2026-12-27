/*
 * What a program has of the CPU: the stack and the SSE and AVX registers
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <myos.h>
#include "proctest.h"

int deep(int n) {
    // About 1KB of stack per call
    volatile char buf[1000];
    buf[0] = (char) n;
    if(n == 0)
        return buf[0];
    return deep(n - 1) + buf[0];
}

// A system call writes into a big stack buffer whose pages were never touched
static int __attribute__((noinline)) read_to_stack(void) {
    char buf[600 * 1024];
    int fd = open("/proc/version", O_RDONLY);
    int n = (fd >= 0) ? read(fd, buf + 500 * 1024, 64) : -1;
    if(fd >= 0)
        close(fd);
    return n > 0 && strncmp(buf + 500 * 1024, "MyOS", 4) == 0;
}

// ymm6 holds a pattern during a system call: 1 if it is still there after it
int ymm_across_syscall(long nr, long arg1, long arg2, long *ret) {
    uint64_t in[4] = {0x1111, 0x2222, 0x3333, 0x4444}, out[4];
    asm volatile("vmovdqu %[in], %%ymm6\n\t"
                 "syscall\n\t"
                 "vmovdqu %%ymm6, %[out]\n\t"
                 "vzeroupper"
                 : [out] "=m" (out), "=a" (*ret)
                 : [in] "m" (in), "a" (nr), "D" (arg1), "S" (arg2)
                 : "xmm6", "rcx", "r11", "memory");
    return memcmp(in, out, sizeof(in)) == 0;
}

void test_stack(void) {
    int want = 0;
    for(int i = 1; i <= 4000; i++)
        want += (char) i;
    check("4MB of stack (grows on demand)", deep(4000) == want);
    check("system call into new stack pages", read_to_stack());
    int status = 0;
    int pid = spawn(test_self, "overflow", SPAWN_BACKGROUND);
    check("stack overflow stops the program", pid > 0 && waitpid(pid, &status, 0) == pid && status != 0);
}

/*
 * Floating point: the kernel keeps the SSE/x87 registers of every program.
 * fpu_spin adds the same number many times in registers; another program
 * doing the same with another number at the same time must not change the result
 */
static int fpu_spin(double step, long n) {
    double a = 0, b = 0;
    for(long i = 0; i < n; i++) {
        a += step;
        b -= step * 2;
        asm volatile("" : "+x" (a), "+x" (b));
    }
    return a == step * n && b == -step * 2 * n;
}

// The same with whole ymm registers
static int ymm_spin(uint64_t step, long n) {
    uint64_t add[4] = {step, step * 2, step * 3, step * 4}, sum[4];
    long left = n;
    asm volatile("vmovdqu %[add], %%ymm6\n\t"
                 "vpxor %%ymm7, %%ymm7, %%ymm7\n"
                 "1:\tvpaddq %%ymm6, %%ymm7, %%ymm7\n\t"
                 "dec %[left]\n\t"
                 "jnz 1b\n\t"
                 "vmovdqu %%ymm7, %[sum]\n\t"
                 "vzeroupper"
                 : [sum] "=m" (sum), [left] "+r" (left)
                 : [add] "m" (add)
                 : "xmm6", "xmm7", "cc");
    for(int i = 0; i < 4; i++)
        if(sum[i] != add[i] * n)
            return 0;
    return 1;
}

static int spin(double step) {
    return fpu_spin(step, 3000000) &&
           (!__builtin_cpu_supports("avx2") || ymm_spin((uint64_t) (step * 1000), 3000000));
}

void test_float(void) {
    // Two programs and this one count at the same time
    int p1 = spawn(test_self, "fpu 0.5", SPAWN_BACKGROUND);
    int p2 = spawn(test_self, "fpu 0.125", SPAWN_BACKGROUND);
    int ok = spin(0.25);
    int s1 = -1, s2 = -1;
    waitpid(p1, &s1, 0);
    waitpid(p2, &s2, 0);
    check("SSE and AVX registers kept between programs", ok && s1 == 0 && s2 == 0);
}

int mode_fpu(int argc, char **argv) {
    return argc > 2 && spin(atof(argv[2])) ? 0 : 1;
}

int mode_overflow(int argc, char **argv) {
    (void) argc;
    (void) argv;
    return deep(1000000);
}
