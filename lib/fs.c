/*
 * Files and directories with the POSIX interface (the Linux system calls of
 * fs/vfs_syscalls.c): open/openat/creat, stat/fstat/lstat/fstatat, mkdir,
 * unlink/rmdir/rename/remove, access, truncate, fsync, lseek, and the
 * directory streams of dirent.h over getdents64.
 */

#include <lib/fcntl.h>
#include <lib/unistd.h>
#include <lib/stdio.h>
#include <lib/stdlib.h>
#include <lib/string.h>
#include <lib/errno.h>
#include <lib/dirent.h>
#include <lib/sys/stat.h>
#include <lib/system_calls.h>

/* ------------------------------------------------------------------------- */
/* open                                                                      */
/* ------------------------------------------------------------------------- */

// The mode argument is there only with O_CREAT (or O_TMPFILE)
#define OPEN_MODE(flags, last, mode)                    \
    do {                                                \
        if((flags) & (O_CREAT | O_TMPFILE)) {           \
            va_list ap;                                 \
            va_start(ap, last);                         \
            mode = va_arg(ap, unsigned int);            \
            va_end(ap);                                 \
        }                                               \
    } while(0)

int open(const char *path, int flags, ...) {
    unsigned int mode = 0;
    OPEN_MODE(flags, flags, mode);
    return (int) syscall(SYS_OPEN, (long) path, flags, mode, 0, 0);
}

int openat(int dirfd, const char *path, int flags, ...) {
    unsigned int mode = 0;
    OPEN_MODE(flags, flags, mode);
    return (int) syscall(SYS_OPENAT, dirfd, (long) path, flags, mode, 0);
}

int creat(const char *path, unsigned int mode) {
    return (int) syscall(SYS_CREAT, (long) path, mode, 0, 0, 0);
}

long lseek(int fd, long offset, int whence) {
    return syscall(SYS_LSEEK, fd, offset, whence, 0, 0);
}

int fsync(int fd) {
    return (int) syscall(SYS_FSYNC, fd, 0, 0, 0, 0);
}

int fdatasync(int fd) {
    return (int) syscall(SYS_FDATASYNC, fd, 0, 0, 0, 0);
}

int truncate(const char *path, long length) {
    return (int) syscall(SYS_TRUNCATE, (long) path, length, 0, 0, 0);
}

/* ------------------------------------------------------------------------- */
/* stat                                                                      */
/* ------------------------------------------------------------------------- */

int stat(const char *path, struct stat *st) {
    return (int) syscall(SYS_STAT, (long) path, (long) st, 0, 0, 0);
}

int lstat(const char *path, struct stat *st) {
    return (int) syscall(SYS_LSTAT, (long) path, (long) st, 0, 0, 0);
}

int fstat(int fd, struct stat *st) {
    return (int) syscall(SYS_FSTAT, fd, (long) st, 0, 0, 0);
}

int fstatat(int dirfd, const char *path, struct stat *st, int flags) {
    return (int) syscall(SYS_NEWFSTATAT, dirfd, (long) path, (long) st, flags, 0);
}

int access(const char *path, int mode) {
    return (int) syscall(SYS_ACCESS, (long) path, mode, 0, 0, 0);
}

int faccessat(int dirfd, const char *path, int mode, int flags) {
    return (int) syscall(SYS_FACCESSAT, dirfd, (long) path, mode, flags, 0);
}

static mode_t cur_umask = 022;

// There are no permissions: the mask is only remembered
mode_t umask(mode_t mask) {
    mode_t old = cur_umask;
    cur_umask = mask & 0777;
    return old;
}

/* ------------------------------------------------------------------------- */
/* Names                                                                     */
/* ------------------------------------------------------------------------- */

int mkdir(const char *path, mode_t mode) {
    return (int) syscall(SYS_MKDIR, (long) path, mode, 0, 0, 0);
}

int mkdirat(int dirfd, const char *path, mode_t mode) {
    return (int) syscall(SYS_MKDIRAT, dirfd, (long) path, mode, 0, 0);
}

int unlink(const char *path) {
    return (int) syscall(SYS_UNLINK, (long) path, 0, 0, 0, 0);
}

int unlinkat(int dirfd, const char *path, int flags) {
    return (int) syscall(SYS_UNLINKAT, dirfd, (long) path, flags, 0, 0);
}

int rmdir(const char *path) {
    return (int) syscall(SYS_RMDIR, (long) path, 0, 0, 0, 0);
}

int rename(const char *oldpath, const char *newpath) {
    return (int) syscall(SYS_RENAME, (long) oldpath, (long) newpath, 0, 0, 0);
}

int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath) {
    return (int) syscall(SYS_RENAMEAT, olddirfd, (long) oldpath, newdirfd, (long) newpath, 0);
}

int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags) {
    return (int) syscall(SYS_RENAMEAT2, olddirfd, (long) oldpath, newdirfd, (long) newpath, flags);
}

// C: a file (unlink) or an empty directory (rmdir)
int remove(const char *path) {
    int saved = errno;
    if(unlink(path) == 0)
        return 0;
    if(errno != EISDIR)
        return -1;
    errno = saved;
    return rmdir(path);
}

int fchdir(int fd) {
    return (int) syscall(SYS_FCHDIR, fd, 0, 0, 0, 0);
}

/* ------------------------------------------------------------------------- */
/* Directory streams                                                         */
/* ------------------------------------------------------------------------- */

#define DIR_BUF 2048

struct __dir {
    int fd;
    int pos, len;           // unread records: buf[pos .. len)
    long next;              // position (d_off) after the last record returned
    struct dirent ent;
    char buf[DIR_BUF];
} __attribute__((aligned(8)));

long getdents64(int fd, void *buf, unsigned long size) {
    return syscall(SYS_GETDENTS64, fd, (long) buf, (long) size, 0, 0);
}

DIR *fdopendir(int fd) {
    struct stat st;
    if(fstat(fd, &st) < 0)
        return NULL;
    if(!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return NULL;
    }
    DIR *d = malloc(sizeof(DIR));
    if(d == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    memset(d, 0, sizeof(DIR) - DIR_BUF);
    d->fd = fd;
    d->next = lseek(fd, 0, SEEK_CUR);
    if(d->next < 0)
        d->next = 0;
    return d;
}

DIR *opendir(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if(fd < 0)
        return NULL;
    DIR *d = fdopendir(fd);
    if(d == NULL) {
        int e = errno;
        close(fd);
        errno = e;
    }
    return d;
}

struct dirent *readdir(DIR *d) {
    if(d == NULL) {
        errno = EBADF;
        return NULL;
    }
    if(d->pos >= d->len) {
        long n = getdents64(d->fd, d->buf, DIR_BUF);
        if(n <= 0)
            return NULL;        // the end (errno untouched), or an error
        d->pos = 0;
        d->len = (int) n;
    }
    struct linux_dirent64 *r = (struct linux_dirent64 *) (d->buf + d->pos);
    d->pos += r->d_reclen;
    d->next = r->d_off;
    d->ent.d_ino = r->d_ino;
    d->ent.d_off = r->d_off;
    d->ent.d_type = r->d_type;
    size_t len = strlen(r->d_name);
    if(len >= sizeof(d->ent.d_name))
        len = sizeof(d->ent.d_name) - 1;
    memcpy(d->ent.d_name, r->d_name, len);
    d->ent.d_name[len] = 0;
    d->ent.d_reclen = sizeof(struct dirent);
    return &d->ent;
}

int closedir(DIR *d) {
    if(d == NULL) {
        errno = EBADF;
        return -1;
    }
    int r = close(d->fd);
    free(d);
    return r;
}

void seekdir(DIR *d, long pos) {
    if(d == NULL)
        return;
    if(lseek(d->fd, pos, SEEK_SET) >= 0) {
        d->pos = d->len = 0;
        d->next = pos;
    }
}

void rewinddir(DIR *d) {
    seekdir(d, 0);
}

long telldir(DIR *d) {
    return d ? d->next : -1;
}

int dirfd(DIR *d) {
    if(d == NULL) {
        errno = EBADF;
        return -1;
    }
    return d->fd;
}
