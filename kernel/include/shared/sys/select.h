#ifndef SYS_SELECT_H
#define SYS_SELECT_H

/*
 * select() (Linux 23, pselect6 270; shared by the kernel and the C library):
 * the Linux fd_set of 1024 bits. The kernel turns it into poll entries
 */
#include "../time.h"

#define FD_SETSIZE  1024

typedef struct {
    unsigned long fds_bits[FD_SETSIZE / (8 * sizeof(unsigned long))];
} fd_set;

#define __FD_WORD(fd)   ((fd) / (8 * sizeof(unsigned long)))
#define __FD_BIT(fd)    (1UL << ((fd) % (8 * sizeof(unsigned long))))
#define FD_ZERO(s)      do { for(unsigned __i = 0; __i < FD_SETSIZE / (8 * sizeof(unsigned long)); __i++) \
                                 (s)->fds_bits[__i] = 0; } while(0)
#define FD_SET(fd, s)   ((s)->fds_bits[__FD_WORD(fd)] |= __FD_BIT(fd))
#define FD_CLR(fd, s)   ((s)->fds_bits[__FD_WORD(fd)] &= ~__FD_BIT(fd))
#define FD_ISSET(fd, s) (((s)->fds_bits[__FD_WORD(fd)] & __FD_BIT(fd)) != 0)

#ifndef __MYOS_KERNEL__
int select(int nfds, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *timeout);
#endif

#endif
