#ifndef LIB_HANDLE_H
#define LIB_HANDLE_H

#include <types.h>

/*
 * Handles: capabilities to kernel objects (events, and later timers, channels,
 * memory objects, processes), a system beside the POSIX file descriptors.
 * Shared by the kernel (proc/handle.c, include/proc/kobject.h) and the C
 * library (lib/handle.c).
 *
 * A handle is a positive int, always odd and >= 2049, so it is never mistaken
 * for a file descriptor; H_INVALID (0) is "no handle". It names one entry of
 * the process's handle table: the object and the rights this handle has. A
 * closed handle's value is not reused for a long time (a generation count), so
 * a stale handle gives EBADF instead of reaching another object.
 *
 * Handles are per process: fork gives the child an empty table, exec closes
 * them all (they move between processes only explicitly: channels, spawn).
 * Ending the process closes them.
 */

#define H_INVALID           0

// Rights of a handle: a duplicate can only have fewer
#define H_RIGHT_READ        (1u << 0)   // read data / state (channel read, VMO read)
#define H_RIGHT_WRITE       (1u << 1)   // write data (channel write, VMO write)
#define H_RIGHT_MAP         (1u << 2)   // mmap (VMO)
#define H_RIGHT_DUPLICATE   (1u << 3)   // h_duplicate
#define H_RIGHT_TRANSFER    (1u << 4)   // send to another process (channel write)
#define H_RIGHT_WAIT        (1u << 5)   // h_wait_one / h_wait_many
#define H_RIGHT_SIGNAL      (1u << 6)   // h_signal
#define H_RIGHTS_ALL        0x7Fu
#define H_RIGHT_SAME_RIGHTS (1u << 31)  // h_duplicate / h_replace: keep the rights

/*
 * Signals: a 32-bit state word of every object, waited on with h_wait_*.
 * Bits 0-4 have the same meaning for every type that has them, 5-23 are per
 * type, 24-31 are free for programs (h_signal on any object with SIGNAL)
 */
#define H_SIGNAL_READABLE       (1u << 0)
#define H_SIGNAL_WRITABLE       (1u << 1)
#define H_SIGNAL_PEER_CLOSED    (1u << 2)   // the other end is gone (hangup)
#define H_SIGNAL_ERROR          (1u << 3)
#define H_SIGNAL_SIGNALED       (1u << 4)   // event set, timer fired, process ended
#define H_SIGNAL_USER0          (1u << 24)
#define H_SIGNAL_USER(n)        (H_SIGNAL_USER0 << (n))     // n 0-7
#define H_SIGNAL_USER_ALL       0xFF000000u

// Object types (h_info)
#define H_TYPE_NONE         0
#define H_TYPE_EVENT        1
#define H_TYPE_TIMER        2
#define H_TYPE_CHANNEL      3
#define H_TYPE_VMO          4
#define H_TYPE_FD           5   // a file descriptor's file (fd <-> handle bridge)
#define H_TYPE_PROCESS      6
#define H_TYPE_THREAD       7

// Default rights of a new event
#define H_RIGHTS_EVENT      (H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | H_RIGHT_WAIT | H_RIGHT_SIGNAL)
// Rights of h_from_fd(fd, H_RIGHT_SAME_RIGHTS): these, plus READ / WRITE as
// the file was opened
#define H_RIGHTS_FD         (H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER | H_RIGHT_WAIT)

// h_wait_many: one entry per handle. pending gets the object's signals on return
typedef struct h_wait_item {
    int32_t handle;
    uint32_t waitfor;           // satisfied when (signals & waitfor) != 0
    uint32_t pending;           // out
    uint32_t reserved;
} h_wait_item_t;

#define H_WAIT_MANY_MAX     64

// h_info
typedef struct h_info {
    uint32_t type;              // H_TYPE_*
    uint32_t rights;
    uint64_t koid;              // the object's id: the same for every handle to it
    uint32_t signals;           // now
    uint32_t handles;           // handles to the object, in every process
} h_info_t;

#define H_TIMEOUT_INFINITE  (-1LL)

#ifndef __MYOS_KERNEL__
/*
 * The calls (lib/handle.c): -1 and errno on error, like the POSIX ones.
 * Timeouts are relative, in nanoseconds: < 0 forever (H_TIMEOUT_INFINITE),
 * 0 only checks. Waits end with ETIMEDOUT or EINTR (a signal handler ran).
 */
int h_close(int h);
int h_duplicate(int h, uint32_t rights);    // a new handle (rights subset, or H_RIGHT_SAME_RIGHTS)
int h_replace(int h, uint32_t rights);      // the same, h is closed (needs no DUPLICATE right)
int h_wait_one(int h, uint32_t signals, int64_t timeout_ns, uint32_t *observed);
int h_wait_many(h_wait_item_t *items, int count, int64_t timeout_ns);   // satisfied items
int h_signal(int h, uint32_t clear, uint32_t set);
int h_info(int h, h_info_t *info);
int h_event_create(uint32_t flags);         // flags 0
/*
 * The fd <-> handle bridge. h_from_fd: a handle (H_TYPE_FD) to the open file
 * of fd; the fd stays open and both share the file (offset, flags), like dup.
 * rights: a subset of H_RIGHTS_FD + READ/WRITE as the file was opened, or
 * H_RIGHT_SAME_RIGHTS for all of them. Its signals follow poll: READABLE
 * (POLLIN), WRITABLE (POLLOUT), PEER_CLOSED (POLLHUP), ERROR (POLLERR), so
 * h_wait_many waits on pipes, terminals and sockets beside other handles.
 * fd_from_h: a new fd for the file of an H_TYPE_FD handle (flags: O_CLOEXEC);
 * the handle stays. Needs DUPLICATE and READ/WRITE for each access the file
 * was opened with (EACCES); another type EINVAL.
 */
int h_from_fd(int fd, uint32_t rights);
int fd_from_h(int h, int flags);
#endif

#endif
