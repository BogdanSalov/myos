/* Copying, moving, deleting and measuring files (fileops.h) */
#include "fileops.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

int fileop_fail(fileop_t *op, const char *path) {
    if(!op->error) {
        op->error = errno ? errno : EIO;
        snprintf(op->error_name, sizeof(op->error_name), "%s", base_name(path));
    }
    return -1;
}

int fileop_cancelled(fileop_t *op, const char *path) {
    if(op->cleaning || !__atomic_load_n(&op->cancel, __ATOMIC_RELAXED)) return 0;
    errno = ECANCELED;
    fileop_fail(op, path);
    return 1;
}

/* All names in a directory, each with its 0, an empty one at the end. Read
 * before anything in it changes: a removed entry would shift the others. */
char *fileop_read_names(const char *path) {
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
    if(fileop_cancelled(op, w->s)) return -1;
    if(lstat(w->s, &st) < 0) return fileop_fail(op, w->s);
    if(!S_ISDIR(st.st_mode)) {
        if(unlink(w->s) < 0) return fileop_fail(op, w->s);
        return 0;
    }
    if(st.st_dev != dev) {
        errno = EBUSY;
        return fileop_fail(op, w->s);
    }
    char *names = fileop_read_names(w->s);
    if(!names) return fileop_fail(op, w->s);
    int r = 0;
    for(char *name = names; *name && r == 0; name += strlen(name) + 1) {
        size_t old;
        if(walk_down(w, name, &old) < 0) {
            r = fileop_fail(op, w->s);
            break;
        }
        r = remove_tree(op, w, dev);
        walk_up(w, old);
    }
    free(names);
    if(r == 0 && rmdir(w->s) < 0) r = fileop_fail(op, w->s);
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
        return fileop_fail(op, path);
    }
    slash[slash == parent] = 0;
    if(stat(parent, &st) < 0) return fileop_fail(op, path);
    return remove_tree(op, &w, st.st_dev);
}

void fileop_clean_up(fileop_t *op, const char *path) {
    op->cleaning = 1;
    remove_path(op, path);
    op->cleaning = 0;
}

static int copy_file(fileop_t *op, const char *from, const char *to, mode_t mode) {
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if(in < 0) return fileop_fail(op, from);
    int out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode & 0777);
    if(out < 0) {
        fileop_fail(op, from);
        close(in);
        return -1;
    }
    int r = 0;
    for(;;) {
        if(fileop_cancelled(op, from)) {
            r = -1;
            break;
        }
        ssize_t n = read(in, op->buffer, FILEOP_BUFFER);
        if(n < 0) r = fileop_fail(op, from);
        if(n <= 0) break;
        for(ssize_t done = 0; done < n && r == 0; ) {
            ssize_t w = write(out, op->buffer + done, (size_t)(n - done));
            if(w <= 0) {
                if(w == 0) errno = ENOSPC;
                r = fileop_fail(op, from);
            } else {
                done += w;
            }
        }
        if(r < 0) break;
        __atomic_fetch_add(&op->bytes, (uint64_t)n, __ATOMIC_RELAXED);
    }
    close(in);
    if(close(out) < 0 && r == 0) r = fileop_fail(op, from);
    if(r < 0) unlink(to);
    return r;
}

/* from to a path where nothing is yet. On failure nothing stays there. */
static int copy_tree(fileop_t *op, walk_t *from, walk_t *to) {
    struct stat st;
    if(fileop_cancelled(op, from->s)) return -1;
    if(lstat(from->s, &st) < 0) return fileop_fail(op, from->s);
    if(S_ISLNK(st.st_mode)) {
        char target[FILEOP_PATH];
        ssize_t n = readlink(from->s, target, sizeof(target) - 1);
        if(n < 0) return fileop_fail(op, from->s);
        target[n] = 0;
        return symlink(target, to->s) < 0 ? fileop_fail(op, from->s) : 0;
    }
    if(S_ISREG(st.st_mode)) {
        if(copy_file(op, from->s, to->s, st.st_mode) < 0) return -1;
        __atomic_fetch_add(&op->files, 1, __ATOMIC_RELAXED);
        return 0;
    }
    if(!S_ISDIR(st.st_mode)) {
        errno = ENOTSUP;    /* Devices have no contents of their own. */
        return fileop_fail(op, from->s);
    }
    char *names = fileop_read_names(from->s);
    if(!names) return fileop_fail(op, from->s);
    if(mkdir(to->s, (st.st_mode & 0777) | 0700) < 0) {
        fileop_fail(op, from->s);
        free(names);
        return -1;
    }
    int r = 0;
    for(char *name = names; *name && r == 0; name += strlen(name) + 1) {
        size_t old_from, old_to;
        if(walk_down(from, name, &old_from) < 0) {
            r = fileop_fail(op, name);
        } else {
            if(walk_down(to, name, &old_to) < 0) {
                r = fileop_fail(op, name);
            } else {
                r = copy_tree(op, from, to);
                walk_up(to, old_to);
            }
            walk_up(from, old_from);
        }
    }
    free(names);
    __atomic_fetch_add(&op->folders, 1, __ATOMIC_RELAXED);
    if(r < 0) fileop_clean_up(op, to->s);
    return r;
}

/* What is mounted inside is not counted. */
static int measure_tree(fileop_t *op, walk_t *w, dev_t dev) {
    struct stat st;
    if(fileop_cancelled(op, w->s)) return -1;
    if(lstat(w->s, &st) < 0) return fileop_fail(op, w->s);
    if(!S_ISDIR(st.st_mode)) {
        __atomic_fetch_add(&op->files, 1, __ATOMIC_RELAXED);
        if(S_ISREG(st.st_mode))
            __atomic_fetch_add(&op->bytes, (uint64_t)st.st_size, __ATOMIC_RELAXED);
        return 0;
    }
    if(st.st_dev != dev) return 0;
    __atomic_fetch_add(&op->folders, 1, __ATOMIC_RELAXED);
    char *names = fileop_read_names(w->s);
    if(!names) return fileop_fail(op, w->s);
    for(char *name = names; *name; name += strlen(name) + 1) {
        size_t old;
        if(fileop_cancelled(op, w->s)) break;
        /* A folder closed to this user doesn't end the count of the others. */
        if(walk_down(w, name, &old) < 0) {
            fileop_fail(op, name);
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
        if(errno != EXDEV) return fileop_fail(op, source);
    }
    snprintf(from.s, sizeof(from.s), "%s", source);
    snprintf(to.s, sizeof(to.s), "%s", target);
    if(replacing) {
        /* The old file stays until the new one is complete. */
        char temp[64];
        snprintf(temp, sizeof(temp), ".files-%d.tmp", (int)getpid());
        if(fileop_join(op->dest, temp, to.s, sizeof(to.s)) < 0) return fileop_fail(op, source);
    }
    if(copy_tree(op, &from, &to) < 0) return -1;
    if(replacing && rename(to.s, target) < 0) {
        fileop_fail(op, source);
        fileop_clean_up(op, to.s);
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
    if(lstat(source, &st) < 0) return fileop_fail(op, source);
    if(S_ISDIR(st.st_mode) && inside(op->dest, &st)) {
        errno = ELOOP;
        return fileop_fail(op, source);
    }
    if(fileop_join(op->dest, name, target, sizeof(target)) < 0) return fileop_fail(op, source);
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
            return fileop_fail(op, source);
    }
    if(transfer(op, source, target, replacing) < 0) return -1;
    strcpy(op->last, name);
    return 0;
}

static void *work(void *arg) {
    fileop_t *op = arg;
    op->buffer = malloc(FILEOP_BUFFER);
    if(!op->buffer) {
        errno = ENOMEM;
        fileop_fail(op, op->paths);
    }
    for(const char *p = op->paths; *p && !op->error; p += strlen(p) + 1) {
        if(op->kind == FILEOP_DELETE) {
            remove_path(op, p);
        } else if(op->kind == FILEOP_MEASURE) {
            walk_t w;
            struct stat st;
            snprintf(w.s, sizeof(w.s), "%s", p);
            if(lstat(p, &st) < 0) fileop_fail(op, p);
            else measure_tree(op, &w, st.st_dev);
        } else if(op->step) {
            op->step(op, p);
        } else {
            put_into_dest(op, p);
        }
    }
    free(op->buffer);
    __atomic_store_n(&op->finished, 1, __ATOMIC_RELEASE);
    return NULL;
}

static int start(fileop_t *op, int kind, fileop_step_t step, const char *paths, const char *dest, int replace) {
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
    op->step = step;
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

int fileop_start(fileop_t *op, fileop_kind_t kind, const char *paths, const char *dest, int replace) {
    return start(op, kind, NULL, paths, dest, replace);
}

int fileop_start_step(fileop_t *op, int kind, fileop_step_t step, const char *paths, const char *dest) {
    return start(op, kind, step, paths, dest, 0);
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
