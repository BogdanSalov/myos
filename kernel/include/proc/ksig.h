#ifndef PROC_KSIG_H
#define PROC_KSIG_H

#include <types.h>

/*
 * Signal sets inside the kernel: the Linux layout (bit sig - 1), signals
 * 1..64 like Linux (_NSIG 65): the C libraries (musl's SIGCANCEL 33 and
 * SIGSYNCCALL 34, SIGRTMIN..SIGRTMAX) use the high ones. The sets user
 * programs pass (rt_sigprocmask, rt_sigaction, ucontext) have the same layout
 */
#define KSIG_NSIG       65
#define ksig(sig)       (1ULL << ((sig) - 1))

#endif
