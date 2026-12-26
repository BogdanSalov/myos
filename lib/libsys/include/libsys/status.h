#ifndef LIBSYS_STATUS_H
#define LIBSYS_STATUS_H

#include <libsys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Every libsys call returns an mx_status_t: MX_OK (0) or one of MX_ERR_*,
 * which are negative Linux errno values, so -status is an errno where a
 * POSIX error is wanted (errno = -st; strerror(-st)). libsys itself never
 * touches errno: its calls are safe in signal handlers and threads.
 * Calls that pass on errors of the file system (spawn: the program's path)
 * can return other negative errno values too.
 */
#define MX_OK                    0
#define MX_ERR_NOT_PERMITTED    (-1)    // EPERM: not allowed (killing init)
#define MX_ERR_NOT_FOUND        (-2)    // ENOENT: no such file (spawn)
#define MX_ERR_INTERRUPTED      (-4)    // EINTR: a signal handler ran during the wait
#define MX_ERR_IO               (-5)    // EIO: a malformed or failed reply (service protocols)
#define MX_ERR_BAD_HANDLE       (-9)    // EBADF: not a handle of this process (closed, moved)
#define MX_ERR_SHOULD_WAIT      (-11)   // EAGAIN: nothing to read yet / the queue is full
#define MX_ERR_NO_MEMORY        (-12)   // ENOMEM
#define MX_ERR_ACCESS_DENIED    (-13)   // EACCES: the handle lacks a right
#define MX_ERR_BAD_ADDRESS      (-14)   // EFAULT: a pointer outside the program's memory
#define MX_ERR_BUSY             (-16)   // EBUSY: the device has a driver, the interrupt is taken
#define MX_ERR_ALREADY_EXISTS   (-17)   // EEXIST
#define MX_ERR_NO_DEVICE        (-19)   // ENODEV: the device was closed
#define MX_ERR_INVALID_ARGS     (-22)   // EINVAL: also a handle of the wrong type
#define MX_ERR_NO_RESOURCES     (-24)   // EMFILE: the handle table (or a wait set) is full
#define MX_ERR_OUT_OF_RANGE     (-27)   // EFBIG: past the end of a VMO, size over the limit
#define MX_ERR_PEER_CLOSED      (-32)   // EPIPE: the other end of the channel is gone
#define MX_ERR_NOT_SUPPORTED    (-38)   // ENOSYS: the kernel doesn't have this call
#define MX_ERR_LOOP             (-40)   // ELOOP: a port would watch itself
#define MX_ERR_BAD_STATE        (-77)   // EBADFD: not started yet, started already, or ended
#define MX_ERR_BUFFER_TOO_SMALL (-90)   // EMSGSIZE: the message stays queued, sizes returned
#define MX_ERR_TIMED_OUT        (-110)  // ETIMEDOUT
#define MX_ERR_CANCELED         (-125)  // ECANCELED: another thread closed a handle being waited on

// The name of a status ("MX_ERR_BAD_HANDLE"), "MX_ERR_UNKNOWN" for others
const char *mx_status_str(mx_status_t st);
int mx_status_to_errno(mx_status_t st); // positive errno, or 0 for MX_OK

#ifdef __cplusplus
}
#endif

#endif
