#ifndef SYS_STAT_H
#define SYS_STAT_H

#include "types.h"
#include "../time.h"

/*
 * File status (shared with the kernel: kernel/fs/vfs_syscalls.c). struct stat has the
 * layout of Linux x86_64 (144 bytes).
 *
 * There are no users and no permissions: st_uid and st_gid are 0, st_mode gives
 * the type and fixed permission bits (FAT files rwxr-xr-x, tmpfs rw-r--r--,
 * /proc r--r--r--, no w bits on a read-only mount). There are no symbolic links:
 * lstat is stat. Times: st_mtim from the filesystem (FAT, tmpfs), the same in
 * st_atim and st_ctim; files without a date (/proc, /dev) show the current time
 */
struct stat {
    dev_t st_dev;           // the filesystem (one number per mount)
    ino_t st_ino;           // the file inside it
    nlink_t st_nlink;
    mode_t st_mode;         // S_IF* type | permission bits
    uid_t st_uid;
    gid_t st_gid;
    unsigned int __pad0;
    dev_t st_rdev;
    off_t st_size;          // bytes (0 for directories)
    blksize_t st_blksize;
    blkcnt_t st_blocks;     // 512-byte blocks
    struct timespec st_atim;
    struct timespec st_mtim;
    struct timespec st_ctim;
    long __unused[3];
};

#define st_atime st_atim.tv_sec
#define st_mtime st_mtim.tv_sec
#define st_ctime st_ctim.tv_sec

#define S_IFMT      0170000
#define S_IFSOCK    0140000
#define S_IFLNK     0120000
#define S_IFREG     0100000
#define S_IFBLK     0060000
#define S_IFDIR     0040000
#define S_IFCHR     0020000
#define S_IFIFO     0010000

#define S_ISSOCK(m) (((m) & S_IFMT) == S_IFSOCK)
#define S_ISLNK(m)  (((m) & S_IFMT) == S_IFLNK)
#define S_ISREG(m)  (((m) & S_IFMT) == S_IFREG)
#define S_ISBLK(m)  (((m) & S_IFMT) == S_IFBLK)
#define S_ISDIR(m)  (((m) & S_IFMT) == S_IFDIR)
#define S_ISCHR(m)  (((m) & S_IFMT) == S_IFCHR)
#define S_ISFIFO(m) (((m) & S_IFMT) == S_IFIFO)

#define S_ISUID     04000
#define S_ISGID     02000
#define S_ISVTX     01000
#define S_IRWXU     0700
#define S_IRUSR     0400
#define S_IWUSR     0200
#define S_IXUSR     0100
#define S_IRWXG     0070
#define S_IRGRP     0040
#define S_IWGRP     0020
#define S_IXGRP     0010
#define S_IRWXO     0007
#define S_IROTH     0004
#define S_IWOTH     0002
#define S_IXOTH     0001

#ifndef __MYOS_KERNEL__
int stat(const char *path, struct stat *st);
int lstat(const char *path, struct stat *st);       // = stat (no symbolic links)
int fstat(int fd, struct stat *st);
int fstatat(int dirfd, const char *path, struct stat *st, int flags);  // AT_EMPTY_PATH: fd itself
int mkdir(const char *path, mode_t mode);           // mode is accepted, not kept
int mkdirat(int dirfd, const char *path, mode_t mode);
mode_t umask(mode_t mask);                          // remembered, not applied
#endif

#endif
