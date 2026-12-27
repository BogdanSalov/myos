#ifndef VFS_SYSCALLS_H
#define VFS_SYSCALLS_H

#include <types.h>

/*
 * File system calls (kernel/fs/vfs_syscalls.c), Linux x86_64 numbers and semantics.
 * Registered in the table of kernel/arch/x86_64/syscall.c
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
uint64_t sys_memfd_create(uint64_t name, uint64_t flags);                           // 319
uint64_t sys_mkdirat(uint64_t dirfd, uint64_t path, uint64_t mode);                 // 258
uint64_t sys_newfstatat(uint64_t dirfd, uint64_t path, uint64_t ust, uint64_t flags);   // 262
uint64_t sys_unlinkat(uint64_t dirfd, uint64_t path, uint64_t flags);               // 263
uint64_t sys_renameat(uint64_t odirfd, uint64_t oldpath, uint64_t ndirfd, uint64_t newpath);  // 264
uint64_t sys_faccessat(uint64_t dirfd, uint64_t path, uint64_t mode, uint64_t flags);   // 269
uint64_t sys_renameat2(uint64_t odirfd, uint64_t oldpath, uint64_t ndirfd, uint64_t newpath,
                       uint64_t flags);                                             // 316
uint64_t sys_pread64(uint64_t fd, uint64_t buf, uint64_t n, uint64_t off);          // 17
uint64_t sys_pwrite64(uint64_t fd, uint64_t buf, uint64_t n, uint64_t off);         // 18
uint64_t sys_sendfile(uint64_t out_fd, uint64_t in_fd, uint64_t uoff, uint64_t n);   // 40
uint64_t sys_read(uint64_t fd, uint64_t buf, uint64_t n);                           // 0
uint64_t sys_write(uint64_t fd, uint64_t buf, uint64_t n);                          // 1
uint64_t sys_readv(uint64_t fd, uint64_t iov, uint64_t cnt);                        // 19
uint64_t sys_writev(uint64_t fd, uint64_t iov, uint64_t cnt);                       // 20
uint64_t sys_preadv(uint64_t fd, uint64_t iov, uint64_t cnt, uint64_t off);         // 295
uint64_t sys_pwritev(uint64_t fd, uint64_t iov, uint64_t cnt, uint64_t off);        // 296
uint64_t sys_preadv2(uint64_t fd, uint64_t iov, uint64_t cnt, uint64_t off, uint64_t hi, uint64_t flags);   // 327
uint64_t sys_pwritev2(uint64_t fd, uint64_t iov, uint64_t cnt, uint64_t off, uint64_t hi, uint64_t flags);  // 328
uint64_t sys_sync(void);                                                            // 162
uint64_t sys_link(uint64_t oldpath, uint64_t newpath);                              // 86
uint64_t sys_linkat(uint64_t odirfd, uint64_t oldpath, uint64_t ndirfd, uint64_t newpath, uint64_t flags);  // 265
uint64_t sys_symlink(uint64_t target, uint64_t path);                               // 88
uint64_t sys_symlinkat(uint64_t target, uint64_t dirfd, uint64_t path);             // 266
uint64_t sys_readlink(uint64_t path, uint64_t buf, uint64_t size);                  // 89
uint64_t sys_readlinkat(uint64_t dirfd, uint64_t path, uint64_t buf, uint64_t size);    // 267
uint64_t sys_chmod(uint64_t path, uint64_t mode);                                   // 90
uint64_t sys_fchmod(uint64_t fd, uint64_t mode);                                    // 91
uint64_t sys_fchmodat(uint64_t dirfd, uint64_t path, uint64_t mode);                // 268
uint64_t sys_utimensat(uint64_t dirfd, uint64_t path, uint64_t times, uint64_t flags);  // 280
uint64_t sys_chown(uint64_t path, uint64_t uid, uint64_t gid);                      // 92, 94
uint64_t sys_fchown(uint64_t fd, uint64_t uid, uint64_t gid);                       // 93
uint64_t sys_fchownat(uint64_t dirfd, uint64_t path, uint64_t uid, uint64_t gid, uint64_t flags);  // 260

#endif
