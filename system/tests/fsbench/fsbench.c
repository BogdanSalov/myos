/*
 * fsbench DIR   how fast files and directories are (test/fsbench.py makes DIR and starts it)
 *
 * Not a test: it only measures. A line for each case: the time of one unit of work and the
 * commands the disks got. Those don't depend on the machine, the time in an emulator does.
 * DIR has big0..big2, tree/<20 directories>/<50 files> and many/<2000 files>, not read
 * since the boot: the first use of each is "cold".
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>
#include <signal.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <myos.h>
#include <libsys.h>

#define KB 1024
#define MB (1024 * 1024)

static char buf[MB];
static char dir[128];
static struct timespec begun;
static mx_disk_cache_info_t before;

static void disk(mx_disk_cache_info_t *d) {
    static mx_handle_t system;
    memset(d, 0, sizeof(*d));
    if(system == MX_HANDLE_INVALID && mx_system_open(&system) != MX_OK)
        return;
    mx_object_query(system, MX_INFO_DISK_CACHE, d, sizeof(*d), NULL, NULL);
}

static void begin(void) {
    disk(&before);
    clock_gettime(CLOCK_MONOTONIC, &begun);
}

// count units of work were done; bytes: of all of them (0: it isn't about data)
static void end(const char *name, long count, long bytes) {
    struct timespec now;
    mx_disk_cache_info_t d;
    clock_gettime(CLOCK_MONOTONIC, &now);
    disk(&d);
    double us = (now.tv_sec - begun.tv_sec) * 1e6 + (now.tv_nsec - begun.tv_nsec) / 1e3;
    if(bytes)
        printf("bench %-16s %10.1f MB/s", name, bytes / us * 1e6 / MB);
    else
        printf("bench %-16s %10.1f us", name, us / count);
    printf(" %6lu reads %6lu writes\n", (unsigned long) (d.reads - before.reads),
           (unsigned long) (d.writes - before.writes));
    fflush(stdout);
}

static void die(const char *what) {
    printf("fsbench: ");
    fflush(stdout);
    perror(what);
    exit(1);
}

static const char *in_dir(const char *name) {
    static char path[256];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return path;
}

static int open_in(const char *name, int flags) {
    int fd = open(in_dir(name), flags, 0644);
    if(fd < 0)
        die(name);
    return fd;
}

static long read_whole(const char *name, long piece) {
    int fd = open_in(name, O_RDONLY);
    long n, all = 0;
    while((n = read(fd, buf, piece)) > 0)
        all += n;
    if(n < 0)
        die("read");
    close(fd);
    return all;
}

static void reads(void) {
    begin();
    end("read cold 64K", 1, read_whole("big0", 64 * KB));
    begin();
    end("read cold 4K", 1, read_whole("big1", 4 * KB));
    begin();
    end("read again 64K", 1, read_whole("big0", 64 * KB));
    begin();
    end("read again 4K", 1, read_whole("big0", 4 * KB));

    // The same places both times
    for(int again = 0; again < 2; again++) {
        int fd = open_in("big2", O_RDONLY);
        long pages = lseek(fd, 0, SEEK_END) / 4096;
        unsigned x = 1;
        begin();
        for(int i = 0; i < 1000; i++) {
            x = x * 1103515245 + 12345;
            if(pread(fd, buf, 4096, (long) (x >> 8) % pages * 4096) != 4096)
                die("pread");
        }
        end(again ? "random 4K again" : "random 4K cold", 1000, 0);
        close(fd);
    }
}

/*
 * Many programs read what isn't in memory: each thread its own pages, in a random order.
 * big3 has a part of 8 MB for each number of threads
 */
#define THREADS     8
#define THREAD_READS 2048

typedef struct {
    int fd, part, number, count;    // of the threads
} share_t;

static void *read_share(void *arg) {
    share_t *s = arg;
    char *page = malloc(4096);
    for(long i = s->number; i < THREAD_READS; i += s->count) {
        // (an odd factor: each page of the part once)
        long at = s->part * THREAD_READS + i * 1021 % THREAD_READS;
        if(pread(s->fd, page, 4096, at * 4096) != 4096)
            die("pread");
    }
    free(page);
    return NULL;
}

static void threads(const char *label, int count, int part) {
    pthread_t t[THREADS];
    share_t s[THREADS];
    for(int i = 0; i < count; i++)
        s[i] = (share_t) {open_in("big3", O_RDONLY), part, i, count};
    begin();
    for(int i = 0; i < count; i++)
        if(pthread_create(&t[i], NULL, read_share, &s[i]) != 0)
            die("pthread_create");
    for(int i = 0; i < count; i++)
        pthread_join(t[i], NULL);
    end(label, 1, THREAD_READS * 4096L);
    for(int i = 0; i < count; i++)
        close(s[i].fd);
}

static void write_whole(const char *name, const char *label, long size, long piece) {
    memset(buf, 'w', sizeof(buf));
    int fd = open_in(name, O_CREAT | O_TRUNC | O_WRONLY);
    begin();
    for(long done = 0; done < size; done += piece)
        if(write(fd, buf, piece) != piece)
            die("write");
    if(fsync(fd) < 0)
        die("fsync");
    end(label, 1, size);
    close(fd);
}

static void writes(void) {
    write_whole("w1", "write 64K+fsync", 16 * MB, 64 * KB);
    write_whole("w2", "write 4K+fsync", 8 * MB, 4 * KB);
    // What was just written is read back
    begin();
    end("read written 64K", 1, read_whole("w1", 64 * KB));
    int fd = open_in("log", O_CREAT | O_TRUNC | O_WRONLY);
    begin();
    for(int i = 0; i < 100; i++)
        if(write(fd, buf, 100) != 100 || fsync(fd) < 0)
            die("append");
    end("append+fsync", 100, 0);
    close(fd);
    // A database: pages changed in the middle, now and then read
    fd = open_in("w1", O_RDWR);
    begin();
    for(int i = 0; i < 1000; i++) {
        long at = (long) (i * 7919 % 4096) * 4096;
        if(pwrite(fd, buf, 4096, at) != 4096 || pread(fd, buf, 4096, (at + 8192) % (16 * MB)) != 4096)
            die("rewrite");
    }
    if(fsync(fd) < 0)
        die("fsync");
    end("rewrite+read 4K", 1000, 0);
    close(fd);
}

static void tree(const char *label) {
    char name[64];
    begin();
    for(int d = 0; d < 20; d++)
        for(int f = 0; f < 50; f++) {
            snprintf(name, sizeof(name), "tree/d%d/f%d", d, f);
            if(read_whole(name, 4 * KB) <= 0)
                die(name);
        }
    end(label, 1000, 0);
}

static void list(const char *label) {
    begin();
    DIR *d = opendir(in_dir("many"));
    int n = 0;
    while(d && readdir(d))
        n++;
    if(n < 2000)
        die("many");
    closedir(d);
    end(label, n, 0);
}

static void names(void) {
    struct stat st;
    char name[64];
    tree("small file cold");
    tree("small file again");
    list("readdir cold");
    list("readdir again");
    begin();
    for(int i = 0; i < 2000; i++) {
        snprintf(name, sizeof(name), "many/file-%d", i);
        if(stat(in_dir(name), &st) < 0)
            die(name);
    }
    end("stat each cold", 2000, 0);
    begin();
    for(int i = 0; i < 5000; i++)
        if(stat(in_dir("tree/d7/f7"), &st) < 0)
            die("stat");
    end("stat same", 5000, 0);
    begin();
    for(int i = 0; i < 5000; i++)
        if(stat(in_dir("tree/d7/no-such-file"), &st) == 0)
            die("stat");
    end("stat missing", 5000, 0);
    begin();
    for(int i = 0; i < 5000; i++)
        close(open_in("tree/d7/f7", O_RDONLY));
    end("open+close", 5000, 0);
    if(mkdir(in_dir("new"), 0755) < 0)
        die("mkdir");
    begin();
    for(int i = 0; i < 1000; i++) {
        snprintf(name, sizeof(name), "new/%d", i);
        int fd = open_in(name, O_CREAT | O_WRONLY);
        if(write(fd, buf, 1000) != 1000)
            die("write");
        close(fd);
    }
    end("create 1000 B", 1000, 0);
    begin();
    for(int i = 0; i < 1000; i++) {
        snprintf(name, sizeof(name), "new/%d", i);
        if(unlink(in_dir(name)) < 0)
            die("unlink");
    }
    end("unlink", 1000, 0);
    rmdir(in_dir("new"));
}

// Reads of a file in the cache while another program makes the disk busy
static void beside_writer(void) {
    read_whole("big0", 64 * KB);
    int pid = fork();
    if(pid == 0) {
        int fd = open_in("busy", O_CREAT | O_TRUNC | O_WRONLY);
        for(int i = 0; ; i++)
            if(pwrite(fd, buf, 256 * KB, (long) (i % 64) * 256 * KB) < 0 || (i % 4 == 3 && fsync(fd) < 0))
                _exit(1);
    }
    usleep(200000);
    int fd = open_in("big0", O_RDONLY);
    long longest = 0;
    begin();
    for(int i = 0; i < 2000; i++) {
        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        if(pread(fd, buf, 4096, (long) i * 4096) != 4096)
            die("pread");
        clock_gettime(CLOCK_MONOTONIC, &b);
        long us = (b.tv_sec - a.tv_sec) * 1000000 + (b.tv_nsec - a.tv_nsec) / 1000;
        if(us > longest)
            longest = us;
    }
    end("4K beside writer", 2000, 0);
    printf("bench %-16s %10ld us\n", "longest of them", longest);
    close(fd);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

static void programs(void) {
    char *argv[] = {"/system/bin/echo", "-n", "", NULL};
    for(int again = 0; again < 2; again++) {
        int count = again ? 50 : 1;
        begin();
        for(int i = 0; i < count; i++) {
            int pid = fork();
            if(pid == 0) {
                execv(argv[0], argv);
                _exit(127);
            }
            waitpid(pid, NULL, 0);
        }
        end(again ? "start program" : "start first", count, 0);
    }
}

int main(int argc, char **argv) {
    if(argc != 2) {
        printf("usage: fsbench DIR\n");
        return 1;
    }
    snprintf(dir, sizeof(dir), "%s", argv[1]);
    programs();
    reads();
    names();
    writes();
    beside_writer();
    threads("1 thread cold", 1, 0);
    threads("8 threads cold", THREADS, 1);
    threads("8 threads again", THREADS, 1);
    printf("fsbench: done\n");
    return 0;
}
