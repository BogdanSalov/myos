/*
 * Programs of the C library: static and dynamic ones, C++. Runs musltest, dyntest and
 * cpptest, which are beside it
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <myos.h>
#include <myos_paths.h>
#include "../common/test.h"

// The program name in the directory of this one
static void beside(char *path, int size, const char *name) {
    snprintf(path, size, "%.*s%s", (int) (strlen(test_self) - strlen(test_name)), test_self, name);
}

static int run_musl(char *path, char *arg, char *input, char *out, int size) {
    int in[2], o[2];
    pipe(in);
    pipe(o);
    int pid = fork();
    if(pid == 0) {
        dup2(in[0], 0);
        dup2(o[1], 1);
        dup2(o[1], 2);
        close(in[0]); close(in[1]); close(o[0]); close(o[1]);
        char *argv[] = { "musltest", arg, NULL };
        char *env[] = { "MUSLTEST=yes", "PATH=" MYOS_PATH, NULL };
        execve(path, argv, env);
        exit(99);
    }
    close(in[0]);
    close(o[1]);
    write(in[1], input, strlen(input));
    close(in[1]);
    int got = 0;
    unsigned long t0 = ticks();
    while(got < size - 1 && ticks() - t0 < 20000) {
        if(poll1(o[0], POLLIN, 1000) <= 0)
            continue;
        long k = read(o[0], out + got, size - 1 - got);
        if(k <= 0)
            break;
        got += k;
    }
    out[got] = 0;
    close(o[0]);
    return fork_wait(pid);
}

static void test_musl(void) {
    char path[128], pie[128];
    beside(path, sizeof(path), "musltest");
    snprintf(pie, sizeof(pie), "%s-pie", path);
    if(access(path, F_OK) != 0) {
        printf("musl: %s not there: skipped\n", path);
        return;
    }
    static char out[8192];
    int code = run_musl(path, "arg1", "1 2\n3\nline two\nrest", out, sizeof(out));
    int len = strlen(out);
    // Its own lines, so a failure shows which one
    char *line = out;
    while(*line) {
        char *nl = strchr(line, '\n');
        if(nl == NULL)
            break;
        *nl = 0;
        if(strncmp(line, "FAIL", 4) == 0)
            printf("  musltest: %s\n", line);
        *nl = '\n';
        line = nl + 1;
    }
    check("musl (static): stdio, stack, auxv, TLS, signals, spawn, threads",
          code == 0 && strstr(out, "musltest: 0 failed") && len >= 3 && strcmp(out + len - 3, "bye") == 0);
    // Not built when musl's libc.a isn't position independent code
    if(access(pie, F_OK) == 0) {
        code = run_musl(pie, "quick", "", out, sizeof(out));
        check("musl (static-pie, loaded at 8 MB): argv, auxv, stdout",
              code == 0 && strstr(out, "musltest quick: 0 failed"));
    } else {
        printf("musl: %s not built (libc.a not PIC): skipped\n", pie);
    }

    // On a terminal: line buffered stdout, one line per scanf
    int m;
    char *argv[] = { path, "tty", NULL };
    int pid = run_on_pty(&m, argv);
    int ready = read_until(m, out, sizeof(out), "ready 1\r\n", 10000);
    for(int i = 1; i <= 3; i++) {
        char line[4] = { (char) ('0' + i), '\r', 0 };
        write(m, line, 2);
        msleep(100);
    }
    int sum = read_until(m, out, sizeof(out), "sum=6 n=3\r\n", 5000);
    check("musl on a pty: isatty, prompt at the newline, three scanf", ready && sum && fork_wait(pid) == 0);
    close(m);
}

#define LDSO "/system/libs/ld-musl-x86_64.so.1"

static void test_dynamic(void) {
    char path[128];
    beside(path, sizeof(path), "dyntest");
    if(access(path, F_OK) != 0 || access(LDSO, F_OK) != 0) {
        check("dynamic linking: dyntest and " LDSO " on the disk", 0);
        return;
    }
    static char out[4096];
    char *argv[] = { path, NULL, NULL, NULL };
    int code = run_output(argv, NULL, out, sizeof(out));
    char *line = out;
    while(*line) {
        char *nl = strchr(line, '\n');
        if(nl == NULL)
            break;
        *nl = 0;
        if(strncmp(line, "FAIL", 4) == 0 || strncmp(line, "  ", 2) == 0)
            printf("  dyntest: %s\n", line);
        *nl = '\n';
        line = nl + 1;
    }
    if(code != 0 || !strstr(out, "dyntest: 0 failed"))
        printf("  dyntest exit %d: %.200s\n", code, out);
    check("dynamic program: libraries, TLS, dlopen, fork + exec",
          code == 0 && strstr(out, "dyntest: 0 failed"));

    // spawn (the shell's way) of a dynamic program, 20 times: no memory lost
    mx_memory_info_t before, after;
    mem_info(&before);
    int ok20 = 1;
    for(int i = 0; i < 20 && ok20; i++) {
        int pid = spawn(path, "code", SPAWN_BACKGROUND);
        int status = 0;
        if(pid <= 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 7)
            ok20 = 0;
    }
    mem_settled(&before, &after);
    check("spawn a dynamic program 20 times, no memory lost", ok20 &&
          nothing_lost(&before, &after));
    if(!nothing_lost(&before, &after))
        printf("  free %lu -> %lu KB, kernel heap %lu -> %lu KB\n",
               (unsigned long) before.free_kb, (unsigned long) after.free_kb,
               (unsigned long) before.kernel_heap_used_kb, (unsigned long) after.kernel_heap_used_kb);

    // The linker as a command maps the program itself (ld.so <program> <args>)
    char *argv2[] = { LDSO, path, "child", NULL };
    code = run_output(argv2, NULL, out, sizeof(out));
    check("ld-musl <program>: the linker maps it with mmap",
          code == 0 && strcmp(out, "dyntest child 42\n") == 0);

    // The commands are musl programs too, with libraries of /system/libs
    char *argv3[] = { "/system/bin/uptime", NULL };
    code = run_output(argv3, NULL, out, sizeof(out));
    check("a command with a /system/libs library (uptime: libmyos.so)",
          code == 0 && strncmp(out, "up ", 3) == 0 && strstr(out, " processes, free memory "));

    // A missing interpreter: execve fails with ENOENT, the caller goes on
    int ok = 0;
    int in = open(path, O_RDONLY);
    int fd = open("/tmp/dynbad", O_RDWR | O_CREAT | O_TRUNC, 0755);
    static char img[64 * 1024];
    long n = in >= 0 ? read(in, img, sizeof(img)) : -1;
    if(in >= 0)
        close(in);
    if(fd >= 0 && n > 0) {
        for(long i = 0; i + (long) sizeof(LDSO) <= n; i++) {
            if(memcmp(img + i, LDSO, sizeof(LDSO)) == 0) {
                memcpy(img + i, "/system/libs/ld-nope-x86_64.so.1", sizeof(LDSO));
                ok = 1;
                break;
            }
        }
        ok = ok && write(fd, img, n) == n;
    }
    if(fd >= 0)
        close(fd);
    if(ok) {
        int pid = fork();
        if(pid == 0) {
            char *a[] = { "/tmp/dynbad", NULL };
            execve(a[0], a, NULL);
            exit(errno == ENOENT ? 0 : 1);
        }
        ok = fork_wait(pid) == 0;
    }
    unlink("/tmp/dynbad");
    check("dynamic program without its interpreter: ENOENT", ok);
}

/*
 * C++: system/tests/cpptest with libc++.so.1, libc++abi.so.1 and libunwind.so.1. The
 * build leaves all of it out when the machine has no C++ compiler (lib/libcxx)
 */
static void test_cpp(void) {
    char path[128];
    beside(path, sizeof(path), "cpptest");
    if(access(path, F_OK) != 0) {
        printf("C++ is not in this build: not tested\n");
        return;
    }
    static char out[4096];
    char *argv[] = { path, NULL };
    int code = run_output(argv, NULL, out, sizeof(out));
    int len = (int) strlen(out);
    // "bye" comes from the destructor of a global object
    int ok = code == 0 && strstr(out, "cpptest: 0 failed") && len >= 4 && strcmp(out + len - 4, "bye\n") == 0;
    if(!ok)
        printf("  cpptest exit %d: %s\n", code, out);
    check("C++ program: exceptions, threads, files, libraries of MyOS", ok);
}

const test_group_t test_groups[] = {
    { "musl", test_musl, 0 },
    { "dynamic", test_dynamic, 0 },
    { "cpp", test_cpp, 0 },
    { 0 }
};

const test_mode_t test_modes[] = {
    { 0 }
};
