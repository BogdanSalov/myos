#ifndef FS_EPOLL_H
#define FS_EPOLL_H

#include <types.h>

/*
 * The Linux descriptors that are kernel objects underneath: epoll over a port
 * (kernel/fs/epoll.c), eventfd over a counter, timerfd over a timer (kernel/fs/eventfd.c)
 */
uint64_t sys_epoll_create(uint64_t size);
uint64_t sys_epoll_create1(uint64_t flags);
uint64_t sys_epoll_ctl(uint64_t epfd, uint64_t op, uint64_t fd, uint64_t event);
uint64_t sys_epoll_wait(uint64_t epfd, uint64_t events, uint64_t max, uint64_t timeout_ms);
// For epoll_pwait and epoll_pwait2 (syscall.c, which knows signal masks): timeout_ns < 0: no limit
int64_t epoll_wait_ns(uint64_t epfd, uint64_t events, uint64_t max, int64_t timeout_ns);

uint64_t sys_eventfd(uint64_t value);
uint64_t sys_eventfd2(uint64_t value, uint64_t flags);
uint64_t sys_timerfd_create(uint64_t clock, uint64_t flags);
uint64_t sys_timerfd_settime(uint64_t fd, uint64_t flags, uint64_t new, uint64_t old);
uint64_t sys_timerfd_gettime(uint64_t fd, uint64_t value);

#endif
