/*
 * Files: the POSIX file calls on the root disk and on tmpfs, links, mounts, /proc and /dev,
 * pipes, descriptors and poll
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <myos.h>
#include "fstest.h"

// One vnode per file, whoever opened it; /proc
static void test_vfs(void) {
    remove("vfs.tmp");
    FILE *a = fopen("vfs.tmp", "w");
    FILE *b = fopen("vfs.tmp", "r");
    fputs("0123456789", a);
    fflush(a);
    check("two opens share the size", a && b && fsize(b) == 10);
    char buf[16];
    memset(buf, 0, sizeof(buf));
    check("and the data", b && fread(buf, 1, 10, b) == 10 && strcmp(buf, "0123456789") == 0);
    // FAT refuses it, elsewhere (ext4) the data stays until the last close
    int gone = remove("vfs.tmp") == 0;
    check("an open file can't be removed, or keeps its data", !gone || (fseek(b, 0, SEEK_SET) == 0 &&
          fread(buf, 1, 10, b) == 10 && access("vfs.tmp", F_OK) != 0));
    fclose(a);
    fclose(b);
    check("a closed one can", gone || remove("vfs.tmp") == 0);

    static char text[1024], path[64];
    FILE *f = fopen("/proc/meminfo", "r");
    int n = f ? (int) fread(text, 1, sizeof(text) - 1, f) : 0;
    text[n] = 0;
    check("/proc/meminfo", n > 0 && strncmp(text, "MemInstalled:", 13) == 0 && fsize(f) == n);
    if(f)
        fclose(f);
    snprintf(path, sizeof(path), "/proc/%d/status", getpid());
    f = fopen(path, "r");
    n = f ? (int) fread(text, 1, sizeof(text) - 1, f) : 0;
    text[n] = 0;
    snprintf(path, sizeof(path), "Name:           %s\n", test_name);
    check("/proc/<pid>/status", n > 0 && strstr(text, path));
    if(f)
        fclose(f);
    f = fopen("/proc/self/status", "r");
    char line[64];
    snprintf(path, sizeof(path), "Pid:            %d\n", getpid());
    int found = 0;
    while(f && fgets(line, sizeof(line), f))
        if(strcmp(line, path) == 0)
            found = 1;
    check("/proc/self", found);
    if(f)
        fclose(f);
    check("/proc is read only", fopen("/proc/version", "w") == NULL && fopen("/proc/new", "w") == NULL &&
          mkdir("/proc/d", 0755) != 0 && remove("/proc/version") != 0);
    check("missing process", fopen("/proc/99999/status", "r") == NULL && path_type("/proc/99999") == STAT_NONE);
    check("/proc is a directory", path_type("/proc") == STAT_DIR && path_type("/proc/self") == STAT_DIR);
}

// One tree: the root, the mount points, mount and umount, the kernel log
static void test_mounts(void) {
    check("/ is a directory", path_type("/") == STAT_DIR);
    check("/mnt is a directory", path_type("/mnt") == STAT_DIR);
    static char text[4096];
    FILE *f = fopen("/proc/mounts", "r");
    int n = f ? (int) fread(text, 1, sizeof(text) - 1, f) : 0;
    text[n] = 0;
    if(f)
        fclose(f);
    check("/proc/mounts lists /", strstr(text, " / ") && strstr(text, " /proc "));
    // / lists the mount points with its own entries
    int proc = 0, dev = 0;
    DIR *rd = opendir("/");
    struct dirent *e;
    while(rd && (e = readdir(rd)) != NULL) {
        proc += strcmp(e->d_name, "proc") == 0;
        dev += strcmp(e->d_name, "dev") == 0;
    }
    if(rd)
        closedir(rd);
    check("/ lists proc and dev once", proc == 1 && dev == 1);

    // A tmpfs on a new mount point
    check("mount tmpfs /mnt/fstest", mount("tmpfs", "/mnt/fstest", "tmpfs", 0, NULL) == 0);
    check("mount twice refused", mount("tmpfs", "/mnt/fstest", "tmpfs", 0, NULL) == -1 && errno == EBUSY);
    FILE *w = fopen("/mnt/fstest/x.txt", "w");
    if(w) {
        fputs("tmp", w);
        fclose(w);
    }
    check("file on the new mount", path_type("/mnt/fstest/x.txt") == STAT_FILE);
    int fd = open("/mnt/fstest/x.txt", O_RDONLY);
    check("umount with an open file refused", umount("/mnt/fstest") == -1 && errno == EBUSY);
    if(fd >= 0)
        close(fd);
    check("umount", umount("/mnt/fstest") == 0);
    check("gone after umount", path_type("/mnt/fstest/x.txt") <= STAT_NONE && path_type("/mnt/fstest") <= STAT_NONE);
    check("umount / refused", umount("/") == -1);
    check("mount of a missing disk refused", mount("nodisk", "/mnt/x", "fat", 0, NULL) == -1 && errno == ENODEV);

    // Kernel log
    f = fopen("/proc/kmsg", "r");
    n = f ? (int) fread(text, 1, sizeof(text) - 1, f) : 0;
    text[n] = 0;
    if(f)
        fclose(f);
    check("/proc/kmsg", n > 0 && text[0] == '<' && strstr(text, "MyOS"));
}

const test_group_t test_groups[] = {
    { "vfs", test_vfs, 0 },
    { "mounts", test_mounts, 0 },
    { "posix", test_posix_files, 0 },
    { "links", test_links, 0 },
    { "io", test_io, 1 },
    { "vectors", test_vectors, 0 },
    { "poll", test_poll, 0 },
    { 0 }
};

const test_mode_t test_modes[] = {
    { "flood", mode_flood },
    { "execfds", mode_execfds },
    { 0 }
};
