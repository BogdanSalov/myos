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

// object_query with MX_INFO_SUBJECT about the caller's own subject: numbers and
// mx_subject_info_t of kernel/include/shared/object_info.h (checked by
// lib/libsys/abi-check.c)
#define SYS_object_query 1120
#define INFO_SUBJECT 0x400021

struct subject_info {
	uint64_t koid, parent_koid, badge;
	uint32_t privs, num_rules;
	char name[32];
};

static inline uint64_t subject_ids(void)
{
	struct subject_info i;
	return __syscall(SYS_object_query, 0, INFO_SUBJECT, &i, sizeof i, 0) ? (uint64_t)-1 : i.badge;
}

#define subject_uid() ((uid_t)subject_ids())
#define subject_gid() ((gid_t)(subject_ids() >> 32))

#endif
