#ifndef SYS_RESOURCE_H
#define SYS_RESOURCE_H

/*
 * Resource limits (Linux getrlimit 97, setrlimit 160, prlimit64 302; shared by
 * the kernel and the C library). MyOS has fixed limits: they can be read, and
 * set only to what they already are or lower (not enforced below that)
 */
#include "../time.h"

#define RLIMIT_CPU      0
#define RLIMIT_FSIZE    1
#define RLIMIT_DATA     2
#define RLIMIT_STACK    3
#define RLIMIT_CORE     4
#define RLIMIT_RSS      5
#define RLIMIT_NPROC    6
#define RLIMIT_NOFILE   7
#define RLIMIT_MEMLOCK  8
#define RLIMIT_AS       9
#define RLIM_NLIMITS    16

#define RLIM_INFINITY   (~0UL)

typedef unsigned long rlim_t;

struct rlimit {
    rlim_t rlim_cur;
    rlim_t rlim_max;
};

#ifndef __MYOS_KERNEL__
int getrlimit(int resource, struct rlimit *rl);
int setrlimit(int resource, const struct rlimit *rl);
#endif

#endif
