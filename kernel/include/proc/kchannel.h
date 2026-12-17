#ifndef PROC_KCHANNEL_H
#define PROC_KCHANNEL_H

#include <types.h>

struct proc;

/*
 * Channels with one end in the kernel (kernel/proc/channel.c): how a kernel driver
 * talks to a program with the same messages a program would send. The
 * kernel's end has no handle but counts as one until kchan_close, so the
 * program's end sees PEER_CLOSED only then.
 *
 * What the program writes to its end goes to ops->recv (in the writer's
 * system call, no locks held; its return value is the write's result:
 * 0 or -errno). Messages with handles are refused (EINVAL) before recv.
 * ops->peer_closed runs when the program's end loses its last handle
 * (thread context, no spinlocks): the driver then calls kchan_close
 * when it suits it (not from inside the callback).
 */

typedef struct chan_end kchan_t;

typedef struct kchan_ops {
    int (*recv)(kchan_t *k, void *ctx, const void *bytes, uint32_t n);     // optional: else EACCES
    void (*peer_closed)(kchan_t *k, void *ctx);                             // optional
} kchan_ops_t;

/*
 * A new channel: the program's end becomes a handle of p with rights (the
 * return value, or -errno), the kernel's end goes to *out
 */
int kchan_create(struct proc *p, uint32_t rights, const kchan_ops_t *ops, void *ctx, kchan_t **out);
// A message (no handles) to the program's end: 0, -EAGAIN (its queue is
// full), -EPIPE (it is gone), -ENOMEM, -EMSGSIZE. Thread context
int kchan_write(kchan_t *k, const void *bytes, uint32_t n);
// The program's end has no handle left
int kchan_peer_closed(kchan_t *k);
// The kernel lets go of its end (the program's end gets PEER_CLOSED)
void kchan_close(kchan_t *k);

#endif
