/*
 * Memory mappings and device control (kernel/include/shared/sys/mman.h, unistd.h)
 */

#include <sys/mman.h>
#include <unistd.h>
#include <system_calls.h>
#include <errno.h>

void *mmap(void *addr, size_t len, int prot, int flags, int fd, long offset) {
    long r = syscall6(SYS_MMAP, (long) addr, (long) len, prot, flags, fd, offset);
    return (r == -1) ? MAP_FAILED : (void *) r;
}

int munmap(void *addr, size_t len) {
    return (int) syscall(SYS_MUNMAP, (long) addr, (long) len, 0, 0, 0);
}

int mprotect(void *addr, size_t len, int prot) {
    return (int) syscall(SYS_MPROTECT, (long) addr, (long) len, prot, 0, 0);
}

int msync(void *addr, size_t len, int flags) {
    return (int) syscall(SYS_MSYNC, (long) addr, (long) len, flags, 0, 0);
}

int ioctl(int fd, unsigned long request, void *arg) {
    return (int) syscall(SYS_IOCTL, fd, (long) request, (long) arg, 0, 0);
}
