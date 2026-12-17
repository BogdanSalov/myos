#ifndef FS_POLL_H
#define FS_POLL_H

#include <types.h>

/*
 * poll: one global event counter. Whoever changes what a file_ops.poll hook
 * returns (data arrived, room freed, an end closed) calls poll_notify(). A
 * poller reads poll_seq_now() before it checks its files and, if none is
 * ready, sleeps in poll_wait() only while the counter still has that value,
 * so an event between the check and the sleep is never lost.
 */
void poll_notify(void);             // any context, interrupt handlers too
uint64_t poll_seq_now(void);
// 0 woken (or the counter moved), 1 timeout, < 0 killed. timeout_ns 0: no timeout
int poll_wait(uint64_t seq0, uint64_t timeout_ns);

#endif
