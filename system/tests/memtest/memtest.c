/*
 * Memory of programs: mmap, munmap, mprotect, msync, brk, shared memory, bad pointers.
 * "memtest bench" measures brk and mmap (not part of the tests)
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <myos.h>
#include "../common/test.h"

#define MB (1024 * 1024)
#define EXEC_MAP ((void *) 0x200000000000UL)  // far from where mmap places its own

// The areas of /proc/self/maps inside [start, start + len) (the C library and the
// shared libraries have mappings of their own elsewhere)
static int count_maps(void *start, unsigned long len) {
    FILE *f = fopen("/proc/self/maps", "r");
    if(f == NULL)
        return -1;
    unsigned long from = (unsigned long) start, to = from + len;
    char line[256];
    int areas = 0;
    while(fgets(line, sizeof(line), f)) {
        unsigned long lo, hi;
        if(sscanf(line, "%lx-%lx", &lo, &hi) == 2 && lo < to && hi > from)
            areas++;
    }
    fclose(f);
    return areas;
}

// Isolate raw break changes from the parent libc allocator.
static void test_brk(void) {
    int pid = fork();
    if(pid == 0) {
        mx_memory_info_t before, reserved;
        mem_info(&before);
        char *base = raw_sbrk(8 * MB);
        if(base == (void *)-1)
            exit(1);
        mem_info(&reserved);
        volatile char *last = base + 8 * MB - 1;
        int ok = reserved.free_kb + 256 >= before.free_kb && *last == 0;
        *last = 42;
        // First touch by a kernel copy, then shrink and re-reserve.
        int fd[2];
        if(pipe(fd) < 0)
            exit(2);
        ok = ok && write(fd[1], "a", 1) == 1 &&
             read(fd[0], base + MB, 1) == 1 && base[MB] == 'a';
        close(fd[0]);
        close(fd[1]);
        // A child has a heap of its own to grow and to write
        int child = fork();
        if(child == 0) {
            char *more = raw_sbrk(MB);
            exit(more == base + 8 * MB && more[MB - 1] == 0 && *last == 42 && (*last = 1) == 1 ? 0 : 1);
        }
        ok = ok && fork_wait(child) == 0 && *last == 42 && raw_sbrk(0) == base + 8 * MB;
        ok = ok && raw_sbrk(-8 * MB) != (void *)-1 &&
             raw_sbrk(8 * MB) == base && *last == 0 && base[MB] == 0;
        exit(ok ? 0 : 3);
    }
    check("brk: lazy pages, kernel first touch, fork and zero after shrink", pid > 0 && fork_wait(pid) == 0);
}

static void test_mmap(void) {
    mx_memory_info_t s0, s1, s2;
    count_maps(&s0, 1);     // the first use of stdio takes a page that stays taken
    // Anonymous private memory: pages come on the first touch
    mem_info(&s0);
    char *p = mmap(NULL, 8 * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mem_info(&s1);
    check("mmap anonymous 8MB", p != MAP_FAILED && (unsigned long) p >= 0x100000000000UL &&
          ((unsigned long) p & 4095) == 0);
    check("mmap: pages given on the first touch", s0.free_kb - s1.free_kb < 256);
    if(p == MAP_FAILED)
        return;
    int zero = 1;
    for(int i = 0; i < 8 * MB; i += 4096)
        zero &= p[i] == 0;
    check("mmap: anonymous memory is zeroed", zero);
    for(int i = 0; i < 8 * MB; i += 512)
        p[i] = (char) (i >> 9);
    int same = 1;
    for(int i = 0; i < 8 * MB; i += 512)
        same &= p[i] == (char) (i >> 9);
    mem_info(&s2);
    check("mmap: write and read 8MB", same && s0.free_kb - s2.free_kb >= 8 * 1024);
    static char st[1024];
    read_text("/proc/self/status", st, sizeof(st));
    check("/proc/self/maps, status Mapped: the touched pages",
          count_maps(p, 8 * MB) == 1 && number_after(st, "Mapped:") >= 8 * 1024);
    check("munmap", munmap(p, 8 * MB) == 0);
    mem_settled(&s0, &s2);
    check("munmap gives the memory back", nothing_lost(&s0, &s2));
    check("access after munmap: SIGSEGV", in_child(touch_read, p) == 40 + SIGSEGV);
    
    // The two ends of a mapping without its middle: the middle's memory is free,
    // fork copies each end
    mem_settled(&s0, &s0);
    p = mmap(NULL, 8 * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(p, 'm', 8 * MB);
    p[0] = 'a';
    p[8 * MB - 1] = 'z';
    munmap(p + MB, 6 * MB);
    mem_info(&s1);
    check("munmap of the middle gives its memory back", s0.free_kb - s1.free_kb < 3 * 1024);
    int child = fork();
    if(child == 0) {
        int ok = p[0] == 'a' && p[MB - 1] == 'm' && p[7 * MB] == 'm' && p[8 * MB - 1] == 'z';
        p[0] = p[7 * MB] = 'c';
        exit(ok && p[0] == 'c' && p[1] == 'm' && p[7 * MB] == 'c' ? 0 : 1);
    }
    p[8 * MB - 1] = 'y';
    check("fork copies the parts of a mapping", fork_wait(child) == 0 && p[0] == 'a' && p[7 * MB] == 'm' &&
          p[8 * MB - 1] == 'y');
    munmap(p, 8 * MB);

    // A system call writes into a page not touched yet
    p = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    write_file("/tmp/mmap.txt", "hello mmap");
    int fd = open("/tmp/mmap.txt", O_RDONLY);
    check("read() into a new mapping", p != MAP_FAILED && fd >= 0 && read(fd, p + 4096, 100) == 10 &&
          strncmp(p + 4096, "hello mmap", 10) == 0);
    close(fd);
    // Rights
    check("mprotect PROT_READ", mprotect(p, 3 * 4096, PROT_READ) == 0 && p[4096] == 'h');
    check("write to a read only mapping: SIGSEGV", in_child(touch_write, p + 4096) == 40 + SIGSEGV);
    check("read() into a read only mapping: EFAULT", (fd = open("/tmp/mmap.txt", O_RDONLY)) >= 0 &&
          read(fd, p, 10) == -1 && errno == EFAULT);
    close(fd);
    check("mprotect PROT_NONE: no access", mprotect(p, 4096, PROT_NONE) == 0 &&
          in_child(touch_read, p) == 40 + SIGSEGV && count_maps(p, 3 * 4096) == 2);
    check("mprotect back to read/write", mprotect(p, 3 * 4096, PROT_READ | PROT_WRITE) == 0 &&
          (p[0] = 'a') == 'a' && p[4096] == 'h' && count_maps(p, 3 * 4096) == 2);
    // A hole in the middle
    p[2 * 4096] = 'c';
    check("munmap of the middle page", munmap(p + 4096, 4096) == 0 && p[0] == 'a' && p[2 * 4096] == 'c' &&
          in_child(touch_read, p + 4096) == 40 + SIGSEGV && count_maps(p, 3 * 4096) == 2);
    check("mprotect over a hole: ENOMEM", mprotect(p, 3 * 4096, PROT_READ) == -1 && errno == ENOMEM);
    munmap(p, 3 * 4096);
    check("munmap of everything", count_maps(p, 3 * 4096) == 0);
    
    // MAP_FIXED
    char *want = (char *) 0x200000000000UL;
    p = mmap(want, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    check("MAP_FIXED", p == want && (p[0] = 5) == 5);
    char *q = mmap(want, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    check("MAP_FIXED replaces a mapping", q == want && q[0] == 0 && count_maps(want, 4096) == 1);
    munmap(want, 4096);
    
    // Many areas: malloc makes one of every big block
    void *many[1000];
    int got = 0;
    while(got < 1000 && (many[got] = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) != MAP_FAILED)
        *(char *) many[got++] = 1;
    check("mmap 1000 areas", got == 1000);
    while(got > 0)
        munmap(many[--got], 4096);
    // The program's own memory: areas like the others
    static char own[2 * 4096];
    char *page = (char *) (((unsigned long) own + 4095) & ~4095UL);
    page[0] = 'o';
    check("the program's data and stack in /proc/self/maps, mprotect there",
          count_maps(page, 1) == 1 && count_maps(&got, 1) == 1 && mprotect(page, 4096, PROT_READ) == 0 &&
          count_maps(page, 1) == 1 && page[0] == 'o' && mprotect(page, 4096, PROT_READ | PROT_WRITE) == 0 &&
          (page[0] = 'k') == 'k');

    // Errors
    check("mmap length 0: EINVAL", mmap(NULL, 0, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED &&
          errno == EINVAL);
    check("mmap neither shared nor private: EINVAL", mmap(NULL, 4096, PROT_READ, MAP_ANONYMOUS, -1, 0) == MAP_FAILED &&
          errno == EINVAL);
    check("MAP_FIXED over the program: EINVAL",
          mmap((void *) 0x800000, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED &&
          errno == EINVAL);
    check("mmap a bad descriptor: EBADF", mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, 15, 0) == MAP_FAILED &&
          errno == EBADF);
    int fds[2];
    pipe(fds);
    check("mmap a pipe: ENODEV", mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fds[0], 0) == MAP_FAILED &&
          errno == ENODEV);
    close(fds[0]);
    close(fds[1]);
    check("munmap unaligned: EINVAL", munmap((void *) 0x100000000001UL, 4096) == -1 && errno == EINVAL);
    fd = open("/tmp/mmap.txt", O_RDONLY);
    check("mmap file with an unaligned offset: EINVAL",
          mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 100) == MAP_FAILED && errno == EINVAL);
    check("shared writable mapping of a read only file: EACCES",
          mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EACCES);
    
    // Files
    p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    close(fd);
    check("mmap a file (private)", p != MAP_FAILED && strncmp(p, "hello mmap", 10) == 0 && p[10] == 0);
    if(p != MAP_FAILED) {
        p[0] = 'J';
        munmap(p, 4096);
    }
    check("private mapping: the file doesn't change", file_is("/tmp/mmap.txt", "hello mmap"));
    fd = open("/tmp/mmap.txt", O_RDWR);
    p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    check("mmap a file (shared)", p != MAP_FAILED && p[0] == 'h');
    if(p != MAP_FAILED) {
        p[0] = 'H';
        check("msync writes to the file", msync(p, 4096, MS_SYNC) == 0 && file_is("/tmp/mmap.txt", "Hello mmap"));
        p[6] = 'M';
        p[100] = 'x';       // after the end of the file: not written
        munmap(p, 4096);
        check("munmap writes to the file", file_is("/tmp/mmap.txt", "Hello Mmap"));
    }
    remove("/tmp/mmap.txt");
    static char mi[2048];
    read_text("/proc/meminfo", mi, sizeof(mi));
    long cached = number_after(mi, "PageCache:");
    // The same on the disk (FAT): a page written back in the middle of a cluster chain
    char *big = malloc(10000);
    memset(big, '.', 9999);
    big[9999] = 0;
    write_file("/mmapfat.txt", big);
    fd = open("/mmapfat.txt", O_RDWR);
    p = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if(p != MAP_FAILED) {
        p[5000] = 'F';
        munmap(p, 3 * 4096);
    }
    big[5000] = 'F';
    check("shared mapping of a file on FAT", p != MAP_FAILED && file_is("/mmapfat.txt", big));
    // Private mappings of a FAT file map the page cache's pages (there since the file was
    // written): a write copies the page, a change of the file is seen by the next mapping
    fd = open("/mmapfat.txt", O_RDONLY);
    char *pa = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 4096);
    char *pb = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 4096);
    close(fd);
    read_text("/proc/meminfo", mi, sizeof(mi));
    if(pa != MAP_FAILED)
        pa[5000 - 4096] = 'P';
    check("private mappings of a FAT file: from the page cache, a write copies the page",
          pa != MAP_FAILED && pb != MAP_FAILED && number_after(mi, "PageCache:") >= cached + 4 &&
          pa[5000 - 4096] == 'P' && pb[5000 - 4096] == 'F' && file_is("/mmapfat.txt", big));
    write_file("/mmapfat.txt", "changed");
    fd = open("/mmapfat.txt", O_RDONLY);
    p = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    check("page cache: a written file is read again", p != MAP_FAILED && strcmp(p, "changed") == 0);
    munmap(p, 4096);
    munmap(pa, 4096);
    munmap(pb, 4096);
    remove("/mmapfat.txt");
    free(big);
    
    // fork: shared memory is shared, private memory is copied
    int *sh = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    int *pr = mmap(EXEC_MAP, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    *sh = 1;
    *pr = 1;
    int pid = fork();
    if(pid == 0) {
        *sh = 2;
        *pr = 2;
        exit(count_maps(sh, 4096) == 1 && count_maps(pr, 4096) == 1 ? 0 : 1);
    }
    check("fork keeps the mappings", fork_wait(pid) == 0);
    check("MAP_SHARED: the parent sees the child's write", *sh == 2);
    check("MAP_PRIVATE: the parent keeps its copy", *pr == 1);
    // exec: the new program has none of them
    pid = fork();
    if(pid == 0) {
        char *a[] = {test_self, "execmaps", NULL};
        execve(test_self, a, environ);
        exit(99);
    }
    check("exec removes the mappings", fork_wait(pid) == 0);
    munmap(sh, 4096);
    munmap(pr, 4096);
    
    // Nothing lost: mappings, fork, exit
    mem_info(&s0);
    for(int i = 0; i < 20; i++) {
        sh = mmap(NULL, 64 * 1024, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        pr = mmap(NULL, 64 * 1024, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        pr[0] = sh[0] = i;
        pid = fork();
        if(pid == 0) {
            sh[100] = pr[0];
            exit(0);        // without munmap
        }
        fork_wait(pid);
        munmap(sh, 64 * 1024);
        munmap(pr, 64 * 1024);
    }
    mem_settled(&s0, &s1);
    check("mmap + fork 20 times: no memory lost", nothing_lost(&s0, &s1));
}

static void test_shm(void) {
    mx_memory_info_t s0, s1;
    mem_info(&s0);
    check("/dev/shm is a tmpfs", path_type("/dev/shm") == STAT_DIR && dir_has("/dev", "shm", 1));
    shm_unlink("/memtest");
    int fd = shm_open("/memtest", O_CREAT | O_RDWR, 0600);
    check("shm_open creates /dev/shm/memtest", fd >= 0 && dir_has("/dev/shm", "memtest", 0) &&
          fcntl(fd, F_GETFD) == FD_CLOEXEC);
    check("shm_open O_EXCL of an existing one: EEXIST",
          shm_open("/memtest", O_CREAT | O_EXCL | O_RDWR, 0600) == -1 && errno == EEXIST);
    check("ftruncate to 3 pages", ftruncate(fd, 3 * 4096) == 0);
    char *a = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    int fd2 = shm_open("/memtest", O_RDWR, 0);
    char *b = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd2, 0);
    check("mmap it twice", a != MAP_FAILED && b != MAP_FAILED && a != b && a[0] == 0 && b[8191] == 0);
    if(a == MAP_FAILED || b == MAP_FAILED)
        return;
    strcpy(a + 4096, "shared page");
    check("a write through one mapping is in the other at once", strcmp(b + 4096, "shared page") == 0);
    lseek(fd2, 4096, 0);
    char buf[32];
    memset(buf, 0, sizeof(buf));
    check("and read() of the file sees it", read(fd2, buf, 11) == 11 && strcmp(buf, "shared page") == 0);
    int pid = fork();
    if(pid == 0) {
        // Another process: opens it by name
        int f = shm_open("/memtest", O_RDWR, 0);
        char *c = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
        if(c == MAP_FAILED || strcmp(c + 4096, "shared page") != 0)
            exit(1);
        strcpy(c + 2 * 4096, "from the child");
        exit(0);
    }
    check("another process writes to it", fork_wait(pid) == 0 && strcmp(a + 2 * 4096, "from the child") == 0);
    char *c4 = mmap(NULL, 4 * 4096, PROT_READ, MAP_SHARED, fd2, 0);
    check("mmap past the end: the page after it faults", c4 != MAP_FAILED && c4[4096] == 's' &&
          in_child(touch_read, c4 + 3 * 4096) == 40 + SIGSEGV);
    munmap(c4, 4 * 4096);
    check("ftruncate of a read only file: EINVAL", (pid = shm_open("/memtest", O_RDONLY, 0)) >= 0 &&
          ftruncate(pid, 0) == -1 && errno == EINVAL);
    close(pid);
    // Deleted while open and mapped: the data stays until the last user
    check("shm_unlink while mapped", shm_unlink("/memtest") == 0 && !dir_has("/dev/shm", "memtest", 0) &&
          strcmp(a + 4096, "shared page") == 0);
    close(fd);
    close(fd2);
    a[0] = 'z';
    check("the mapping works after unlink and close", a[0] == 'z' && b[0] == 'z');
    munmap(a, 3 * 4096);
    munmap(b, 3 * 4096);
    mem_settled(&s0, &s1);
    check("shm: everything freed after the last munmap", s1.free_kb >= s0.free_kb);

    // memfd: no name, shared by sending the descriptor (or by fork)
    mem_info(&s0);
    fd = memfd_create("buf", MFD_CLOEXEC);
    check("memfd_create", fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC && ftruncate(fd, 8192) == 0);
    a = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    pid = fork();
    if(pid == 0) {
        a[5000] = 42;
        exit(0);
    }
    fork_wait(pid);
    check("memfd: a child's write is seen", a != MAP_FAILED && a[5000] == 42);
    // Not in /dev/shm
    check("memfd: no file left in /dev/shm", dir_count("/dev/shm") == 0);
    close(fd);
    munmap(a, 8192);
    mem_settled(&s0, &s1);
    check("memfd: freed with the last user", s1.free_kb >= s0.free_kb);
}

static void test_bad_pointers(void) {
    // The kernel must refuse pointers that are not in the program's memory
    check("open with a kernel address", fopen((char *) 0x100000, "r") == NULL);
    // read() directly: fread copies through its own buffer in the program
    int fd = open("/proc/version", O_RDONLY);
    if(fd >= 0) {
        check("read into kernel memory refused", read(fd, (void *) 0x100000, 16) == -1 && errno == EFAULT);
        check("read into unmapped memory refused", read(fd, (void *) 0x7000000000, 16) == -1 && errno == EFAULT);
        close(fd);
    }
    check("clock_gettime into kernel memory refused",
          clock_gettime(CLOCK_REALTIME, (struct timespec *) 0x200000) == -1 && errno == EFAULT);
}

// Run explicitly with "memtest bench". Reserve and release the raw break
// without calling libc allocation routines while the reservation is live.
static int mode_bench(int argc, char **argv) {
    (void) argc;
    (void) argv;
    const char *names[] = {"brk-sparse", "brk-full", "map-private", "map-shared", "many-vmas"};
    const long size = 16 * MB;
    mx_memory_info_t before, reserved, touched;
    mem_info(&before);
    volatile char *sample = raw_sbrk(size);
    if(sample == MAP_FAILED)
        return 1;
    mem_info(&reserved);
    for(long i = 0; i < size; i += MB)
        sample[i] = 1;
    mem_info(&touched);
    if(raw_sbrk(-size) == (void *)-1)
        return 1;
    printf("memory: reserved %ld KiB, after 16 touches %ld KiB\n",
           (long)before.free_kb - (long)reserved.free_kb,
           (long)before.free_kb - (long)touched.free_kb);
    for(int mode = 0; mode < 5; mode++) {
        long times[9];
        for(int pass = -1; pass < 9; pass++) {
            long t = now_ns(CLOCK_MONOTONIC);
            if(mode == 4) {
                void *maps[128];
                for(int i = 0; i < 128; i++) {
                    maps[i] = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                   MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
                    if(maps[i] == MAP_FAILED)
                        return 1;
                    *(volatile char *)maps[i] = 1;
                }
                for(int i = 127; i >= 0; i--)
                    if(munmap(maps[i], 4096))
                        return 1;
            } else {
                void *ptr = mode < 2 ? raw_sbrk(size) :
                    mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS |
                         (mode == 2 ? MAP_PRIVATE : MAP_SHARED), -1, 0);
                if(ptr == MAP_FAILED)
                    return 1;
                volatile char *p = ptr;
                for(long i = 0; i < size; i += mode ? 4096 : MB) {
                    if(p[i] != 0)
                        return 1;
                    p[i] = 1;
                }
                if(mode < 2 ? raw_sbrk(-size) == (void *)-1 : munmap(ptr, size) != 0)
                    return 1;
            }
            t = now_ns(CLOCK_MONOTONIC) - t;
            if(pass >= 0) {
                int i = pass;
                while(i && times[i-1] > t) {
                    times[i] = times[i-1];
                    i--;
                }
                times[i] = t;
            }
        }
        printf("%s median %ld us (min %ld, max %ld)\n",
               names[mode], times[4]/1000, times[0]/1000, times[8]/1000);
    }
    return 0;
}

// After exec: nothing of the old program's mapping is left
static int mode_execmaps(int argc, char **argv) {
    (void) argc;
    (void) argv;
    return count_maps(EXEC_MAP, 4096) == 0 ? 0 : 1;
}

const test_group_t test_groups[] = {
    { "brk", test_brk, 0 },
    { "mmap", test_mmap, 0 },
    { "shm", test_shm, 1 },
    { "pointers", test_bad_pointers, 0 },
    { 0 }
};

const test_mode_t test_modes[] = {
    { "execmaps", mode_execmaps },
    { "bench", mode_bench },
    { 0 }
};
