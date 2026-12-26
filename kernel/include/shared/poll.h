#ifndef POLL_H
#define POLL_H

/*
 * poll: waits until one of several descriptors is ready (shared with the kernel;
 * the values of Linux)
 *
 *   struct pollfd p[2] = { { mouse, POLLIN, 0 }, { client, POLLIN, 0 } };
 *   int n = poll(p, 2, 16);         // at most 16 ms; -1: no limit, 0: just look
 *   if(p[1].revents & POLLHUP) ...  // the client went away
 *
 * POLLIN: a read won't wait (data, an event, a connection to accept, or the end:
 * then also POLLHUP). POLLOUT: a write won't wait. POLLERR: writing fails (nobody
 * reads). POLLNVAL: fd is not open. Files and devices without a wait are always
 * ready. Returns how many entries have revents, 0 after the timeout, -1 (EINTR)
 * on a signal
 */

#define POLLIN          0x001
#define POLLPRI         0x002
#define POLLOUT         0x004
#define POLLERR         0x008
#define POLLHUP         0x010
#define POLLNVAL        0x020
#define POLLRDNORM      0x040
#define POLLWRNORM      0x100
#define POLLRDHUP       0x2000  // the other side sends no more (only reported when asked for)

#define POLL_MAX        64      // entries in one call

struct pollfd {
    int fd;
    short events;
    short revents;
};

typedef unsigned long nfds_t;

#endif
