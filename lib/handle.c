/*
 * Handles: the system calls of include/lib/handle.h (-1 and errno on error)
 */

#include <lib/handle.h>
#include <lib/system_calls.h>

int h_close(int h) {
    return (int) syscall(SYS_H_CLOSE, h, 0, 0, 0, 0);
}

int h_duplicate(int h, uint32_t rights) {
    return (int) syscall(SYS_H_DUPLICATE, h, rights, 0, 0, 0);
}

int h_replace(int h, uint32_t rights) {
    return (int) syscall(SYS_H_REPLACE, h, rights, 0, 0, 0);
}

int h_wait_one(int h, uint32_t signals, int64_t timeout_ns, uint32_t *observed) {
    return (int) syscall(SYS_H_WAIT_ONE, h, signals, (long) timeout_ns, (long) observed, 0);
}

int h_wait_many(h_wait_item_t *items, int count, int64_t timeout_ns) {
    return (int) syscall(SYS_H_WAIT_MANY, (long) items, count, (long) timeout_ns, 0, 0);
}

int h_signal(int h, uint32_t clear, uint32_t set) {
    return (int) syscall(SYS_H_SIGNAL, h, clear, set, 0, 0);
}

int h_info(int h, h_info_t *info) {
    return (int) syscall(SYS_H_INFO, h, (long) info, 0, 0, 0);
}

int h_event_create(uint32_t flags) {
    return (int) syscall(SYS_EVENT_CREATE, flags, 0, 0, 0, 0);
}

int h_from_fd(int fd, uint32_t rights) {
    return (int) syscall(SYS_H_FROM_FD, fd, rights, 0, 0, 0);
}

int fd_from_h(int h, int flags) {
    return (int) syscall(SYS_FD_FROM_H, h, flags, 0, 0, 0);
}
