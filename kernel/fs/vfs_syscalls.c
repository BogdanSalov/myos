/*
 * File system calls with the Linux x86_64 semantics: open/openat with O_* flags,
 * stat/fstat/lstat/newfstatat filling struct stat, getdents64, lseek, mkdir,
 * unlink/rmdir/rename and their *at forms, access, fchdir, truncate, fsync.
 *
 * Paths: relative ones start at the current directory, or at dirfd for the *at
 * calls (an open directory, or AT_FDCWD). Symbolic links are followed by the VFS.
 * No permissions are checked: st_mode is what the filesystem keeps (ext4) or
 * what shared/sys/stat.h tells.
 * The handlers are registered in the table of kernel/arch/x86_64/syscall.c.
 */

#include <fs/vfs_syscalls.h>
#include <fs/vfs.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/fd.h>
#include <proc/subject.h>
#include <proc/signal.h>
#include <mm/pagecache.h>
#include <mm/kheap.h>
#include <mm/uaccess.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/fcntl.h>
#include <shared/dirent.h>
#include <shared/sys/stat.h>
#include <shared/sys/uio.h>
#include <shared/sys/mman.h>

#define E(code) ((uint64_t) (int64_t) -(code))     // error result
#define R(v)    ((uint64_t) (int64_t) (v))          // a result that may be a negative error

static process_t *cur() {
    return get_cur_proc();
}

/**
 * Copies a path of the program into buf (VFS_PATH_LEN bytes). 0 or -errno
 */
static int copy_path(uint64_t upath, char *buf) {
    int64_t len = copy_from_user_string(buf, (const char *) upath, VFS_PATH_LEN);
    return len < 0 ? (int) len : 0;
}

// at_path results
#define AT_EMPTY    1       // path "" with AT_EMPTY_PATH: dirfd itself
#define AT_SLASH    2       // the path ends with '/': it must be a directory

/**
 * Absolute normalized path of (dirfd, upath) into out. allow_empty: "" is
 * allowed (AT_EMPTY_PATH). Returns AT_EMPTY / AT_SLASH bits, or -errno
 */
static int at_path(int dirfd, uint64_t upath, char *out, int allow_empty) {
    char buf[VFS_PATH_LEN];
    int r = copy_path(upath, buf);
    if(r < 0)
        return r;
    if(buf[0] == 0) {
        if(!allow_empty)
            return -ENOENT;
        out[0] = 0;
        return AT_EMPTY;
    }
    int len = strlen(buf);
    int bits = (len > 1 && buf[len - 1] == '/') ? AT_SLASH : 0;
    char base[VFS_PATH_LEN];
    if(buf[0] == '/' || dirfd == AT_FDCWD) {
        strcpy(base, cur()->cwd);
    } else {
        vfile_t *f = fd_get(cur(), dirfd);
        if(f == NULL)
            return -EBADF;
        if(!(f->mode & VFS_DIR) || f->dpath == NULL) {
            fd_put(f);
            return -ENOTDIR;
        }
        strcpy(base, f->dpath);
        fd_put(f);
    }
    if(!vfs_make_path(base, buf, out))
        return -ENAMETOOLONG;
    return bits;
}

/* ------------------------------------------------------------------------- */
/* open                                                                      */
/* ------------------------------------------------------------------------- */

static uint32_t new_mode(uint64_t mode) {
    return (uint32_t) mode & 07777 & ~cur()->umask;
}

/* 257: openat(dirfd, path, flags, mode) -> fd */
uint64_t sys_openat(uint64_t dirfd, uint64_t path, uint64_t flags, uint64_t mode) {
    char abs[VFS_PATH_LEN];
    int fl = (int) flags;
    int r = at_path((int) dirfd, path, abs, 0);
    if(r < 0)
        return R(r);
    if(r & AT_SLASH) {
        if(fl & O_CREAT)
            return E(EISDIR);
        fl |= O_DIRECTORY;
    }
    vfile_t *f = vfs_open_mode(abs, fl, new_mode(mode), &r);
    if(f == NULL)
        return R(r);
    int fd = fd_install(cur(), 0, f, fl & O_CLOEXEC);
    if(fd < 0) {
        vfs_close(f);
        return E(EMFILE);
    }
    return fd;
}

/* 2: open(path, flags, mode) -> fd */
uint64_t sys_open(uint64_t path, uint64_t flags, uint64_t mode) {
    return sys_openat((uint64_t) (int64_t) AT_FDCWD, path, flags, mode);
}

/*
 * 319: memfd_create(name, flags) -> fd. An anonymous file in memory: a tmpfs
 * file in /dev/shm removed at once (FS_UNLINK_OPEN), so it lives as long as a
 * descriptor or a mapping holds it; ftruncate sizes it, MAP_SHARED maps its own
 * pages. name (at most 249 bytes, as in Linux) is only checked. Flags:
 * MFD_CLOEXEC; MFD_ALLOW_SEALING is accepted but no seals are kept
 */
uint64_t sys_memfd_create(uint64_t uname, uint64_t flags) {
    static uint32_t counter;
    if(flags & ~(uint64_t) (MFD_CLOEXEC | MFD_ALLOW_SEALING))
        return E(EINVAL);
    char name[250];
    int64_t len = copy_from_user_string(name, (const char *) uname, sizeof(name));
    if(len < 0)
        return len == -EFAULT ? E(EFAULT) : E(EINVAL);
    char path[64];
    for(int tries = 0; tries < 16; tries++) {
        uint32_t n = __atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED);
        snprintf(path, sizeof(path), "/dev/shm/.memfd-%d-%u", cur()->thread_list->pid, n);
        int r;
        vfile_t *f = vfs_open_kernel(path, O_RDWR | O_CREAT | O_EXCL, &r);
        if(f == NULL) {
            if(r == -EEXIST)
                continue;
            return R(r);
        }
        vfs_remove(path, VFS_RM_FILE | VFS_RM_KERNEL);
        int fd = fd_install(cur(), 0, f, (flags & MFD_CLOEXEC) ? 1 : 0);
        if(fd < 0) {
            vfs_close(f);
            return E(EMFILE);
        }
        return fd;
    }
    return E(EEXIST);
}

/* 85: creat(path, mode) = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode) */
uint64_t sys_creat(uint64_t path, uint64_t mode) {
    return sys_open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
}

/* ------------------------------------------------------------------------- */
/* stat                                                                      */
/* ------------------------------------------------------------------------- */

/**
 * Seconds since 1970 of a FAT date and time (taken as UTC, like the RTC)
 */
static int64_t fat_to_unix(uint32_t date, uint32_t time) {
    int64_t y = 1980 + (date >> 9);
    int64_t m = (date >> 5) & 15;
    int64_t d = date & 31;
    if(m < 1 || m > 12 || d < 1)
        return 0;
    // Days from 1970-01-01 (the civil calendar, March-based years)
    y -= m <= 2;
    int64_t era = y / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    return days * 86400 + (time >> 11) * 3600 + ((time >> 5) & 63) * 60 + (time & 31) * 2;
}

static void fill_stat(vfs_stat_t *vs, struct stat *st) {
    memset(st, 0, sizeof(*st));
    st->st_dev = vs->dev;
    st->st_ino = vs->ino;
    st->st_nlink = vs->nlink ? vs->nlink : (vs->type == FS_DIR) ? 2 : 1;
    st->st_uid = vs->uid;
    st->st_gid = vs->gid;
    st->st_mode = vs->mode;
    st->st_size = (vs->type == FS_DIR) ? 0 : (off_t) vs->size;
    st->st_blksize = 4096;
    // (a file in an ext4 inode uses none: nlink tells that the driver counted)
    st->st_blocks = vs->nlink ? vs->blocks : ((uint64_t) st->st_size + 511) / 512;
    struct timespec t;
    if(vs->mtime || vs->nlink) {    // (nlink: from the driver, also 1970-01-01)
        t.tv_sec = vs->mtime;
        t.tv_nsec = 0;
    } else if(vs->date) {
        t.tv_sec = fat_to_unix(vs->date, vs->time);
        t.tv_nsec = 0;
    } else {
        // No date (/proc, /dev, pipes): now
        uint64_t ns = clock_realtime_ns();
        t.tv_sec = ns / 1000000000ULL;
        t.tv_nsec = ns % 1000000000ULL;
    }
    st->st_atim = st->st_mtim = st->st_ctim = t;
}

static uint64_t put_stat(vfs_stat_t *vs, uint64_t ust) {
    struct stat st;
    fill_stat(vs, &st);
    return R(copy_to_user((void *) ust, &st, sizeof(st)));
}

/* 5: fstat(fd, struct stat *) */
uint64_t sys_fstat(uint64_t fd, uint64_t ust) {
    vfile_t *f = fd_get(cur(), (int) fd);
    if(f == NULL)
        return E(EBADF);
    vfs_stat_t vs;
    int r = vfs_fstat(f, &vs);
    fd_put(f);
    return r < 0 ? R(r) : put_stat(&vs, ust);
}

/* 262: newfstatat(dirfd, path, struct stat *, flags) */
uint64_t sys_newfstatat(uint64_t dirfd, uint64_t path, uint64_t ust, uint64_t flags) {
    if(flags & ~(uint64_t) (AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH | 0x800))   // 0x800: AT_NO_AUTOMOUNT
        return E(EINVAL);
    char abs[VFS_PATH_LEN];
    int r = at_path((int) dirfd, path, abs, (flags & AT_EMPTY_PATH) != 0);
    if(r < 0)
        return R(r);
    if(r & AT_EMPTY) {
        if((int) dirfd == AT_FDCWD)
            strcpy(abs, cur()->cwd);
        else
            return sys_fstat(dirfd, ust);
    }
    vfs_stat_t vs;
    int s = (flags & AT_SYMLINK_NOFOLLOW) && !(r & AT_SLASH) ? vfs_lstat(abs, &vs) : vfs_stat(abs, &vs);
    if(s < 0)
        return R(s);
    if((r & AT_SLASH) && vs.type != FS_DIR)
        return E(ENOTDIR);
    return put_stat(&vs, ust);
}

/* 4: stat(path, struct stat *) */
uint64_t sys_stat(uint64_t path, uint64_t ust) {
    return sys_newfstatat((uint64_t) (int64_t) AT_FDCWD, path, ust, 0);
}

/* 6: lstat(path, struct stat *): of a symbolic link itself */
uint64_t sys_lstat(uint64_t path, uint64_t ust) {
    return sys_newfstatat((uint64_t) (int64_t) AT_FDCWD, path, ust, AT_SYMLINK_NOFOLLOW);
}

/* 269: faccessat(dirfd, path, mode, flags); 21: access(path, mode) */
uint64_t sys_faccessat(uint64_t dirfd, uint64_t path, uint64_t mode, uint64_t flags) {
    if((mode & ~(uint64_t) (R_OK | W_OK | X_OK)) || (flags & ~(uint64_t) (AT_EACCESS | AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)))
        return E(EINVAL);
    char abs[VFS_PATH_LEN];
    int r = at_path((int) dirfd, path, abs, (flags & AT_EMPTY_PATH) != 0);
    if(r < 0)
        return R(r);
    vfs_stat_t vs;
    if(r & AT_EMPTY) {
        if((int) dirfd == AT_FDCWD) {
            r = vfs_stat(cur()->cwd, &vs);
        } else {
            vfile_t *f = fd_get(cur(), (int) dirfd);
            if(f == NULL)
                return E(EBADF);
            r = vfs_fstat(f, &vs);
            fd_put(f);
        }
    } else {
        int slash = r & AT_SLASH;
        if(!(flags & AT_SYMLINK_NOFOLLOW) && (r = vfs_resolve(abs, 1)) < 0)
            return R(r);        // the rules below are for the file itself
        r = vfs_lstat(abs, &vs);
        if(r == 0 && slash && vs.type != FS_DIR)
            r = -ENOTDIR;
        uint32_t see = vs.type == FS_DIR ? H_SUBJECT_PATH_LIST : H_SUBJECT_PATH_READ;
        uint32_t want = ((mode & (R_OK | X_OK)) ? see : 0) | ((mode & W_OK) ? H_SUBJECT_PATH_WRITE : 0);
        if(r == 0 && subject_path_check(abs, want) < 0)
            r = -EACCES;
    }
    if(r < 0)
        return R(r);
    if((mode & W_OK) && !(vs.mode & 0222))
        return E(S_ISREG(vs.mode) || S_ISDIR(vs.mode) ? EROFS : EACCES);
    if((mode & X_OK) && !(vs.mode & 0111))
        return E(EACCES);
    return 0;
}

uint64_t sys_access(uint64_t path, uint64_t mode) {
    return sys_faccessat((uint64_t) (int64_t) AT_FDCWD, path, mode, 0);
}

/* ------------------------------------------------------------------------- */
/* Directories                                                               */
/* ------------------------------------------------------------------------- */

/*
 * 217: getdents64(fd, buf, count) -> bytes filled, 0 at the end. The position
 * of the open directory counts the entries ("." 0, ".." 1, then the others):
 * d_off is the one after the record, for lseek
 */
uint64_t sys_getdents64(uint64_t fd, uint64_t ubuf, uint64_t count) {
    vfile_t *f = fd_get(cur(), (int) fd);
    if(f == NULL)
        return E(EBADF);
    if(!(f->mode & VFS_DIR)) {
        fd_put(f);
        return E(ENOTDIR);
    }
    if(count > 0x7FFFFFFF)
        count = 0x7FFFFFFF;
    if(!user_ok((void *) ubuf, count, 1)) {
        fd_put(f);
        return E(EFAULT);
    }
    static const int head = __builtin_offsetof(struct linux_dirent64, d_name);
    uint64_t pos = f->pos;
    uint64_t done = 0;
    int64_t res = 0;
    vfs_dirent_t e;
    union {                     // one record
        struct linux_dirent64 d;
        char bytes[sizeof(struct linux_dirent64) + sizeof(e.name) + 8];
    } rec;
    while(1) {
        int r = vfs_readdir_file(f, pos, &e);
        if(r < 0) {
            res = r;
            break;
        }
        if(r == 0)
            break;
        size_t nlen = strlen(e.name);
        uint64_t reclen = (head + nlen + 1 + 7) & ~(uint64_t) 7;
        if(done + reclen > count) {
            if(done == 0)
                res = -EINVAL;      // the buffer can't hold one record
            break;
        }
        struct linux_dirent64 *d = &rec.d;
        d->d_ino = e.ino;
        d->d_off = e.next;
        d->d_reclen = reclen;
        d->d_type = (e.mode >> 12) & 15;        // IFTODT: S_IFDIR -> DT_DIR...
        memcpy(rec.bytes + head, e.name, nlen + 1);
        memset(rec.bytes + head + nlen + 1, 0, reclen - head - nlen - 1);
        if(copy_to_user((void *) (ubuf + done), &rec, reclen) < 0) {
            res = -EFAULT;
            break;
        }
        done += reclen;
        pos = e.next;
    }
    f->pos = pos;
    fd_put(f);
    return done ? done : R(res);
}

/* 8: lseek(fd, offset, whence) -> the new position */
uint64_t sys_lseek(uint64_t fd, uint64_t off, uint64_t whence) {
    vfile_t *f = fd_get(cur(), (int) fd);
    if(f == NULL)
        return E(EBADF);
    int64_t r = vfs_seek(f, (int64_t) off, (int) whence);
    fd_put(f);
    return R(r);
}

/* 258: mkdirat(dirfd, path, mode); 83: mkdir(path, mode) */
uint64_t sys_mkdirat(uint64_t dirfd, uint64_t path, uint64_t mode) {
    char abs[VFS_PATH_LEN];
    int r = at_path((int) dirfd, path, abs, 0);
    if(r < 0)
        return R(r);
    if(abs[0] == 0)
        return E(EEXIST);
    vfs_stat_t vs;
    if(vfs_lstat(abs, &vs) == 0)
        return E(EEXIST);       // also the directories on the way to the mounts
    return R(vfs_mkdir(abs, new_mode(mode)));
}

uint64_t sys_mkdir(uint64_t path, uint64_t mode) {
    return sys_mkdirat((uint64_t) (int64_t) AT_FDCWD, path, mode);
}

/* 263: unlinkat(dirfd, path, flags): AT_REMOVEDIR = rmdir */
uint64_t sys_unlinkat(uint64_t dirfd, uint64_t path, uint64_t flags) {
    if(flags & ~(uint64_t) AT_REMOVEDIR)
        return E(EINVAL);
    char abs[VFS_PATH_LEN];
    int r = at_path((int) dirfd, path, abs, 0);
    if(r < 0)
        return R(r);
    if(!(flags & AT_REMOVEDIR) && (r & AT_SLASH)) {
        vfs_stat_t vs;
        int s = vfs_stat(abs, &vs);
        return E(s < 0 ? -s : vs.type == FS_DIR ? EISDIR : ENOTDIR);
    }
    return R(vfs_remove(abs, (flags & AT_REMOVEDIR) ? VFS_RM_DIR : VFS_RM_FILE));
}

/* 87: unlink(path): files only (EISDIR) */
uint64_t sys_unlink(uint64_t path) {
    return sys_unlinkat((uint64_t) (int64_t) AT_FDCWD, path, 0);
}

/* 84: rmdir(path): empty directories only */
uint64_t sys_rmdir(uint64_t path) {
    return sys_unlinkat((uint64_t) (int64_t) AT_FDCWD, path, AT_REMOVEDIR);
}

/* 316: renameat2(olddirfd, old, newdirfd, new, flags): RENAME_NOREPLACE */
uint64_t sys_renameat2(uint64_t odirfd, uint64_t oldpath, uint64_t ndirfd, uint64_t newpath, uint64_t flags) {
    if(flags & ~(uint64_t) RENAME_NOREPLACE)
        return E(EINVAL);
    char o[VFS_PATH_LEN], n[VFS_PATH_LEN];
    int r = at_path((int) odirfd, oldpath, o, 0);
    if(r < 0)
        return R(r);
    int slash = r & AT_SLASH;
    r = at_path((int) ndirfd, newpath, n, 0);
    if(r < 0)
        return R(r);
    if(slash || (r & AT_SLASH)) {
        vfs_stat_t vs;
        int s = vfs_stat(o, &vs);
        if(s < 0)
            return R(s);
        if(vs.type != FS_DIR)
            return E(ENOTDIR);
    }
    return R(vfs_rename(o, n, (flags & RENAME_NOREPLACE) ? VFS_RENAME_NOREPLACE : 0));
}

/* 264: renameat(olddirfd, old, newdirfd, new) */
uint64_t sys_renameat(uint64_t odirfd, uint64_t oldpath, uint64_t ndirfd, uint64_t newpath) {
    return sys_renameat2(odirfd, oldpath, ndirfd, newpath, 0);
}

/* 82: rename(old, new) */
uint64_t sys_rename(uint64_t oldpath, uint64_t newpath) {
    return sys_renameat2((uint64_t) (int64_t) AT_FDCWD, oldpath, (uint64_t) (int64_t) AT_FDCWD, newpath, 0);
}

/* 81: fchdir(fd): the open directory becomes the current one */
uint64_t sys_fchdir(uint64_t fd) {
    vfile_t *f = fd_get(cur(), (int) fd);
    if(f == NULL)
        return E(EBADF);
    int r = 0;
    if(!(f->mode & VFS_DIR) || f->dpath == NULL)
        r = -ENOTDIR;
    else if(strlen(f->dpath) >= PROC_PATH_LEN)
        r = -ENAMETOOLONG;
    else
        strcpy(cur()->cwd, f->dpath[0] ? f->dpath : "/");
    fd_put(f);
    return R(r);
}

/* 76: truncate(path, length) */
uint64_t sys_truncate(uint64_t path, uint64_t length) {
    if((int64_t) length < 0)
        return E(EINVAL);
    char abs[VFS_PATH_LEN];
    int r = at_path(AT_FDCWD, path, abs, 0);
    if(r < 0)
        return R(r);
    vfile_t *f = vfs_open_flags(abs, O_WRONLY, &r);
    if(f == NULL)
        return R(r);
    r = vfs_ftruncate(f, length);
    vfs_close(f);
    return R(r);
}

/* 74: fsync(fd), 75: fdatasync(fd) */
uint64_t sys_fsync(uint64_t fd) {
    vfile_t *f = fd_get(cur(), (int) fd);
    if(f == NULL)
        return E(EBADF);
    int r = vfs_fsync(f);
    fd_put(f);
    return R(r);
}

/* 162: sync() */
uint64_t sys_sync(void) {
    vfs_sync_all(VFS_SYNC_DATA);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Reading and writing                                                       */
/* ------------------------------------------------------------------------- */

#define IO_MAX  0x7FFFF000ULL       // Linux MAX_RW_COUNT: longer requests are cut

/*
 * read, write and their relatives: the data goes through a kernel buffer or the page
 * cache, the files never see the program's memory. Stops at the first short transfer (a terminal line,
 * what a pipe holds) like Linux; a stream (pipe, terminal, socket) is read once, as
 * the next read could wait although there is data already.
 * pos < 0: at the file position, else at pos (pread, pwrite). Bytes, or -errno if
 * nothing was transferred
 */
static int64_t user_io(vfile_t *f, uiov_t *data, int64_t pos, int writing) {
    uint64_t total = data->total < IO_MAX ? data->total : IO_MAX;
    uint64_t done = 0, n;
    int64_t r;
    ubuf_t b;
    // What is in the page cache goes to the program without a buffer between
    if(!writing && pagecache_has(f))
        return vfs_read_user(f, data, pos, total);
    if(ubuf_get(&b, total) < 0)
        return -ENOMEM;
    do {
        n = total - done < b.size ? total - done : b.size;
        if(writing && (r = uiov_copy(data, b.data, n, 0)) < 0)
            break;
        if(pos < 0)
            r = writing ? vfs_write(f, b.data, n) : vfs_read(f, b.data, n);
        else
            r = writing ? vfs_pwrite(f, b.data, (uint64_t) pos + done, n)
                        : vfs_pread(f, b.data, (uint64_t) pos + done, n);
        if(r <= 0)
            break;
        // (unmapped by another thread since the check: the position has moved all the same)
        int64_t e = writing ? 0 : uiov_copy(data, b.data, (uint64_t) r, 1);
        if(e < 0) {
            r = e;
            break;
        }
        done += r;
        if((uint64_t) r < n || (!writing && f->vn->fops->stream))
            break;
        if(writing && done < total)
            vfs_let_others(f);
    } while(done < total);
    ubuf_put(&b);
    return done ? (int64_t) done : r;
}

static uint64_t buffer_io(uint64_t fd, uint64_t buf, uint64_t n, int64_t pos, int writing) {
    vfile_t *f = fd_get(cur(), (int) fd);
    if(f == NULL)
        return E(EBADF);
    uiov_t data;
    int64_t r = uiov_init_one(&data, buf, n, !writing);
    if(r == 0)
        r = user_io(f, &data, pos, writing);
    fd_put(f);
    return R(r);
}

/* 0: read(fd, buf, count) */
uint64_t sys_read(uint64_t fd, uint64_t buf, uint64_t n) {
    return n > 0x7FFFFFFF ? E(EINVAL) : buffer_io(fd, buf, n, -1, 0);
}

/* 1: write(fd, buf, count) */
uint64_t sys_write(uint64_t fd, uint64_t buf, uint64_t n) {
    return n > 0x7FFFFFFF ? E(EINVAL) : buffer_io(fd, buf, n, -1, 1);
}

static uint64_t vector_io(uint64_t fd, uint64_t uiov, uint64_t cnt, int64_t pos, int writing) {
    if(pos < -1)
        return E(EINVAL);
    vfile_t *f = fd_get(cur(), (int) fd);
    if(f == NULL)
        return E(EBADF);
    uiov_t data;
    int64_t r = uiov_init(&data, uiov, cnt, !writing);
    if(r == 0) {
        r = user_io(f, &data, pos, writing);
        uiov_free(&data);
    }
    fd_put(f);
    return R(r);
}

/* 19: readv(fd, iov, iovcnt) */
uint64_t sys_readv(uint64_t fd, uint64_t iov, uint64_t cnt) {
    return vector_io(fd, iov, cnt, -1, 0);
}

/* 20: writev(fd, iov, iovcnt) */
uint64_t sys_writev(uint64_t fd, uint64_t iov, uint64_t cnt) {
    return vector_io(fd, iov, cnt, -1, 1);
}

/* 295: preadv(fd, iov, iovcnt, offset) (the high half of the offset in r8 is
 * for 32-bit programs: ignored here) */
uint64_t sys_preadv(uint64_t fd, uint64_t iov, uint64_t cnt, uint64_t off) {
    if((int64_t) off < 0)
        return E(EINVAL);
    return vector_io(fd, iov, cnt, (int64_t) off, 0);
}

/* 296: pwritev(fd, iov, iovcnt, offset) */
uint64_t sys_pwritev(uint64_t fd, uint64_t iov, uint64_t cnt, uint64_t off) {
    if((int64_t) off < 0)
        return E(EINVAL);
    return vector_io(fd, iov, cnt, (int64_t) off, 1);
}

/* 327, 328: preadv2 / pwritev2(fd, iov, iovcnt, off_lo, off_hi, flags): offset
 * -1 = the file position (readv/writev). RWF_HIPRI is a hint, DSYNC and SYNC are
 * an fsync after the write; NOWAIT / APPEND: EOPNOTSUPP */
#define RWF_HIPRI   1
#define RWF_DSYNC   2
#define RWF_SYNC    4
uint64_t sys_preadv2(uint64_t fd, uint64_t iov, uint64_t cnt, uint64_t off, uint64_t hi, uint64_t flags) {
    (void) hi;
    if(flags & ~(uint64_t) (RWF_HIPRI | RWF_DSYNC | RWF_SYNC))
        return E(EOPNOTSUPP);
    if((int64_t) off < -1)
        return E(EINVAL);
    return vector_io(fd, iov, cnt, (int64_t) off, 0);
}

uint64_t sys_pwritev2(uint64_t fd, uint64_t iov, uint64_t cnt, uint64_t off, uint64_t hi, uint64_t flags) {
    (void) hi;
    if(flags & ~(uint64_t) (RWF_HIPRI | RWF_DSYNC | RWF_SYNC))
        return E(EOPNOTSUPP);
    if((int64_t) off < -1)
        return E(EINVAL);
    uint64_t done = vector_io(fd, iov, cnt, (int64_t) off, 1);
    uint64_t r = (int64_t) done > 0 && (flags & (RWF_DSYNC | RWF_SYNC)) ? sys_fsync(fd) : 0;
    return r ? r : done;
}

// pread64 / pwrite64: one buffer at an offset; the file position stays
static uint64_t positioned_io(uint64_t fd, uint64_t buf, uint64_t n, uint64_t off, int writing) {
    if((int64_t) off < 0)
        return E(EINVAL);
    return buffer_io(fd, buf, n < IO_MAX ? n : IO_MAX, (int64_t) off, writing);
}

/* 17: pread64(fd, buf, count, offset) */
uint64_t sys_pread64(uint64_t fd, uint64_t buf, uint64_t n, uint64_t off) {
    return positioned_io(fd, buf, n, off, 0);
}

/* 18: pwrite64(fd, buf, count, offset) */
uint64_t sys_pwrite64(uint64_t fd, uint64_t buf, uint64_t n, uint64_t off) {
    return positioned_io(fd, buf, n, off, 1);
}

/*
 * 40: sendfile(out_fd, in_fd, off_t *offset, count): a file into another file, a pipe
 * or a socket. From *offset, which moves instead of the position of in_fd, or without
 * offset from that position. A signal ends a long copy early, with what is done
 */
#define SENDFILE_CHUNK  (64 * 1024)
static int64_t sendfile_copy(vfile_t *out, vfile_t *in, uint64_t pos, uint64_t n) {
    // Checked before anything is read. in: only what can be read at an offset
    if(!(out->mode & VFS_WRITE) || !(in->mode & VFS_READ))
        return -EBADF;
    if((in->mode & VFS_DIR) || in->vn->fops->stream || (out->mode & VFS_APPEND))
        return -EINVAL;
    if(n > IO_MAX)
        n = IO_MAX;
    if(n == 0)
        return 0;
    uint64_t size = n < SENDFILE_CHUNK ? n : SENDFILE_CHUNK;
    char *buf = kmalloc(size);
    if(buf == NULL)
        return -ENOMEM;
    uint64_t done = 0;
    int64_t r = 0;
    while(done < n && !(done && thread_interrupted(get_cur_thread()))) {
        uint64_t len = n - done < size ? n - done : size;
        r = vfs_pread(in, buf, pos + done, len);
        if(r <= 0)
            break;
        len = r;
        r = vfs_write(out, buf, len);
        if(r < 0)
            break;
        done += r;
        if((uint64_t) r < len)
            break;
    }
    kfree(buf);
    return done ? (int64_t) done : r;
}

uint64_t sys_sendfile(uint64_t out_fd, uint64_t in_fd, uint64_t uoff, uint64_t n) {
    int64_t pos = 0;
    if(uoff && copy_from_user(&pos, (void *) uoff, sizeof(pos)) < 0)
        return E(EFAULT);
    if(pos < 0)
        return E(EINVAL);
    vfile_t *out = fd_get(cur(), (int) out_fd);
    vfile_t *in = fd_get(cur(), (int) in_fd);
    int64_t r = -EBADF;
    if(out != NULL && in != NULL) {
        // A pipe has no position: the copy refuses it
        if(!uoff)
            pos = vfs_seek(in, 0, 1);
        r = sendfile_copy(out, in, pos, n);
        if(r > 0) {
            pos += r;
            if(!uoff)
                vfs_seek(in, pos, 0);
            else if(copy_to_user((void *) uoff, &pos, sizeof(pos)) < 0)
                r = -EFAULT;
        }
    }
    if(in != NULL)
        fd_put(in);
    if(out != NULL)
        fd_put(out);
    return R(r);
}

/* ------------------------------------------------------------------------- */
/* Links, permissions, owners (which can't be changed)                       */
/* ------------------------------------------------------------------------- */

// The file (dirfd, path, AT_EMPTY_PATH in flags) exists: 0 or -errno
static int at_exists(uint64_t dirfd, uint64_t path, uint64_t flags) {
    char abs[VFS_PATH_LEN];
    int r = at_path((int) dirfd, path, abs, (flags & AT_EMPTY_PATH) != 0);
    if(r < 0)
        return r;
    vfs_stat_t vs;
    if(r & AT_EMPTY) {
        if((int) dirfd == AT_FDCWD)
            return vfs_stat(cur()->cwd, &vs);
        vfile_t *f = fd_get(cur(), (int) dirfd);
        if(f == NULL)
            return -EBADF;
        r = vfs_fstat(f, &vs);
        fd_put(f);
        return r;
    }
    int slash = r & AT_SLASH;
    r = (flags & AT_SYMLINK_NOFOLLOW) ? vfs_lstat(abs, &vs) : vfs_stat(abs, &vs);
    if(r == 0 && slash && vs.type != FS_DIR)
        r = -ENOTDIR;
    return r;
}

/* 267: readlinkat(dirfd, path, buf, size) -> length, without a final 0 */
uint64_t sys_readlinkat(uint64_t dirfd, uint64_t path, uint64_t buf, uint64_t size) {
    if((int64_t) size <= 0)
        return E(EINVAL);
    if(!user_ok((void *) buf, size, 1))
        return E(EFAULT);
    char abs[VFS_PATH_LEN], target[VFS_PATH_LEN];
    int r = at_path((int) dirfd, path, abs, 0);
    if(r >= 0)
        r = (r & AT_SLASH) ? -EINVAL : vfs_readlink(abs, target, sizeof(target));
    if(r < 0)
        return R(r);
    uint64_t len = strlen(target);
    if(len > size)
        len = size;
    return copy_to_user((void *) buf, target, len) < 0 ? E(EFAULT) : len;
}

/* 266: symlinkat(target, dirfd, path) */
uint64_t sys_symlinkat(uint64_t utarget, uint64_t dirfd, uint64_t path) {
    char abs[VFS_PATH_LEN], target[VFS_PATH_LEN];
    int r = copy_path(utarget, target);
    if(r == 0)
        r = at_path((int) dirfd, path, abs, 0);
    if(r < 0)
        return R(r);
    if(target[0] == 0 || (r & AT_SLASH))
        return E(ENOENT);
    vfs_stat_t vs;
    if(vfs_lstat(abs, &vs) == 0)
        return E(EEXIST);
    return R(vfs_symlink(abs, target));
}

/* 88: symlink(target, path) */
uint64_t sys_symlink(uint64_t target, uint64_t path) {
    return sys_symlinkat(target, (uint64_t) (int64_t) AT_FDCWD, path);
}

/* 265: linkat(olddirfd, old, newdirfd, new, flags): AT_SYMLINK_FOLLOW */
uint64_t sys_linkat(uint64_t odirfd, uint64_t oldpath, uint64_t ndirfd, uint64_t newpath, uint64_t flags) {
    if(flags & ~(uint64_t) AT_SYMLINK_FOLLOW)
        return E(EINVAL);
    char o[VFS_PATH_LEN], n[VFS_PATH_LEN];
    int r = at_path((int) odirfd, oldpath, o, 0);
    if(r >= 0 && (r & AT_SLASH))
        return E(ENOTDIR);
    if(r >= 0 && flags)
        r = vfs_resolve(o, 1);
    if(r >= 0)
        r = at_path((int) ndirfd, newpath, n, 0);
    if(r < 0)
        return R(r);
    if(r & AT_SLASH)
        return E(ENOENT);
    return R(vfs_link(o, n));
}

/* 86: link(old, new) */
uint64_t sys_link(uint64_t oldpath, uint64_t newpath) {
    return sys_linkat((uint64_t) (int64_t) AT_FDCWD, oldpath, (uint64_t) (int64_t) AT_FDCWD, newpath, 0);
}

/* 89: readlink(path, buf, size) */
uint64_t sys_readlink(uint64_t path, uint64_t buf, uint64_t size) {
    return sys_readlinkat((uint64_t) (int64_t) AT_FDCWD, path, buf, size);
}

/* 268: fchmodat(dirfd, path, mode) */
uint64_t sys_fchmodat(uint64_t dirfd, uint64_t path, uint64_t mode) {
    char abs[VFS_PATH_LEN];
    int r = at_path((int) dirfd, path, abs, 0);
    return R(r < 0 ? r : vfs_chmod(abs, (uint32_t) mode & 07777));
}

/* 90: chmod(path, mode) */
uint64_t sys_chmod(uint64_t path, uint64_t mode) {
    return sys_fchmodat((uint64_t) (int64_t) AT_FDCWD, path, mode);
}

/* 91: fchmod(fd, mode) */
uint64_t sys_fchmod(uint64_t fd, uint64_t mode) {
    vfile_t *f = fd_get(cur(), (int) fd);
    if(f == NULL)
        return E(EBADF);
    int r = vfs_fchmod(f, (uint32_t) mode & 07777);
    fd_put(f);
    return R(r);
}

#define UTIME_NOW   0x3FFFFFFF      // for tv_nsec
#define UTIME_OMIT  0x3FFFFFFE

/**
 * 280: utimensat(dirfd, path, times, flags); path NULL: futimens(dirfd, times).
 * Only the time of the last change is kept, st_atime follows it: times[0] is only checked
 */
uint64_t sys_utimensat(uint64_t dirfd, uint64_t path, uint64_t times, uint64_t flags) {
    struct timespec t[2] = {{0, UTIME_NOW}, {0, UTIME_NOW}};
    if(times && copy_from_user(t, (const void *) times, sizeof(t)) < 0)
        return E(EFAULT);
    for(int i = 0; i < 2; i++)
        if(t[i].tv_nsec != UTIME_NOW && t[i].tv_nsec != UTIME_OMIT &&
           (t[i].tv_nsec < 0 || t[i].tv_nsec >= 1000000000))
            return E(EINVAL);
    int by_fd = path == 0 && (int) dirfd != AT_FDCWD;
    if((flags & ~(uint64_t) (AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) || (by_fd && flags))
        return E(EINVAL);
    int omit = t[1].tv_nsec == UTIME_OMIT;
    if(omit && t[0].tv_nsec == UTIME_OMIT)
        return 0;
    if(t[1].tv_nsec == UTIME_NOW) {
        uint64_t ns = clock_realtime_ns();
        t[1].tv_sec = ns / 1000000000ULL;
        t[1].tv_nsec = ns % 1000000000ULL;
    }
    char abs[VFS_PATH_LEN];
    int r = 0;
    if(!by_fd) {
        r = at_path((int) dirfd, path, abs, (flags & AT_EMPTY_PATH) != 0);
        if(r < 0)
            return R(r);
        if((r & AT_EMPTY) && (int) dirfd == AT_FDCWD)
            strcpy(abs, cur()->cwd);
        else if(r & AT_EMPTY)
            by_fd = 1;
    }
    if(by_fd) {
        vfile_t *f = fd_get(cur(), (int) dirfd);
        if(f == NULL)
            return E(EBADF);
        r = omit ? 0 : vfs_futime(f, t[1].tv_sec, (uint32_t) t[1].tv_nsec);
        fd_put(f);
        return R(r);
    }
    int follow = !(flags & AT_SYMLINK_NOFOLLOW) || (r & AT_SLASH);
    if(omit || (r & AT_SLASH)) {
        vfs_stat_t vs;
        int s = follow ? vfs_stat(abs, &vs) : vfs_lstat(abs, &vs);
        if(s < 0 || omit)
            return R(s);
        if(vs.type != FS_DIR)
            return E(ENOTDIR);
    }
    return R(vfs_utime(abs, t[1].tv_sec, (uint32_t) t[1].tv_nsec, follow));
}

// Everything belongs to user 0, group 0: only those (or -1, "unchanged") are accepted
static int owner_ok(uint64_t uid, uint64_t gid) {
    return ((uint32_t) uid == 0 || (uint32_t) uid == 0xFFFFFFFFU) &&
           ((uint32_t) gid == 0 || (uint32_t) gid == 0xFFFFFFFFU);
}

/* 260: fchownat(dirfd, path, uid, gid, flags) */
uint64_t sys_fchownat(uint64_t dirfd, uint64_t path, uint64_t uid, uint64_t gid, uint64_t flags) {
    if(flags & ~(uint64_t) (AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH))
        return E(EINVAL);
    int r = at_exists(dirfd, path, flags);
    if(r < 0)
        return R(r);
    return owner_ok(uid, gid) ? 0 : E(EPERM);
}

/* 92: chown(path, uid, gid); 94: lchown (nothing is changed: the same) */
uint64_t sys_chown(uint64_t path, uint64_t uid, uint64_t gid) {
    return sys_fchownat((uint64_t) (int64_t) AT_FDCWD, path, uid, gid, 0);
}

/* 93: fchown(fd, uid, gid) */
uint64_t sys_fchown(uint64_t fd, uint64_t uid, uint64_t gid) {
    vfile_t *f = fd_get(cur(), (int) fd);
    if(f == NULL)
        return E(EBADF);
    fd_put(f);
    return owner_ok(uid, gid) ? 0 : E(EPERM);
}
