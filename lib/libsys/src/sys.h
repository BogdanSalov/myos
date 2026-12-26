#ifndef LIBSYS_SYS_H
#define LIBSYS_SYS_H

/*
 * libsys internals: the system call instruction and the call numbers.
 * Own stubs instead of the C library's syscall(): no errno, the raw result
 * (negative errno on error), the same with any libc. The numbers are the
 * kernel's (kernel/include/shared/syscall_nr.h; checked by lib/libsys/abi-check.c)
 */

#include <libsys.h>

#define MX_SYS_READ             0
#define MX_SYS_OPEN             2
#define MX_SYS_CLOSE            3
#define MX_SYS_NANOSLEEP        35
#define MX_SYS_GETCWD           79
#define MX_SYS_CHDIR            80
#define MX_SYS_GETDENTS64       217
#define MX_SYS_CLOCK_GETTIME    228

#define MX_SYS_H_CLOSE          1001
#define MX_SYS_H_DUPLICATE      1002
#define MX_SYS_H_REPLACE        1003
#define MX_SYS_H_WAIT_ONE       1004
#define MX_SYS_H_WAIT_MANY      1005
#define MX_SYS_H_SIGNAL         1006
#define MX_SYS_H_INFO           1007
#define MX_SYS_EVENT_CREATE     1008
#define MX_SYS_H_SIGNAL_WAIT    1009
#define MX_SYS_TIMER_CREATE     1010
#define MX_SYS_TIMER_SET        1011
#define MX_SYS_TIMER_CANCEL     1012
#define MX_SYS_TIMER_ACK        1013
#define MX_SYS_CHANNEL_CREATE   1014
#define MX_SYS_CHANNEL_WRITE    1015
#define MX_SYS_CHANNEL_READ     1016
#define MX_SYS_VMO_CREATE       1017
#define MX_SYS_VMO_READ         1018
#define MX_SYS_VMO_WRITE        1019
#define MX_SYS_VMO_GET_SIZE     1020
#define MX_SYS_VMO_MAP          1021
#define MX_SYS_VMO_CREATE_CHILD 1025
#define MX_SYS_SURFACE_CREATE   1022
#define MX_SYS_SURFACE_GET_VMO  1023
#define MX_SYS_SURFACE_INFO     1024
#define MX_SYS_H_FROM_FD        1030
#define MX_SYS_FD_FROM_H        1031
#define MX_SYS_PROCESS_SELF     1040
#define MX_SYS_THREAD_SELF      1041
#define MX_SYS_PROCESS_SPAWN    1042
#define MX_SYS_PROCESS_KILL     1043
#define MX_SYS_PROCESS_INFO     1044
#define MX_SYS_THREAD_INFO      1045
#define MX_SYS_STARTUP_HANDLES  1046
#define MX_SYS_PROCESS_SPAWN_CWD 1047
#define MX_SYS_CPRNG_DRAW       1050
#define MX_SYS_CPRNG_ADD_ENTROPY 1051
#define MX_SYS_INPUT_CONNECT    1060
#define MX_SYS_NET_CONNECT      1061
#define MX_SYS_SUBJECT_SELF     1070
#define MX_SYS_SUBJECT_CREATE   1071
#define MX_SYS_SUBJECT_INFO     1072
#define MX_SYS_DEVICE_ENUM            1080
#define MX_SYS_DEVICE_OPEN            1081
#define MX_SYS_DEVICE_INFO            1082
#define MX_SYS_DEVICE_GET_MMIO        1083
#define MX_SYS_DEVICE_IO_READ         1084
#define MX_SYS_DEVICE_IO_WRITE        1085
#define MX_SYS_DEVICE_SET_DMA         1086
#define MX_SYS_DEVICE_RESET           1087
#define MX_SYS_DEVICE_GET_INTERRUPT   1088
#define MX_SYS_INTERRUPT_SET_CPU      1089
#define MX_SYS_VMO_CREATE_CONTIGUOUS  1090
#define MX_SYS_DMA_PIN                1091
#define MX_SYS_DMA_UNPIN              1092
#define MX_SYS_PCI_CONFIG_READ        1093
#define MX_SYS_PCI_CONFIG_WRITE       1094
#define MX_SYS_PORT_CREATE      1100
#define MX_SYS_PORT_BIND        1101
#define MX_SYS_PORT_UNBIND      1102
#define MX_SYS_PORT_WAIT        1103
#define MX_SYS_PORT_QUEUE       1104
#define MX_SYS_COUNTER_CREATE   1105
#define MX_SYS_COUNTER_ADD      1106
#define MX_SYS_COUNTER_TAKE     1107
#define MX_SYS_PROCESS_CREATE         1110
#define MX_SYS_ASPACE_MAP             1111
#define MX_SYS_ASPACE_UNMAP           1112
#define MX_SYS_ASPACE_PROTECT         1113
#define MX_SYS_THREAD_CREATE          1114
#define MX_SYS_THREAD_START           1115
#define MX_SYS_PROCESS_START          1116

// The kernel's h_channel_read argument block (h_channel_read_args_t)
typedef struct mx_sys_channel_read_args {
    void *bytes;
    mx_handle_t *handles;
    uint32_t nbytes, nhandles;
    uint32_t actual_bytes, actual_handles;
} mx_sys_channel_read_args_t;

// h_process_create_args_t
typedef struct mx_sys_process_create_args {
    uint32_t size, flags;
    mx_handle_t subject;
    uint32_t reserved;
    char name[MX_PROCESS_NAME_MAX];
} mx_sys_process_create_args_t;

// h_process_start_args_t
typedef struct mx_sys_process_start_args {
    uint32_t size, flags;
    uint64_t handles, fds;
    uint32_t num_handles, num_fds;
    mx_thread_regs_t regs;
} mx_sys_process_start_args_t;

// h_dma_pin_args_t
typedef struct mx_sys_dma_pin_args {
    uint32_t size, version;
    mx_handle_t vmo;
    uint32_t options;
    uint64_t offset, len;
    uint64_t max_addr;
    uint64_t segs;
    uint32_t max_segs;
    uint32_t num_segs;
} mx_sys_dma_pin_args_t;

// Linux x86_64 ABI: number in rax, arguments rdi rsi rdx r10 r8 r9; the
// instruction clobbers rcx and r11
static inline long mx_syscall6(long n, long a1, long a2, long a3, long a4, long a5, long a6) {
    register long r10 __asm__("r10") = a4;
    register long r8 __asm__("r8") = a5;
    register long r9 __asm__("r9") = a6;
    long ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

#define mx_syscall0(n)                  mx_syscall6(n, 0, 0, 0, 0, 0, 0)
#define mx_syscall1(n, a)               mx_syscall6(n, (long) (a), 0, 0, 0, 0, 0)
#define mx_syscall2(n, a, b)            mx_syscall6(n, (long) (a), (long) (b), 0, 0, 0, 0)
#define mx_syscall3(n, a, b, c)         mx_syscall6(n, (long) (a), (long) (b), (long) (c), 0, 0, 0)
#define mx_syscall4(n, a, b, c, d)      mx_syscall6(n, (long) (a), (long) (b), (long) (c), (long) (d), 0, 0)
#define mx_syscall5(n, a, b, c, d, e)   mx_syscall6(n, (long) (a), (long) (b), (long) (c), (long) (d), (long) (e), 0)

// A result that is only a status (0 or -errno)
static inline mx_status_t mx_st(long r) {
    return r < 0 ? (mx_status_t) r : MX_OK;
}

// A result that is a new handle (> 0) or -errno
static inline mx_status_t mx_out_handle(long r, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    if(r < 0)
        return (mx_status_t) r;
    *out = (mx_handle_t) r;
    return MX_OK;
}

#endif
