/* Copying, moving, deleting and measuring files (fileops.h) */
#include "fileops.h"
#include <archive.h>
#include <archive_entry.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define BUFFER_SIZE (128 * 1024)

/* A path that grows and shrinks while a tree is walked. */
typedef struct {
    char s[FILEOP_PATH];
} walk_t;

int fileop_join(const char *dir, const char *name, char *out, size_t size) {
    size_t n = strlen(dir);
    int len = snprintf(out, size, "%s%s%s", dir, n && dir[n - 1] == '/' ? "" : "/", name);
    if(len < 0 || (size_t)len >= size) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* Adds name; out: the length to give to walk_up. */
static int walk_down(walk_t *w, const char *name, size_t *old) {
    *old = strlen(w->s);
    if(*old + strlen(name) + 2 > sizeof(w->s)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    w->s[*old] = '/';
    strcpy(w->s + *old + 1, name);
    return 0;
}

static void walk_up(walk_t *w, size_t old) {
    w->s[old] = 0;
}

/* Remembers the first thing that went wrong, with errno. */
static int fail(fileop_t *op, const char *path) {
    if(!op->error) {
        op->error = errno ? errno : EIO;
        snprintf(op->error_name, sizeof(op->error_name), "%s", base_name(path));
    }
    return -1;
}

static int cancelled(fileop_t *op, const char *path) {
    if(op->cleaning || !__atomic_load_n(&op->cancel, __ATOMIC_RELAXED)) return 0;
    errno = ECANCELED;
    fail(op, path);
    return 1;
}

/* All names in a directory, each with its 0, an empty one at the end. Read
 * before anything in it changes: a removed entry would shift the others. */
static char *read_names(const char *path) {
    DIR *dir = opendir(path);
    if(!dir) return NULL;
    size_t used = 0, capacity = 1024;
    char *names = malloc(capacity);
    struct dirent *de;
    errno = ENOMEM;
    while(names && (errno = 0, de = readdir(dir)) != NULL) {
        if(strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        size_t n = strlen(de->d_name) + 1;
        while(used + n + 1 > capacity) {
            char *grown = realloc(names, capacity *= 2);
            if(!grown) {
                free(names);
                names = NULL;
                errno = ENOMEM;
                break;
            }
            names = grown;
        }
        if(!names) break;
        memcpy(names + used, de->d_name, n);
        used += n;
    }
    int error = errno;
    closedir(dir);
    if(names && error) {
        free(names);
        names = NULL;
    }
    if(names) names[used] = 0;
    errno = error;
    return names;
}

/* Links are removed, never followed; a filesystem mounted inside is left
 * alone (dev: the one that is being emptied). */
static int remove_tree(fileop_t *op, walk_t *w, dev_t dev) {
    struct stat st;
    if(cancelled(op, w->s)) return -1;
    if(lstat(w->s, &st) < 0) return fail(op, w->s);
    if(!S_ISDIR(st.st_mode)) {
        if(unlink(w->s) < 0) return fail(op, w->s);
        return 0;
    }
    if(st.st_dev != dev) {
        errno = EBUSY;
        return fail(op, w->s);
    }
    char *names = read_names(w->s);
    if(!names) return fail(op, w->s);
    int r = 0;
    for(char *name = names; *name && r == 0; name += strlen(name) + 1) {
        size_t old;
        if(walk_down(w, name, &old) < 0) {
            r = fail(op, w->s);
            break;
        }
        r = remove_tree(op, w, dev);
        walk_up(w, old);
    }
    free(names);
    if(r == 0 && rmdir(w->s) < 0) r = fail(op, w->s);
    return r;
}

static int remove_path(fileop_t *op, const char *path) {
    walk_t w;
    char parent[FILEOP_PATH];
    struct stat st;
    snprintf(w.s, sizeof(w.s), "%s", path);
    snprintf(parent, sizeof(parent), "%s", path);
    char *slash = strrchr(parent, '/');
    if(!slash) {
        errno = EINVAL;
        return fail(op, path);
    }
    slash[slash == parent] = 0;
    if(stat(parent, &st) < 0) return fail(op, path);
    return remove_tree(op, &w, st.st_dev);
}

/* What this operation made itself and did not finish. */
static void clean_up(fileop_t *op, const char *path) {
    op->cleaning = 1;
    remove_path(op, path);
    op->cleaning = 0;
}

static int copy_file(fileop_t *op, const char *from, const char *to, mode_t mode) {
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if(in < 0) return fail(op, from);
    int out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode & 0777);
    if(out < 0) {
        fail(op, from);
        close(in);
        return -1;
    }
    int r = 0;
    for(;;) {
        if(cancelled(op, from)) {
            r = -1;
            break;
        }
        ssize_t n = read(in, op->buffer, BUFFER_SIZE);
        if(n < 0) r = fail(op, from);
        if(n <= 0) break;
        for(ssize_t done = 0; done < n && r == 0; ) {
            ssize_t w = write(out, op->buffer + done, (size_t)(n - done));
            if(w <= 0) {
                if(w == 0) errno = ENOSPC;
                r = fail(op, from);
            } else {
                done += w;
            }
        }
        if(r < 0) break;
        __atomic_fetch_add(&op->bytes, (uint64_t)n, __ATOMIC_RELAXED);
    }
    close(in);
    if(close(out) < 0 && r == 0) r = fail(op, from);
    if(r < 0) unlink(to);
    return r;
}

/* from to a path where nothing is yet. On failure nothing stays there. */
static int copy_tree(fileop_t *op, walk_t *from, walk_t *to) {
    struct stat st;
    if(cancelled(op, from->s)) return -1;
    if(lstat(from->s, &st) < 0) return fail(op, from->s);
    if(S_ISLNK(st.st_mode)) {
        char target[FILEOP_PATH];
        ssize_t n = readlink(from->s, target, sizeof(target) - 1);
        if(n < 0) return fail(op, from->s);
        target[n] = 0;
        return symlink(target, to->s) < 0 ? fail(op, from->s) : 0;
    }
    if(S_ISREG(st.st_mode)) {
        if(copy_file(op, from->s, to->s, st.st_mode) < 0) return -1;
        __atomic_fetch_add(&op->files, 1, __ATOMIC_RELAXED);
        return 0;
    }
    if(!S_ISDIR(st.st_mode)) {
        errno = ENOTSUP;    /* Devices have no contents of their own. */
        return fail(op, from->s);
    }
    char *names = read_names(from->s);
    if(!names) return fail(op, from->s);
    if(mkdir(to->s, (st.st_mode & 0777) | 0700) < 0) {
        fail(op, from->s);
        free(names);
        return -1;
    }
    int r = 0;
    for(char *name = names; *name && r == 0; name += strlen(name) + 1) {
        size_t old_from, old_to;
        if(walk_down(from, name, &old_from) < 0) {
            r = fail(op, name);
        } else {
            if(walk_down(to, name, &old_to) < 0) {
                r = fail(op, name);
            } else {
                r = copy_tree(op, from, to);
                walk_up(to, old_to);
            }
            walk_up(from, old_from);
        }
    }
    free(names);
    __atomic_fetch_add(&op->folders, 1, __ATOMIC_RELAXED);
    if(r < 0) clean_up(op, to->s);
    return r;
}

/* What is mounted inside is not counted. */
static int measure_tree(fileop_t *op, walk_t *w, dev_t dev) {
    struct stat st;
    if(cancelled(op, w->s)) return -1;
    if(lstat(w->s, &st) < 0) return fail(op, w->s);
    if(!S_ISDIR(st.st_mode)) {
        __atomic_fetch_add(&op->files, 1, __ATOMIC_RELAXED);
        if(S_ISREG(st.st_mode))
            __atomic_fetch_add(&op->bytes, (uint64_t)st.st_size, __ATOMIC_RELAXED);
        return 0;
    }
    if(st.st_dev != dev) return 0;
    __atomic_fetch_add(&op->folders, 1, __ATOMIC_RELAXED);
    char *names = read_names(w->s);
    if(!names) return fail(op, w->s);
    for(char *name = names; *name; name += strlen(name) + 1) {
        size_t old;
        if(cancelled(op, w->s)) break;
        /* A folder closed to this user doesn't end the count of the others. */
        if(walk_down(w, name, &old) < 0) {
            fail(op, name);
            continue;
        }
        measure_tree(op, w, dev);
        walk_up(w, old);
    }
    free(names);
    return op->error ? -1 : 0;
}

/* Whether folder dir is the directory st or lies somewhere inside it. */
static int inside(const char *dir, const struct stat *st) {
    char path[FILEOP_PATH];
    snprintf(path, sizeof(path), "%s", dir);
    for(;;) {
        struct stat here;
        if(stat(path, &here) == 0 && here.st_dev == st->st_dev && here.st_ino == st->st_ino) return 1;
        char *slash = strrchr(path, '/');
        if(!slash || (slash == path && !path[1])) return 0;
        slash[slash == path] = 0;
    }
}

/* Puts source where target is not (or, with replacing, is a file). */
static int transfer(fileop_t *op, const char *source, const char *target, int replacing) {
    walk_t from, to;
    if(op->kind == FILEOP_MOVE) {
        int r = replacing ? rename(source, target)
                          : renameat2(AT_FDCWD, source, AT_FDCWD, target, RENAME_NOREPLACE);
        if(r == 0) return 0;
        if(errno != EXDEV) return fail(op, source);
    }
    snprintf(from.s, sizeof(from.s), "%s", source);
    snprintf(to.s, sizeof(to.s), "%s", target);
    if(replacing) {
        /* The old file stays until the new one is complete. */
        char temp[64];
        snprintf(temp, sizeof(temp), ".files-%d.tmp", (int)getpid());
        if(fileop_join(op->dest, temp, to.s, sizeof(to.s)) < 0) return fail(op, source);
    }
    if(copy_tree(op, &from, &to) < 0) return -1;
    if(replacing && rename(to.s, target) < 0) {
        fail(op, source);
        clean_up(op, to.s);
        return -1;
    }
    if(op->kind != FILEOP_MOVE) return 0;
    /* The copy is complete: stopping now would leave half of the original. */
    op->cleaning = 1;
    int r = remove_path(op, source);
    op->cleaning = 0;
    return r;
}

static int put_into_dest(fileop_t *op, const char *source) {
    struct stat st, there;
    char target[FILEOP_PATH], name[256];
    snprintf(name, sizeof(name), "%s", base_name(source));
    if(lstat(source, &st) < 0) return fail(op, source);
    if(S_ISDIR(st.st_mode) && inside(op->dest, &st)) {
        errno = ELOOP;
        return fail(op, source);
    }
    if(fileop_join(op->dest, name, target, sizeof(target)) < 0) return fail(op, source);
    int replacing = 0;
    if(lstat(target, &there) == 0) {
        int same = there.st_dev == st.st_dev && there.st_ino == st.st_ino;
        if(same && op->kind == FILEOP_MOVE) {
            strcpy(op->last, name);
            return 0;
        }
        replacing = op->replace && !same && !S_ISDIR(st.st_mode) && !S_ISDIR(there.st_mode);
        if(!replacing && (fileop_free_name(op->dest, base_name(source), S_ISDIR(st.st_mode), name, sizeof(name)) < 0 ||
                          fileop_join(op->dest, name, target, sizeof(target)) < 0))
            return fail(op, source);
    }
    if(transfer(op, source, target, replacing) < 0) return -1;
    strcpy(op->last, name);
    return 0;
}

/* Archives are processed in the same cancellable worker as ordinary copies.
 * Only complete outputs are renamed into place, without replacing any file.
 * Never restore links, special files, ownership or privileged mode bits. */
static const char *archive_suffix(const char *name) {
    static const char *const suffixes[] = {
        ".tar.zst", ".tar.gz", ".tar.xz", ".tar.bz2", ".tzst", ".tgz", ".txz", ".tbz2", ".tbz",
        ".zip", ".tar", ".7z", ".rar", ".zst", ".gz", ".xz", ".bz2"
    };
    size_t len = strlen(name);
    for(size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++) {
        size_t n = strlen(suffixes[i]);
        if(len > n && strcasecmp(name + len - n, suffixes[i]) == 0)
            return suffixes[i];
    }
    return NULL;
}

int fileop_is_archive(const char *name) {
    return archive_suffix(name) != NULL;
}

static int archive_fail(fileop_t *op, struct archive *a, const char *path) {
    int error = archive_errno(a);
    if(!op->error) {
        const char *detail = archive_error_string(a);
        if(detail) snprintf(op->detail, sizeof(op->detail), "%s", detail);
    }
    errno = error > 0 ? error : EBADMSG;
    return fail(op, path);
}

static int archive_write_all(fileop_t *op, struct archive *a, int fd, const char *path) {
    for(;;) {
        if(cancelled(op, path)) return -1;
        ssize_t n = read(fd, op->buffer, BUFFER_SIZE);
        if(n < 0 && errno == EINTR) continue;
        if(n < 0) return fail(op, path);
        if(!n) return 0;
        for(ssize_t at = 0; at < n;) {
            if(cancelled(op, path)) return -1;
            la_ssize_t count = archive_write_data(a, op->buffer + at, (size_t)(n - at));
            if(count < 0) return archive_fail(op, a, path);
            if(!count) {
                errno = EIO;
                return fail(op, path);
            }
            at += count;
            __atomic_fetch_add(&op->bytes, (uint64_t)count, __ATOMIC_RELAXED);
        }
    }
}

static int archive_add_tree(fileop_t *op, struct archive *a, const char *path,
                            const char *name, dev_t dev, unsigned depth) {
    struct stat st;
    if(cancelled(op, path)) return -1;
    if(depth > 64) { errno = ENAMETOOLONG; return fail(op, path); }
    if(lstat(path, &st) < 0) return fail(op, path);
    if(st.st_dev != dev || (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))) {
        errno = ENOTSUP;
        return fail(op, path);
    }
    struct archive_entry *entry = archive_entry_new();
    if(!entry) { errno = ENOMEM; return fail(op, path); }
    archive_entry_set_pathname(entry, name);
    archive_entry_set_filetype(entry, S_ISDIR(st.st_mode) ? AE_IFDIR : AE_IFREG);
    archive_entry_set_perm(entry, st.st_mode & 0777);
    archive_entry_set_mtime(entry, st.st_mtime, 0);
    archive_entry_set_size(entry, S_ISDIR(st.st_mode) ? 0 : st.st_size);
    int fd = -1, r = 0;
    if(S_ISREG(st.st_mode)) {
        struct stat actual;
        fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if(fd < 0) r = fail(op, path);
        else if(fstat(fd, &actual) < 0) r = fail(op, path);
        else if(!S_ISREG(actual.st_mode) || actual.st_dev != st.st_dev ||
                actual.st_ino != st.st_ino || actual.st_size != st.st_size) {
            errno = EIO; r = fail(op, path);
        }
    }
    if(!r && archive_write_header(a, entry) != ARCHIVE_OK)
        r = archive_fail(op, a, path);
    if(!r && fd >= 0) {
        uint64_t before = __atomic_load_n(&op->bytes, __ATOMIC_RELAXED);
        r = archive_write_all(op, a, fd, path);
        if(!r && __atomic_load_n(&op->bytes, __ATOMIC_RELAXED) - before != (uint64_t)st.st_size) {
            errno = EIO; r = fail(op, path);
        }
    }
    if(fd >= 0) close(fd);
    if(!r && archive_write_finish_entry(a) != ARCHIVE_OK)
        r = archive_fail(op, a, path);
    archive_entry_free(entry);
    if(r) return -1;
    if(S_ISREG(st.st_mode)) {
        __atomic_fetch_add(&op->files, 1, __ATOMIC_RELAXED);
        return 0;
    }
    char *names = read_names(path);
    if(!names) return fail(op, path);
    for(const char *p = names; *p && !r; p += strlen(p) + 1) {
        char child[FILEOP_PATH], member[FILEOP_PATH];
        if(fileop_join(path, p, child, sizeof(child)) < 0 ||
           fileop_join(name, p, member, sizeof(member)) < 0)
            r = fail(op, path);
        else
            r = archive_add_tree(op, a, child, member, dev, depth + 1);
    }
    free(names);
    if(!r) __atomic_fetch_add(&op->folders, 1, __ATOMIC_RELAXED);
    return r;
}

static int archive_create(fileop_t *op, const char *source, const char *temp, int fd) {
    struct stat st;
    if(lstat(source, &st) < 0) return fail(op, source);
    int raw = op->kind == FILEOP_GZIP || op->kind == FILEOP_ZSTD ||
              op->kind == FILEOP_XZ || op->kind == FILEOP_BZIP2;
    if(raw && !S_ISREG(st.st_mode)) { errno = ENOTSUP; return fail(op, source); }
    struct archive *a = archive_write_new();
    if(!a) { errno = ENOMEM; return fail(op, source); }
    int result = op->kind == FILEOP_ZIP ? archive_write_set_format_zip(a) :
                 op->kind == FILEOP_7Z ? archive_write_set_format_7zip(a) :
                 raw ? archive_write_set_format_raw(a) : archive_write_set_format_pax_restricted(a);
    int r = result == ARCHIVE_OK ? 0 : archive_fail(op, a, source);
    if(!r && (op->kind == FILEOP_GZIP || op->kind == FILEOP_TARGZ))
        result = archive_write_add_filter_gzip(a);
    else if(!r && (op->kind == FILEOP_ZSTD || op->kind == FILEOP_TARZST))
        result = archive_write_add_filter_zstd(a);
    else if(!r && (op->kind == FILEOP_XZ || op->kind == FILEOP_TARXZ))
        result = archive_write_add_filter_xz(a);
    else if(!r && (op->kind == FILEOP_BZIP2 || op->kind == FILEOP_TARBZ2))
        result = archive_write_add_filter_bzip2(a);
    if(!r && result != ARCHIVE_OK) r = archive_fail(op, a, source);
    if(!r && archive_write_set_bytes_per_block(a, 0) != ARCHIVE_OK)
        r = archive_fail(op, a, source);
    if(!r && archive_write_open_fd(a, fd) != ARCHIVE_OK)
        r = archive_fail(op, a, temp);
    if(!r) {
        r = archive_add_tree(op, a, source, base_name(source), st.st_dev, 0);
        if(archive_write_close(a) != ARCHIVE_OK && !r) r = archive_fail(op, a, temp);
    }
    archive_write_free(a);
    return r;
}

/* Open components individually relative to the private extraction directory.
 * Reject traversal, absolute paths, backslashes, links and special entries.
 * Even a symlink raced into a directory cannot redirect these openat calls. */
static int archive_member_fd(int root, const char *name, int directory) {
    char path[FILEOP_PATH];
    if(!name || !*name || *name == '/' || strchr(name, '\\') || strchr(name, ':')) {
        errno = EBADMSG; return -1;
    }
    if(strlen(name) >= sizeof(path)) { errno = ENAMETOOLONG; return -1; }
    strcpy(path, name);
    int fd = dup(root);
    if(fd < 0) return -1;
    char *save = NULL;
    char *part = strtok_r(path, "/", &save);
    while(part) {
        char *next = strtok_r(NULL, "/", &save);
        if(strcmp(part, "..") == 0) { close(fd); errno = EBADMSG; return -1; }
        if(strcmp(part, ".") == 0) {
            if(!next && !directory) { close(fd); errno = EBADMSG; return -1; }
            part = next;
            continue;
        }
        int child;
        if(next || directory) {
            if(mkdirat(fd, part, 0777) < 0 && errno != EEXIST) {
                int error = errno; close(fd); errno = error; return -1;
            }
            child = openat(fd, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        } else {
            child = openat(fd, part, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
        }
        int error = errno;
        close(fd);
        if(child < 0) { errno = error; return -1; }
        fd = child;
        part = next;
    }
    return fd;
}

static int archive_read_to_fd(fileop_t *op, struct archive *a, int fd, const char *path) {
    for(;;) {
        if(cancelled(op, path)) return -1;
        la_ssize_t n = archive_read_data(a, op->buffer, BUFFER_SIZE);
        if(n < 0) return archive_fail(op, a, path);
        if(!n) return 0;
        for(la_ssize_t done = 0; done < n;) {
            if(cancelled(op, path)) return -1;
            ssize_t w = write(fd, op->buffer + done, (size_t)(n - done));
            if(w < 0 && errno == EINTR) continue;
            if(w <= 0) {
                if(!w) errno = ENOSPC;
                return fail(op, path);
            }
            done += w;
            __atomic_fetch_add(&op->bytes, (uint64_t)w, __ATOMIC_RELAXED);
        }
    }
}

static int archive_extract(fileop_t *op, const char *source, int output,
                           int raw, const char *suffix) {
    int fd = open(source, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if(fd < 0) return fail(op, source);
    struct stat st;
    if(fstat(fd, &st) < 0) { int e = errno; close(fd); errno = e; return fail(op, source); }
    if(!S_ISREG(st.st_mode)) { close(fd); errno = ENOTSUP; return fail(op, source); }
    struct archive *a = archive_read_new();
    if(!a) { close(fd); errno = ENOMEM; return fail(op, source); }
    int r = 0;
    if(archive_read_support_filter_gzip(a) != ARCHIVE_OK ||
       archive_read_support_filter_zstd(a) != ARCHIVE_OK ||
       archive_read_support_filter_xz(a) != ARCHIVE_OK ||
       archive_read_support_filter_bzip2(a) != ARCHIVE_OK ||
       (raw ? archive_read_set_format(a, ARCHIVE_FORMAT_RAW) != ARCHIVE_OK :
        (archive_read_support_format_tar(a) != ARCHIVE_OK ||
         archive_read_support_format_zip(a) != ARCHIVE_OK ||
         archive_read_support_format_7zip(a) != ARCHIVE_OK ||
         archive_read_support_format_rar(a) != ARCHIVE_OK ||
         archive_read_support_format_rar5(a) != ARCHIVE_OK)) ||
       archive_read_open_fd(a, fd, BUFFER_SIZE) != ARCHIVE_OK) {
        r = archive_fail(op, a, source);
    }
    if(!r && raw) {
        int filter = strcmp(suffix, ".gz") == 0 ? ARCHIVE_FILTER_GZIP :
                     strcmp(suffix, ".xz") == 0 ? ARCHIVE_FILTER_XZ :
                     strcmp(suffix, ".bz2") == 0 ? ARCHIVE_FILTER_BZIP2 : ARCHIVE_FILTER_ZSTD;
        if(archive_filter_code(a, 0) != filter) {
            errno = EBADMSG;
            r = fail(op, source);
        }
    }
    struct archive_entry *entry;
    unsigned entries = 0;
    while(!r) {
        if(cancelled(op, source)) { r = -1; break; }
        int ret = archive_read_next_header(a, &entry);
        if(ret == ARCHIVE_EOF) break;
        if(ret != ARCHIVE_OK) { r = archive_fail(op, a, source); break; }
        if(raw) {
            if(entries++) { errno = EBADMSG; r = fail(op, source); break; }
            r = archive_read_to_fd(op, a, output, source);
            continue;
        }
        mode_t type = archive_entry_filetype(entry);
        if(archive_entry_symlink(entry) || archive_entry_hardlink(entry) ||
           (type != AE_IFDIR && type != AE_IFREG)) {
            errno = ENOTSUP;
            r = fail(op, source);
            break;
        }
        int member = archive_member_fd(output, archive_entry_pathname(entry), type == AE_IFDIR);
        if(member < 0) { r = fail(op, source); break; }
        if(type == AE_IFREG) {
            r = archive_read_to_fd(op, a, member, source);
            if(!r) __atomic_fetch_add(&op->files, 1, __ATOMIC_RELAXED);
        } else {
            if(archive_read_data_skip(a) != ARCHIVE_OK) r = archive_fail(op, a, source);
            if(!r) __atomic_fetch_add(&op->folders, 1, __ATOMIC_RELAXED);
        }
        if(close(member) < 0 && !r) r = fail(op, source);
    }
    if(!r && raw && entries != 1) { errno = EBADMSG; r = fail(op, source); }
    if(archive_read_close(a) != ARCHIVE_OK && !r) r = archive_fail(op, a, source);
    archive_read_free(a);
    close(fd);
    return r;
}

static int archive_operation(fileop_t *op, const char *source) {
    const char *base = base_name(source);
    const char *suffix = NULL;
    char wanted[256], name[256], target[FILEOP_PATH], temp[FILEOP_PATH];
    int extract = op->kind == FILEOP_EXTRACT;
    int raw = 0, directory = 0, n;
    if(cancelled(op, source)) return -1;
    if(extract) {
        suffix = archive_suffix(base);
        if(!suffix) { errno = ENOTSUP; return fail(op, source); }
        raw = strcmp(suffix, ".gz") == 0 || strcmp(suffix, ".zst") == 0 ||
              strcmp(suffix, ".xz") == 0 || strcmp(suffix, ".bz2") == 0;
        directory = !raw;
        n = snprintf(wanted, sizeof(wanted), "%.*s", (int)(strlen(base) - strlen(suffix)), base);
    } else {
        switch(op->kind) {
            case FILEOP_ZIP: suffix = ".zip"; break;
            case FILEOP_TAR: suffix = ".tar"; break;
            case FILEOP_TARGZ: suffix = ".tar.gz"; break;
            case FILEOP_TARZST: suffix = ".tar.zst"; break;
            case FILEOP_GZIP: suffix = ".gz"; break;
            case FILEOP_ZSTD: suffix = ".zst"; break;
            case FILEOP_TARXZ: suffix = ".tar.xz"; break;
            case FILEOP_TARBZ2: suffix = ".tar.bz2"; break;
            case FILEOP_7Z: suffix = ".7z"; break;
            case FILEOP_XZ: suffix = ".xz"; break;
            case FILEOP_BZIP2: suffix = ".bz2"; break;
            default: errno = EINVAL; return fail(op, source);
        }
        n = snprintf(wanted, sizeof(wanted), "%s%s", base, suffix);
    }
    if(n <= 0 || (size_t)n >= sizeof(wanted)) { errno = ENAMETOOLONG; return fail(op, source); }
    /* A name such as '..tar' can otherwise strip down to '.' or '..'. */
    if(strcmp(wanted, ".") == 0 || strcmp(wanted, "..") == 0) {
        errno = EBADMSG; return fail(op, source);
    }
    /* Treat multi-part archive suffixes as one extension when adding (2). */
    if(!extract) {
        struct stat st;
        int i;
        for(i = 1; i < 10000; i++) {
            n = i == 1 ? snprintf(name, sizeof(name), "%s", wanted) :
                         snprintf(name, sizeof(name), "%s (%d)%s", base, i, suffix);
            if(n < 0 || (size_t)n >= sizeof(name)) { errno = ENAMETOOLONG; return fail(op, source); }
            if(fileop_join(op->dest, name, target, sizeof(target)) < 0) return fail(op, source);
            if(lstat(target, &st) < 0) {
                if(errno == ENOENT) break;
                return fail(op, source);
            }
        }
        if(i == 10000) { errno = EEXIST; return fail(op, source); }
    } else if(fileop_free_name(op->dest, wanted, directory, name, sizeof(name)) < 0 ||
              fileop_join(op->dest, name, target, sizeof(target)) < 0)
        return fail(op, source);
    if(fileop_join(op->dest, ".files-archive-XXXXXX", temp, sizeof(temp)) < 0)
        return fail(op, source);
    int fd;
    if(directory) {
        if(!mkdtemp(temp)) return fail(op, source);
        fd = open(temp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if(fd < 0) { fail(op, source); clean_up(op, temp); return -1; }
    } else {
        fd = mkstemp(temp);
        if(fd < 0) return fail(op, source);
    }
    int r = extract ? archive_extract(op, source, fd, raw, suffix) :
                      archive_create(op, source, temp, fd);
    /* mkstemp and mkdtemp made it for its owner only. */
    if(!r && fchmod(fd, directory ? 0755 : 0644) < 0) r = fail(op, source);
    if(close(fd) < 0 && !r) r = fail(op, source);
    if(!r && cancelled(op, source)) r = -1;
    if(!r && renameat2(AT_FDCWD, temp, AT_FDCWD, target, RENAME_NOREPLACE) < 0)
        r = fail(op, source);
    if(r) clean_up(op, temp);
    else snprintf(op->last, sizeof(op->last), "%s", name);
    return r;
}

static void *work(void *arg) {
    fileop_t *op = arg;
    op->buffer = malloc(BUFFER_SIZE);
    if(!op->buffer) {
        errno = ENOMEM;
        fail(op, op->paths);
    }
    for(const char *p = op->paths; *p && !op->error; p += strlen(p) + 1) {
        if(op->kind == FILEOP_DELETE) {
            remove_path(op, p);
        } else if(op->kind == FILEOP_MEASURE) {
            walk_t w;
            struct stat st;
            snprintf(w.s, sizeof(w.s), "%s", p);
            if(lstat(p, &st) < 0) fail(op, p);
            else measure_tree(op, &w, st.st_dev);
        } else if(op->kind >= FILEOP_ZIP && op->kind <= FILEOP_EXTRACT) {
            archive_operation(op, p);
        } else {
            put_into_dest(op, p);
        }
    }
    free(op->buffer);
    __atomic_store_n(&op->finished, 1, __ATOMIC_RELEASE);
    return NULL;
}

int fileop_start(fileop_t *op, fileop_kind_t kind, const char *paths, const char *dest, int replace) {
    if(op->started) {
        errno = EBUSY;
        return -1;
    }
    size_t size = 0;
    while(paths[size]) {
        if(strlen(paths + size) >= FILEOP_PATH) {
            errno = ENAMETOOLONG;
            return -1;
        }
        size += strlen(paths + size) + 1;
    }
    memset(op, 0, sizeof(*op));
    op->kind = kind;
    op->replace = replace;
    snprintf(op->dest, sizeof(op->dest), "%s", dest ? dest : "");
    op->paths = malloc(size + 1);
    if(!op->paths) return -1;
    memcpy(op->paths, paths, size + 1);
    int error = pthread_create(&op->thread, NULL, work, op);
    if(error) {
        free(op->paths);
        op->paths = NULL;
        errno = error;
        return -1;
    }
    op->started = 1;
    return 0;
}

int fileop_active(const fileop_t *op) {
    return op->started;
}

void fileop_cancel(fileop_t *op) {
    __atomic_store_n(&op->cancel, 1, __ATOMIC_RELAXED);
}

int fileop_end(fileop_t *op) {
    if(!op->started || !__atomic_load_n(&op->finished, __ATOMIC_ACQUIRE)) return 0;
    pthread_join(op->thread, NULL);
    free(op->paths);
    op->paths = NULL;
    op->started = 0;
    return 1;
}

size_t fileop_stem(const char *name, int folder) {
    const char *dot = folder ? NULL : strrchr(name, '.');
    return dot && dot != name ? (size_t)(dot - name) : strlen(name);
}

int fileop_free_name(const char *dir, const char *name, int folder, char *out, size_t size) {
    char path[FILEOP_PATH];
    struct stat st;
    int stem = (int)fileop_stem(name, folder);
    for(int i = 1; i < 10000; i++) {
        int n = i == 1 ? snprintf(out, size, "%s", name)
                       : snprintf(out, size, "%.*s (%d)%s", stem, name, i, name + stem);
        if(n < 0 || (size_t)n >= size) {
            errno = ENAMETOOLONG;
            return -1;
        }
        if(fileop_join(dir, out, path, sizeof(path)) < 0) return -1;
        if(lstat(path, &st) < 0) return errno == ENOENT ? 0 : -1;
    }
    errno = EEXIST;
    return -1;
}

int fileop_rename(const char *from, const char *to) {
    struct stat a, b;
    if(lstat(from, &a) == 0 && lstat(to, &b) == 0) {
        if(a.st_dev != b.st_dev || a.st_ino != b.st_ino) {
            errno = EEXIST;
            return -1;
        }
        if(strcmp(from, to) == 0) return 0;
        /* One file under both names: the filesystem doesn't tell the case of
         * letters apart and would do nothing. By way of a third name. */
        char dir[FILEOP_PATH], temp[FILEOP_PATH], name[64];
        snprintf(dir, sizeof(dir), "%s", from);
        char *slash = strrchr(dir, '/');
        if(!slash) {
            errno = EINVAL;
            return -1;
        }
        slash[slash == dir] = 0;
        snprintf(name, sizeof(name), ".files-%d.tmp", (int)getpid());
        if(fileop_join(dir, name, temp, sizeof(temp)) < 0) return -1;
        if(renameat2(AT_FDCWD, from, AT_FDCWD, temp, RENAME_NOREPLACE) < 0) return -1;
        if(renameat2(AT_FDCWD, temp, AT_FDCWD, to, RENAME_NOREPLACE) == 0) return 0;
        int error = errno;
        renameat2(AT_FDCWD, temp, AT_FDCWD, from, RENAME_NOREPLACE);
        errno = error;
        return -1;
    }
    return renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE);
}
