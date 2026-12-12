#ifndef VFS_SYSCALLS_H
#define VFS_SYSCALLS_H

#include <types.h>

/*
 * File system calls (fs/vfs_syscalls.c), Linux x86_64 numbers and semantics.
 * Registered in the table of hal/syscall.c
 */
uint64_t sys_open(uint64_t path, uint64_t flags, uint64_t mode);                    // 2
uint64_t sys_stat(uint64_t path, uint64_t ust);                                     // 4
uint64_t sys_fstat(uint64_t fd, uint64_t ust);                                      // 5
uint64_t sys_lstat(uint64_t path, uint64_t ust);                                    // 6
uint64_t sys_lseek(uint64_t fd, uint64_t off, uint64_t whence);                     // 8
uint64_t sys_access(uint64_t path, uint64_t mode);                                  // 21
uint64_t sys_fsync(uint64_t fd);                                                    // 74, 75
uint64_t sys_truncate(uint64_t path, uint64_t length);                              // 76
uint64_t sys_fchdir(uint64_t fd);                                                   // 81
uint64_t sys_rename(uint64_t oldpath, uint64_t newpath);                            // 82
uint64_t sys_mkdir(uint64_t path, uint64_t mode);                                   // 83
uint64_t sys_rmdir(uint64_t path);                                                  // 84
uint64_t sys_creat(uint64_t path, uint64_t mode);                                   // 85
uint64_t sys_unlink(uint64_t path);                                                 // 87
uint64_t sys_getdents64(uint64_t fd, uint64_t ubuf, uint64_t count);                // 217
uint64_t sys_openat(uint64_t dirfd, uint64_t path, uint64_t flags, uint64_t mode);  // 257
uint64_t sys_mkdirat(uint64_t dirfd, uint64_t path, uint64_t mode);                 // 258
uint64_t sys_newfstatat(uint64_t dirfd, uint64_t path, uint64_t ust, uint64_t flags);   // 262
uint64_t sys_unlinkat(uint64_t dirfd, uint64_t path, uint64_t flags);               // 263
uint64_t sys_renameat(uint64_t odirfd, uint64_t oldpath, uint64_t ndirfd, uint64_t newpath);  // 264
uint64_t sys_faccessat(uint64_t dirfd, uint64_t path, uint64_t mode, uint64_t flags);   // 269
uint64_t sys_renameat2(uint64_t odirfd, uint64_t oldpath, uint64_t ndirfd, uint64_t newpath,
                       uint64_t flags);                                             // 316

#endif
