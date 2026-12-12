#ifndef FCNTL_H
#define FCNTL_H

/*
 * Descriptor flags (shared with the kernel; the values of Linux)
 *
 *   fcntl(fd, F_SETFL, O_NONBLOCK)    reads and writes that would wait fail with EAGAIN
 *                                     (pipes, sockets, /dev/input, accept)
 *   fcntl(fd, F_SETFD, FD_CLOEXEC)    exec closes the descriptor (not inherited by
 *                                     the new program)
 * O_NONBLOCK belongs to the open file (shared by dup and fork), FD_CLOEXEC to the
 * descriptor.
 *
 * open(path, flags[, mode]) / openat(dirfd, path, flags[, mode]): one of O_RDONLY,
 * O_WRONLY, O_RDWR, plus
 *   O_CREAT      create the file if it is missing (mode is accepted, not kept)
 *   O_EXCL       with O_CREAT: EEXIST if it exists
 *   O_TRUNC      empty a file opened for writing
 *   O_APPEND     every write goes at the end
 *   O_NONBLOCK   as fcntl F_SETFL
 *   O_CLOEXEC    as fcntl F_SETFD FD_CLOEXEC
 *   O_DIRECTORY  ENOTDIR unless it is a directory (directories open read only:
 *                getdents64, fstat, fchdir, the dirfd of the *at calls)
 *   O_NOCTTY     a terminal doesn't become the controlling one
 *   O_NOFOLLOW   accepted (there are no symbolic links)
 * Relative paths of the *at calls start at dirfd (AT_FDCWD: the current directory).
 */

#define F_DUPFD         0       // the lowest free descriptor >= arg
#define F_DUPFD_CLOEXEC 1030
#define F_GETFD         1
#define F_SETFD         2
#define F_GETFL         3
#define F_SETFL         4
#define FD_CLOEXEC      1

#define O_RDONLY        0
#define O_WRONLY        1
#define O_RDWR          2
#define O_ACCMODE       3
#define O_CREAT         0100
#define O_EXCL          0200
#define O_TRUNC         01000
#define O_APPEND        02000
#define O_NONBLOCK      04000
#define O_NOCTTY        0400
#define O_DSYNC         010000
#define O_DIRECTORY     0200000
#define O_NOFOLLOW      0400000
#define O_CLOEXEC       02000000
#define O_SYNC          04010000
#define O_PATH          010000000
#define O_TMPFILE       020200000

// The *at calls
#define AT_FDCWD            (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR        0x200       // unlinkat: like rmdir
#define AT_SYMLINK_FOLLOW   0x400
#define AT_EACCESS          0x200       // faccessat
#define AT_EMPTY_PATH       0x1000      // fstatat: path "" is dirfd itself

// renameat2
#define RENAME_NOREPLACE    1           // EEXIST if the new name exists

// access / faccessat
#define F_OK    0
#define X_OK    1
#define W_OK    2
#define R_OK    4

#ifndef __MYOS_KERNEL__
int fcntl(int fd, int cmd, ...);
int open(const char *path, int flags, ...);                 // ... = mode_t mode (O_CREAT)
int openat(int dirfd, const char *path, int flags, ...);
int creat(const char *path, unsigned int mode);             // O_WRONLY | O_CREAT | O_TRUNC
#endif

#endif
