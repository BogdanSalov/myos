/* Archives of the file manager: made and unpacked in the thread of a fileop (archives.h) */
#include "archives.h"
#include <archive.h>
#include <archive_entry.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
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

int archives_match(const char *name) {
    return archive_suffix(name) != NULL;
}

static int archive_fail(fileop_t *op, struct archive *a, const char *path) {
    int error = archive_errno(a);
    if(!op->error) {
        const char *detail = archive_error_string(a);
        if(detail) snprintf(op->detail, sizeof(op->detail), "%s", detail);
    }
    errno = error > 0 ? error : EBADMSG;
    return fileop_fail(op, path);
}

static int archive_write_all(fileop_t *op, struct archive *a, int fd, const char *path) {
    for(;;) {
        if(fileop_cancelled(op, path)) return -1;
        ssize_t n = read(fd, op->buffer, FILEOP_BUFFER);
        if(n < 0 && errno == EINTR) continue;
        if(n < 0) return fileop_fail(op, path);
        if(!n) return 0;
        for(ssize_t at = 0; at < n;) {
            if(fileop_cancelled(op, path)) return -1;
            la_ssize_t count = archive_write_data(a, op->buffer + at, (size_t)(n - at));
            if(count < 0) return archive_fail(op, a, path);
            if(!count) {
                errno = EIO;
                return fileop_fail(op, path);
            }
            at += count;
            __atomic_fetch_add(&op->bytes, (uint64_t)count, __ATOMIC_RELAXED);
        }
    }
}

static int archive_add_tree(fileop_t *op, struct archive *a, const char *path,
                            const char *name, dev_t dev, unsigned depth) {
    struct stat st;
    if(fileop_cancelled(op, path)) return -1;
    if(depth > 64) { errno = ENAMETOOLONG; return fileop_fail(op, path); }
    if(lstat(path, &st) < 0) return fileop_fail(op, path);
    if(st.st_dev != dev || (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))) {
        errno = ENOTSUP;
        return fileop_fail(op, path);
    }
    struct archive_entry *entry = archive_entry_new();
    if(!entry) { errno = ENOMEM; return fileop_fail(op, path); }
    archive_entry_set_pathname(entry, name);
    archive_entry_set_filetype(entry, S_ISDIR(st.st_mode) ? AE_IFDIR : AE_IFREG);
    archive_entry_set_perm(entry, st.st_mode & 0777);
    archive_entry_set_mtime(entry, st.st_mtime, 0);
    archive_entry_set_size(entry, S_ISDIR(st.st_mode) ? 0 : st.st_size);
    int fd = -1, r = 0;
    if(S_ISREG(st.st_mode)) {
        struct stat actual;
        fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if(fd < 0) r = fileop_fail(op, path);
        else if(fstat(fd, &actual) < 0) r = fileop_fail(op, path);
        else if(!S_ISREG(actual.st_mode) || actual.st_dev != st.st_dev ||
                actual.st_ino != st.st_ino || actual.st_size != st.st_size) {
            errno = EIO; r = fileop_fail(op, path);
        }
    }
    if(!r && archive_write_header(a, entry) != ARCHIVE_OK)
        r = archive_fail(op, a, path);
    if(!r && fd >= 0) {
        uint64_t before = __atomic_load_n(&op->bytes, __ATOMIC_RELAXED);
        r = archive_write_all(op, a, fd, path);
        if(!r && __atomic_load_n(&op->bytes, __ATOMIC_RELAXED) - before != (uint64_t)st.st_size) {
            errno = EIO; r = fileop_fail(op, path);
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
    char *names = fileop_read_names(path);
    if(!names) return fileop_fail(op, path);
    for(const char *p = names; *p && !r; p += strlen(p) + 1) {
        char child[FILEOP_PATH], member[FILEOP_PATH];
        if(fileop_join(path, p, child, sizeof(child)) < 0 ||
           fileop_join(name, p, member, sizeof(member)) < 0)
            r = fileop_fail(op, path);
        else
            r = archive_add_tree(op, a, child, member, dev, depth + 1);
    }
    free(names);
    if(!r) __atomic_fetch_add(&op->folders, 1, __ATOMIC_RELAXED);
    return r;
}

static int archive_create(fileop_t *op, const char *source, const char *temp, int fd) {
    struct stat st;
    if(lstat(source, &st) < 0) return fileop_fail(op, source);
    int raw = op->kind == ARCHIVE_GZIP || op->kind == ARCHIVE_ZSTD ||
              op->kind == ARCHIVE_XZ || op->kind == ARCHIVE_BZIP2;
    if(raw && !S_ISREG(st.st_mode)) { errno = ENOTSUP; return fileop_fail(op, source); }
    struct archive *a = archive_write_new();
    if(!a) { errno = ENOMEM; return fileop_fail(op, source); }
    int result = op->kind == ARCHIVE_ZIP ? archive_write_set_format_zip(a) :
                 op->kind == ARCHIVE_7Z ? archive_write_set_format_7zip(a) :
                 raw ? archive_write_set_format_raw(a) : archive_write_set_format_pax_restricted(a);
    int r = result == ARCHIVE_OK ? 0 : archive_fail(op, a, source);
    if(!r && (op->kind == ARCHIVE_GZIP || op->kind == ARCHIVE_TARGZ))
        result = archive_write_add_filter_gzip(a);
    else if(!r && (op->kind == ARCHIVE_ZSTD || op->kind == ARCHIVE_TARZST))
        result = archive_write_add_filter_zstd(a);
    else if(!r && (op->kind == ARCHIVE_XZ || op->kind == ARCHIVE_TARXZ))
        result = archive_write_add_filter_xz(a);
    else if(!r && (op->kind == ARCHIVE_BZIP2 || op->kind == ARCHIVE_TARBZ2))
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
        if(fileop_cancelled(op, path)) return -1;
        la_ssize_t n = archive_read_data(a, op->buffer, FILEOP_BUFFER);
        if(n < 0) return archive_fail(op, a, path);
        if(!n) return 0;
        for(la_ssize_t done = 0; done < n;) {
            if(fileop_cancelled(op, path)) return -1;
            ssize_t w = write(fd, op->buffer + done, (size_t)(n - done));
            if(w < 0 && errno == EINTR) continue;
            if(w <= 0) {
                if(!w) errno = ENOSPC;
                return fileop_fail(op, path);
            }
            done += w;
            __atomic_fetch_add(&op->bytes, (uint64_t)w, __ATOMIC_RELAXED);
        }
    }
}

static int archive_extract(fileop_t *op, const char *source, int output,
                           int raw, const char *suffix) {
    int fd = open(source, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if(fd < 0) return fileop_fail(op, source);
    struct stat st;
    if(fstat(fd, &st) < 0) { int e = errno; close(fd); errno = e; return fileop_fail(op, source); }
    if(!S_ISREG(st.st_mode)) { close(fd); errno = ENOTSUP; return fileop_fail(op, source); }
    struct archive *a = archive_read_new();
    if(!a) { close(fd); errno = ENOMEM; return fileop_fail(op, source); }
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
       archive_read_open_fd(a, fd, FILEOP_BUFFER) != ARCHIVE_OK) {
        r = archive_fail(op, a, source);
    }
    if(!r && raw) {
        int filter = strcmp(suffix, ".gz") == 0 ? ARCHIVE_FILTER_GZIP :
                     strcmp(suffix, ".xz") == 0 ? ARCHIVE_FILTER_XZ :
                     strcmp(suffix, ".bz2") == 0 ? ARCHIVE_FILTER_BZIP2 : ARCHIVE_FILTER_ZSTD;
        if(archive_filter_code(a, 0) != filter) {
            errno = EBADMSG;
            r = fileop_fail(op, source);
        }
    }
    struct archive_entry *entry;
    unsigned entries = 0;
    while(!r) {
        if(fileop_cancelled(op, source)) { r = -1; break; }
        int ret = archive_read_next_header(a, &entry);
        if(ret == ARCHIVE_EOF) break;
        if(ret != ARCHIVE_OK) { r = archive_fail(op, a, source); break; }
        if(raw) {
            if(entries++) { errno = EBADMSG; r = fileop_fail(op, source); break; }
            r = archive_read_to_fd(op, a, output, source);
            continue;
        }
        mode_t type = archive_entry_filetype(entry);
        if(archive_entry_symlink(entry) || archive_entry_hardlink(entry) ||
           (type != AE_IFDIR && type != AE_IFREG)) {
            errno = ENOTSUP;
            r = fileop_fail(op, source);
            break;
        }
        int member = archive_member_fd(output, archive_entry_pathname(entry), type == AE_IFDIR);
        if(member < 0) { r = fileop_fail(op, source); break; }
        if(type == AE_IFREG) {
            r = archive_read_to_fd(op, a, member, source);
            if(!r) __atomic_fetch_add(&op->files, 1, __ATOMIC_RELAXED);
        } else {
            if(archive_read_data_skip(a) != ARCHIVE_OK) r = archive_fail(op, a, source);
            if(!r) __atomic_fetch_add(&op->folders, 1, __ATOMIC_RELAXED);
        }
        if(close(member) < 0 && !r) r = fileop_fail(op, source);
    }
    if(!r && raw && entries != 1) { errno = EBADMSG; r = fileop_fail(op, source); }
    if(archive_read_close(a) != ARCHIVE_OK && !r) r = archive_fail(op, a, source);
    archive_read_free(a);
    close(fd);
    return r;
}

static int archive_operation(fileop_t *op, const char *source) {
    const char *base = base_name(source);
    const char *suffix = NULL;
    char wanted[256], name[256], target[FILEOP_PATH], temp[FILEOP_PATH];
    int extract = op->kind == ARCHIVE_EXTRACT;
    int raw = 0, directory = 0, n;
    if(fileop_cancelled(op, source)) return -1;
    if(extract) {
        suffix = archive_suffix(base);
        if(!suffix) { errno = ENOTSUP; return fileop_fail(op, source); }
        raw = strcmp(suffix, ".gz") == 0 || strcmp(suffix, ".zst") == 0 ||
              strcmp(suffix, ".xz") == 0 || strcmp(suffix, ".bz2") == 0;
        directory = !raw;
        n = snprintf(wanted, sizeof(wanted), "%.*s", (int)(strlen(base) - strlen(suffix)), base);
    } else {
        switch(op->kind) {
            case ARCHIVE_ZIP: suffix = ".zip"; break;
            case ARCHIVE_TAR: suffix = ".tar"; break;
            case ARCHIVE_TARGZ: suffix = ".tar.gz"; break;
            case ARCHIVE_TARZST: suffix = ".tar.zst"; break;
            case ARCHIVE_GZIP: suffix = ".gz"; break;
            case ARCHIVE_ZSTD: suffix = ".zst"; break;
            case ARCHIVE_TARXZ: suffix = ".tar.xz"; break;
            case ARCHIVE_TARBZ2: suffix = ".tar.bz2"; break;
            case ARCHIVE_7Z: suffix = ".7z"; break;
            case ARCHIVE_XZ: suffix = ".xz"; break;
            case ARCHIVE_BZIP2: suffix = ".bz2"; break;
            default: errno = EINVAL; return fileop_fail(op, source);
        }
        n = snprintf(wanted, sizeof(wanted), "%s%s", base, suffix);
    }
    if(n <= 0 || (size_t)n >= sizeof(wanted)) { errno = ENAMETOOLONG; return fileop_fail(op, source); }
    /* A name such as '..tar' can otherwise strip down to '.' or '..'. */
    if(strcmp(wanted, ".") == 0 || strcmp(wanted, "..") == 0) {
        errno = EBADMSG; return fileop_fail(op, source);
    }
    /* Treat multi-part archive suffixes as one extension when adding (2). */
    if(!extract) {
        struct stat st;
        int i;
        for(i = 1; i < 10000; i++) {
            n = i == 1 ? snprintf(name, sizeof(name), "%s", wanted) :
                         snprintf(name, sizeof(name), "%s (%d)%s", base, i, suffix);
            if(n < 0 || (size_t)n >= sizeof(name)) { errno = ENAMETOOLONG; return fileop_fail(op, source); }
            if(fileop_join(op->dest, name, target, sizeof(target)) < 0) return fileop_fail(op, source);
            if(lstat(target, &st) < 0) {
                if(errno == ENOENT) break;
                return fileop_fail(op, source);
            }
        }
        if(i == 10000) { errno = EEXIST; return fileop_fail(op, source); }
    } else if(fileop_free_name(op->dest, wanted, directory, name, sizeof(name)) < 0 ||
              fileop_join(op->dest, name, target, sizeof(target)) < 0)
        return fileop_fail(op, source);
    if(fileop_join(op->dest, ".files-archive-XXXXXX", temp, sizeof(temp)) < 0)
        return fileop_fail(op, source);
    int fd;
    if(directory) {
        if(!mkdtemp(temp)) return fileop_fail(op, source);
        fd = open(temp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if(fd < 0) { fileop_fail(op, source); fileop_clean_up(op, temp); return -1; }
    } else {
        fd = mkstemp(temp);
        if(fd < 0) return fileop_fail(op, source);
    }
    int r = extract ? archive_extract(op, source, fd, raw, suffix) :
                      archive_create(op, source, temp, fd);
    /* mkstemp and mkdtemp made it for its owner only. */
    if(!r && fchmod(fd, directory ? 0755 : 0644) < 0) r = fileop_fail(op, source);
    if(close(fd) < 0 && !r) r = fileop_fail(op, source);
    if(!r && fileop_cancelled(op, source)) r = -1;
    if(!r && renameat2(AT_FDCWD, temp, AT_FDCWD, target, RENAME_NOREPLACE) < 0)
        r = fileop_fail(op, source);
    if(r) fileop_clean_up(op, temp);
    else snprintf(op->last, sizeof(op->last), "%s", name);
    return r;
}

int archives_start(fileop_t *op, archive_kind_t kind, const char *paths, const char *dest) {
    return fileop_start_step(op, kind, archive_operation, paths, dest);
}
