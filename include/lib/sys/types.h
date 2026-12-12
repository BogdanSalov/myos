#ifndef SYS_TYPES_H
#define SYS_TYPES_H

#include "../../types.h"

/*
 * POSIX types with the sizes of Linux x86_64 (shared with the kernel: struct
 * stat, getdents64)
 */
typedef unsigned long dev_t;
typedef unsigned long ino_t;
typedef unsigned int mode_t;
typedef unsigned long nlink_t;
typedef unsigned int uid_t;
typedef unsigned int gid_t;
typedef long off_t;
typedef long blksize_t;
typedef long blkcnt_t;

#endif
