/*
 * The POSIX file API: open flags, stat, getdents64 / opendir, *at calls, unlink / rmdir /
 * rename, lseek after the end. On the root disk and on /tmp (tmpfs)
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_calls.h>
#include <myos.h>
#include "fstest.h"

static void test_posix_fs_on(char *base) {
    char d[64], a[80], b[80], sub[80], buf[64];
    snprintf(d, sizeof(d), "%s/px.dir", base);
    snprintf(a, sizeof(a), "%s/a.txt", d);
    snprintf(b, sizeof(b), "%s/b.txt", d);
    snprintf(sub, sizeof(sub), "%s/sub", d);
    printf("POSIX files on %s\n", base);
    // Leftovers of an earlier run
    unlink(a);
    unlink(b);
    rmdir(sub);
    rmdir(d);

    check("posix: mkdir, EEXIST again", mkdir(d, 0755) == 0 && mkdir(d, 0755) == -1 && errno == EEXIST);
    int fd = open(a, O_WRONLY | O_CREAT | O_EXCL, 0644);
    check("posix: O_CREAT | O_EXCL creates", fd >= 0 && write(fd, "hello", 5) == 5);
    close(fd);
    check("posix: O_EXCL on an existing file: EEXIST", open(a, O_RDWR | O_CREAT | O_EXCL, 0644) == -1 && errno == EEXIST);
    check("posix: missing file: ENOENT", open(b, O_RDONLY) == -1 && errno == ENOENT);
    check("posix: O_DIRECTORY on a file: ENOTDIR", open(a, O_RDONLY | O_DIRECTORY) == -1 && errno == ENOTDIR);
    snprintf(buf, sizeof(buf), "%s/", a);
    check("posix: a file with '/' after it: ENOTDIR", open(buf, O_RDONLY) == -1 && errno == ENOTDIR);
    check("posix: a directory for writing: EISDIR", open(d, O_WRONLY) == -1 && errno == EISDIR);
    check("posix: bad access mode: EINVAL", open(a, O_ACCMODE) == -1 && errno == EINVAL);

    fd = open(a, O_WRONLY | O_APPEND);
    check("posix: O_APPEND writes at the end", fd >= 0 && lseek(fd, 0, SEEK_SET) == 0 && write(fd, "!", 1) == 1 &&
          (fcntl(fd, F_GETFL) & (O_APPEND | O_ACCMODE)) == (O_APPEND | O_WRONLY));
    close(fd);
    check("posix: read back", read_all(a, buf, sizeof(buf)) == 6 && strncmp(buf, "hello!", 6) == 0);
    fd = open(a, O_RDWR);
    check("posix: a write in the middle changes only that", lseek(fd, 1, SEEK_SET) == 1 && write(fd, "EL", 2) == 2 &&
          pwrite(fd, "O", 1, 4) == 1 && file_is(a, "hELlO!"));
    close(fd);
    fd = open(a, O_RDWR | O_TRUNC | O_CLOEXEC | O_NONBLOCK);
    check("posix: O_TRUNC, O_CLOEXEC, O_NONBLOCK", fd >= 0 && lseek(fd, 0, SEEK_END) == 0 &&
          fcntl(fd, F_GETFD) == FD_CLOEXEC && (fcntl(fd, F_GETFL) & O_NONBLOCK));
    // A write after the end: the gap reads as zeros
    check("posix: lseek after the end", lseek(fd, 10, SEEK_SET) == 10 && write(fd, "x", 1) == 1 &&
          lseek(fd, 0, SEEK_END) == 11);
    struct stat st, st2;
    memset(buf, 1, sizeof(buf));
    int zeros = lseek(fd, 0, SEEK_SET) == 0 && read(fd, buf, 11) == 11 && buf[10] == 'x';
    for(int i = 0; i < 10; i++)
        zeros &= buf[i] == 0;
    check("posix: the gap is zeros", zeros);
    check("posix: lseek to a negative position: EINVAL", lseek(fd, -20, SEEK_CUR) == -1 && errno == EINVAL);
    check("posix: fstat of a file", fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 11 &&
          st.st_nlink == 1 && st.st_blocks >= 1 && st.st_mtime > 1600000000L);
    check("posix: stat = fstat", stat(a, &st2) == 0 && st2.st_ino == st.st_ino && st2.st_dev == st.st_dev &&
          st2.st_size == 11 && lstat(a, &st2) == 0 && st2.st_ino == st.st_ino);
    close(fd);
    check("posix: stat of a directory", stat(d, &st) == 0 && S_ISDIR(st.st_mode) && st.st_size == 0);
    check("posix: stat of a missing name: ENOENT", stat(b, &st) == -1 && errno == ENOENT &&
          stat("", &st) == -1 && errno == ENOENT);
    check("posix: access", access(a, F_OK | R_OK | W_OK) == 0 && access(b, F_OK) == -1 && errno == ENOENT);

    // The *at calls relative to an open directory
    int dfd = open(d, O_RDONLY | O_DIRECTORY);
    check("posix: open a directory", dfd >= 0 && fstat(dfd, &st) == 0 && S_ISDIR(st.st_mode));
    check("posix: read of a directory: EISDIR", read(dfd, buf, 1) == -1 && errno == EISDIR);
    check("posix: fstatat", fstatat(dfd, "a.txt", &st2, 0) == 0 && st2.st_size == 11 &&
          fstatat(dfd, "", &st2, AT_EMPTY_PATH) == 0 && S_ISDIR(st2.st_mode));
    check("posix: mkdirat", mkdirat(dfd, "sub", 0755) == 0 && stat(sub, &st2) == 0 && S_ISDIR(st2.st_mode));
    fd = openat(dfd, "b.txt", O_WRONLY | O_CREAT, 0600);
    check("posix: openat creates", fd >= 0 && write(fd, "bb", 2) == 2 && stat(b, &st2) == 0 && st2.st_size == 2);
    close(fd);
    fd = open(a, O_RDONLY);
    check("posix: dirfd of a file: ENOTDIR", openat(fd, "x", O_RDONLY) == -1 && errno == ENOTDIR);
    close(fd);

    // getdents64: ".", "..", then the names with their types
    char dents[512];
    long n = getdents(dfd, (struct dirent *) dents, sizeof(dents));
    int dot = 0, dotdot = 0, fa = 0, fsub = 0, count = 0;
    for(long off = 0; n > 0 && off < n; ) {
        struct dirent *e = (struct dirent *) (dents + off);
        dot += strcmp(e->d_name, ".") == 0 && e->d_type == DT_DIR;
        dotdot += strcmp(e->d_name, "..") == 0 && e->d_type == DT_DIR;
        fa += strcmp(e->d_name, "a.txt") == 0 && e->d_type == DT_REG && e->d_ino == st.st_ino;
        fsub += strcmp(e->d_name, "sub") == 0 && e->d_type == DT_DIR;
        count++;
        off += e->d_reclen;
    }
    check("posix: getdents64", count == 5 && dot == 1 && dotdot == 1 && fsub == 1 &&
          getdents(dfd, (struct dirent *) dents, sizeof(dents)) == 0);
    stat(a, &st);
    check("posix: getdents64 inode numbers", lseek(dfd, 0, SEEK_SET) == 0 && getdents(dfd, (struct dirent *) dents, sizeof(dents)) == n);
    fa = 0;
    for(long off = 0; off < n; off += ((struct dirent *) (dents + off))->d_reclen) {
        struct dirent *e = (struct dirent *) (dents + off);
        fa += strcmp(e->d_name, "a.txt") == 0 && e->d_type == DT_REG && e->d_ino == st.st_ino;
    }
    check("posix: d_ino = st_ino", fa == 1);
    check("posix: getdents64 into a tiny buffer: EINVAL", lseek(dfd, 0, SEEK_SET) == 0 &&
          getdents(dfd, (struct dirent *) dents, 8) == -1 && errno == EINVAL);

    // opendir / readdir / telldir / seekdir
    DIR *dir = opendir(d);
    struct dirent *e;
    long pos = -1;
    int names = 0;
    while(dir && (e = readdir(dir)) != NULL) {
        names++;
        if(strcmp(e->d_name, "sub") == 0)
            pos = telldir(dir);
    }
    check("posix: opendir / readdir", dir && names == 5 && pos > 0);
    if(dir) {
        rewinddir(dir);
        e = readdir(dir);
        check("posix: rewinddir", e && strcmp(e->d_name, ".") == 0);
        closedir(dir);
    }

    // Times: of a file by path and by fd, of a directory; what isn't there to change
    struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_sec = 1000000000}};
    int kept = utimensat(dfd, "a.txt", times, 0) == 0 && stat(a, &st2) == 0 && st2.st_mtime == 1000000000;
    fd = open(a, O_WRONLY);
    times[1].tv_sec = 951782400;    // 2000-02-29
    // (after a write that may still wait for its way to the disk)
    kept = kept && write(fd, "x", 1) == 1 && futimens(fd, times) == 0 && fsync(fd) == 0 && close(fd) == 0 && stat(a, &st2) == 0 && st2.st_mtime == 951782400;
    kept = kept && utimensat(dfd, "sub", times, 0) == 0 && stat(sub, &st2) == 0 && st2.st_mtime == 951782400;
    times[1].tv_nsec = UTIME_OMIT;
    times[0].tv_nsec = 0;
    kept = kept && utimensat(dfd, "a.txt", times, 0) == 0 && stat(a, &st2) == 0 && st2.st_mtime == 951782400;
    check("posix: utimensat, futimens", kept && utimensat(dfd, "a.txt", NULL, 0) == 0 && stat(a, &st2) == 0 &&
          st2.st_mtime >= time(NULL) - 10);
    times[1].tv_nsec = 1000000000;
    check("posix: utimensat: EINVAL, ENOENT, ENOTDIR", utimensat(dfd, "a.txt", times, 0) == -1 && errno == EINVAL &&
          utimensat(dfd, "none", NULL, 0) == -1 && errno == ENOENT &&
          utimensat(dfd, "a.txt/", NULL, 0) == -1 && errno == ENOTDIR);

    // unlink, rmdir, rename
    check("posix: unlink of a directory: EISDIR", unlinkat(dfd, "sub", 0) == -1 && errno == EISDIR);
    check("posix: rmdir of a file: ENOTDIR", rmdir(a) == -1 && errno == ENOTDIR);
    check("posix: rmdir of a non-empty directory: ENOTEMPTY", rmdir(d) == -1 && errno == ENOTEMPTY);
    check("posix: rename over an existing file", rename(b, a) == 0 && stat(b, &st2) == -1 && errno == ENOENT &&
          read_all(a, buf, sizeof(buf)) == 2 && strncmp(buf, "bb", 2) == 0);
    check("posix: rename NOREPLACE: EEXIST", write_file(b, "b2") &&
          renameat2(AT_FDCWD, b, AT_FDCWD, a, RENAME_NOREPLACE) == -1 && errno == EEXIST);
    check("posix: rename a file over a directory: EISDIR", rename(b, sub) == -1 && errno == EISDIR);
    check("posix: rename a directory into itself: EINVAL", renameat(dfd, "sub", dfd, "sub/x") == -1 && errno == EINVAL);
    char moved[96];
    snprintf(moved, sizeof(moved), "%s/b-long name.text", sub);
    check("posix: rename into a subdirectory (long name)", rename(b, moved) == 0 &&
          read_all(moved, buf, sizeof(buf)) == 2 && strncmp(buf, "b2", 2) == 0);
    char sub2[80];
    snprintf(sub2, sizeof(sub2), "%s/sub2", base);
    rmdir(sub2);
    check("posix: rename a directory with a file in it", rename(sub, sub2) == 0 &&
          chdir(sub2) == 0 && read_all("b-long name.text", buf, sizeof(buf)) == 2 && chdir("..") == 0);
    snprintf(moved, sizeof(moved), "%s/b-long name.text", sub2);
    check("posix: rename across filesystems: EXDEV", rename(moved, "/proc/x") == -1 && errno == EXDEV);
    check("posix: unlink, rmdir", unlink(moved) == 0 && rmdir(sub2) == 0 && unlinkat(dfd, "a.txt", 0) == 0 &&
          unlinkat(AT_FDCWD, d, AT_REMOVEDIR) == 0 && stat(d, &st) == -1);
    // d was still open: a new directory with its name is another one
    mkdir(d, 0755);
    check("posix: a deleted open directory has no entries", syscall(SYS_GETDENTS64, dfd, buf, sizeof(buf)) == -1 &&
          errno == ENOENT && fstat(dfd, &st) == 0 && rmdir(d) == 0);
    close(dfd);
}

// One long write to a disk: the filesystem answers others before it ends, so they
// see the file grow
static void test_long_write(void) {
    enum { HEAD = 100, SIZE = 2 << 20 };
    uint8_t *data = malloc(SIZE), *back = malloc(SIZE);
    for(int i = 0; data && i < SIZE; i++)
        data[i] = (uint8_t) (i ^ i >> 9);
    int fd = open("long.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    int ok = data && back && fd >= 0 && write(fd, data, HEAD) == HEAD;
    pid_t pid = ok ? fork() : -1;
    if(pid == 0)
        _exit(write(fd, data + HEAD, SIZE - HEAD) == SIZE - HEAD ? 0 : 1);
    int status = -1, between = 0;
    struct stat st;
    while(pid > 0 && waitpid(pid, &status, WNOHANG) == 0) {
        between += stat("long.bin", &st) == 0 && st.st_size > HEAD && st.st_size < SIZE;
        msleep(1);
    }
    check("a long write lets others use the disk", status == 0 && between > 0);
    check("a long write: the contents", ok && pread(fd, back, SIZE, 0) == SIZE && memcmp(data, back, SIZE) == 0);
    close(fd);
    unlink("long.bin");
    free(data);
    free(back);
}

// Symbolic and hard links, permissions: only on a root with ext4
void test_links(void) {
    char buf[64];
    struct stat st, st2;
    mkdir("/links", 0755);
    if(symlink("a", "/links/l") != 0) {
        check("links: EPERM where there are none (FAT)", errno == EPERM && rmdir("/links") == 0);
        return;
    }
    check("links: readlink, lstat", readlink("/links/l", buf, sizeof(buf)) == 1 && buf[0] == 'a' &&
          lstat("/links/l", &st) == 0 && S_ISLNK(st.st_mode) && st.st_size == 1);
    check("links: a link to nothing", stat("/links/l", &st) == -1 && errno == ENOENT &&
          open("/links/l", O_WRONLY | O_CREAT | O_EXCL, 0600) == -1 && errno == EEXIST);
    check("links: a file is made where it leads", write_file("/links/l", "xyz") && lstat("/links/a", &st) == 0 &&
          S_ISREG(st.st_mode) && st.st_size == 3 && stat("/links/l", &st2) == 0 && st2.st_ino == st.st_ino);
    check("links: O_NOFOLLOW: ELOOP", open("/links/l", O_RDONLY | O_NOFOLLOW) == -1 && errno == ELOOP);
    // Relative with "..", absolute, one through another, a directory on the way
    check("links: on the way", mkdir("/links/d", 0755) == 0 && symlink("../links/d", "/links/up") == 0 &&
          symlink("/links/up", "/links/abs") == 0 && write_file("/links/abs/f", "12") &&
          stat("/links/d/f", &st) == 0 && st.st_size == 2);
    check("links: the directory of a link", chdir("/links/abs") == 0 && getcwd(buf, sizeof(buf)) &&
          strcmp(buf, "/links/d") == 0 && chdir("/") == 0);
    check("links: a loop: ELOOP", symlink("two", "/links/one") == 0 && symlink("one", "/links/two") == 0 &&
          open("/links/one", O_RDONLY) == -1 && errno == ELOOP);
    check("links: a second name", link("/links/a", "/links/d/a2") == 0 && stat("/links/d/a2", &st) == 0 &&
          st.st_nlink == 2 && st.st_ino == st2.st_ino && link("/links/a", "/links/d/a2") == -1 && errno == EEXIST);
    check("links: rename and unlink the link itself", rename("/links/l", "/links/l2") == 0 &&
          unlink("/links/l2") == 0 && unlink("/links/a") == 0 && read_all("/links/d/a2", buf, sizeof(buf)) == 3 &&
          stat("/links/d/a2", &st) == 0 && st.st_nlink == 1);
    int fd = open("/links/d/m", O_WRONLY | O_CREAT, 0666);
    check("links: permissions are kept", fd >= 0 && fstat(fd, &st) == 0 && (st.st_mode & 07777) == 0644 &&
          fchmod(fd, 0600) == 0 && chmod("/links/abs/a2", 0751) == 0 && stat("/links/d/m", &st) == 0 &&
          (st.st_mode & 07777) == 0600 && stat("/links/d/a2", &st2) == 0 && (st2.st_mode & 07777) == 0751);
    check("links: fsync", write(fd, "x", 1) == 1 && fsync(fd) == 0);
    close(fd);
    static const char *const names[] = {"d/m", "d/a2", "d/f", "abs", "up", "one", "two"};
    int left = 0;
    for(int i = 0; i < 7; i++) {
        snprintf(buf, sizeof(buf), "/links/%s", names[i]);
        left += unlink(buf) != 0;
    }
    check("links: nothing is left", left == 0 && rmdir("/links/d") == 0 && rmdir("/links") == 0);
}

void test_posix_files(void) {
    char cwd[256];
    if(getcwd(cwd, sizeof(cwd)))
        test_posix_fs_on(cwd);
    test_long_write();
    test_posix_fs_on("/tmp");

    // A tmpfs file renamed while open keeps working
    int fd = open("/tmp/px1", O_RDWR | O_CREAT | O_TRUNC, 0600);
    char buf[8];
    check("posix: tmpfs rename of an open file", fd >= 0 && rename("/tmp/px1", "/tmp/px2") == 0 &&
          write(fd, "ok", 2) == 2 && read_all("/tmp/px2", buf, sizeof(buf)) == 2);
    close(fd);
    unlink("/tmp/px2");
    check("posix: truncate", write_file("/tmp/px3", "123456") && truncate("/tmp/px3", 2) == 0 &&
          read_all("/tmp/px3", buf, sizeof(buf)) == 2 && unlink("/tmp/px3") == 0);

    // Types of the special files
    struct stat st;
    int p[2];
    check("posix: /dev/null is a character device", stat("/dev/null", &st) == 0 && S_ISCHR(st.st_mode));
    check("posix: a pipe is a FIFO", pipe(p) == 0 && fstat(p[0], &st) == 0 && S_ISFIFO(st.st_mode));
    close(p[0]);
    close(p[1]);
    int sv[2];
    check("posix: a socket is S_IFSOCK", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 && fstat(sv[0], &st) == 0 &&
          S_ISSOCK(st.st_mode));
    close(sv[0]);
    close(sv[1]);
    struct stat a, b;
    check("posix: /proc files are read only", stat("/proc/meminfo", &st) == 0 && S_ISREG(st.st_mode) &&
          !(st.st_mode & 0222) && access("/proc/meminfo", W_OK) == -1);
    check("posix: st_dev differs between mounts", stat("/tmp", &a) == 0 && stat("/proc", &b) == 0 && a.st_dev != b.st_dev);

    // /mnt can be opened and listed; fchdir
    DIR *d = opendir("/mnt");
    check("posix: opendir(\"/mnt\")", d != NULL);
    if(d)
        closedir(d);
    fd = open("/proc", O_RDONLY | O_DIRECTORY);
    char now[256];
    check("posix: fchdir", fd >= 0 && fchdir(fd) == 0 && getcwd(now, sizeof(now)) && strcmp(now, "/proc") == 0 &&
          chdir(cwd) == 0);
    close(fd);
    check("posix: fsync", (fd = open("/dev/null", O_WRONLY)) >= 0 && fsync(fd) == 0 && fdatasync(fd) == 0);
    close(fd);
    check("posix: remove a file and a directory", write_file("/tmp/px4", "12345") && remove("/tmp/px4") == 0 && mkdir("/tmp/px5", 0700) == 0 &&
          remove("/tmp/px5") == 0);
}
