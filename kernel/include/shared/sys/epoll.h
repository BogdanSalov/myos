#ifndef SYS_EPOLL_H
#define SYS_EPOLL_H

#include <types.h>
#include <shared/fcntl.h>
#include <shared/poll.h>

/*
 * epoll, eventfd and timerfd: the kernel's view of the Linux ABI (programs take
 * <sys/epoll.h>, <sys/eventfd.h>, <sys/timerfd.h> of the C library). The
 * events are the poll bits (shared/poll.h) and the flags below
 */
#define EPOLL_CLOEXEC       O_CLOEXEC

#define EPOLL_CTL_ADD       1
#define EPOLL_CTL_DEL       2
#define EPOLL_CTL_MOD       3

#define EPOLLEXCLUSIVE      (1u << 28)
#define EPOLLWAKEUP         (1u << 29)
#define EPOLLONESHOT        (1u << 30)
#define EPOLLET             (1u << 31)

struct epoll_event {
    uint32_t events;
    uint64_t data;
} __attribute__((packed));

#define EFD_SEMAPHORE       1
#define EFD_CLOEXEC         O_CLOEXEC
#define EFD_NONBLOCK        O_NONBLOCK

#define TFD_NONBLOCK        O_NONBLOCK
#define TFD_CLOEXEC         O_CLOEXEC
#define TFD_TIMER_ABSTIME       1
#define TFD_TIMER_CANCEL_ON_SET 2

#endif
