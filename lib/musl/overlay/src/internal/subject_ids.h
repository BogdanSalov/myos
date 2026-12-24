#ifndef SUBJECT_IDS_H
#define SUBJECT_IDS_H

/*
 * User and group ids on MyOS. The kernel has none: a process runs in a subject
 * (kernel/proc/subject.c) whose badge, a number the kernel gives no meaning,
 * holds them: uid in the low 32 bits, gid in the high ones (authd puts them
 * there; the system's subject has 0, root). A process can't change its
 * subject, so real, effective and saved ids are always the same.
 */

#include <stdint.h>
#include "syscall.h"

#define SYS_subject_info 1072

// h_subject_info_t of kernel/include/shared/handle.h
struct subject_info {
	uint64_t koid, parent_koid, badge;
	uint32_t privs, nrules;
	char name[32];
};

static inline uint64_t subject_ids(void)
{
	struct subject_info i;
	return __syscall(SYS_subject_info, 0, &i) ? (uint64_t)-1 : i.badge;
}

#define subject_uid() ((uid_t)subject_ids())
#define subject_gid() ((gid_t)(subject_ids() >> 32))

#endif
