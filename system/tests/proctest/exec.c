/*
 * execve: a forked child runs another program (here: this one in one of the exec* modes)
 * with the same pid, files and directory
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <system_calls.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <myos.h>
#include "proctest.h"

void test_exec(void) {
    char num[16];
    char *base = test_self;
    for(char *c = test_self; *c; c++)
        if(*c == '/')
            base = c + 1;

    // fork + execve + waitpid: the exit code of the new program
    char *a1[] = {test_self, "code", "33", NULL};
    check("fork + exec + waitpid, exit code 33", exec_child(test_self, a1, environ) == 33);

    // The pid stays the same: the child tells the new program its pid
    int fds[2];
    pipe(fds);
    int pid = fork();
    if(pid == 0) {
        close(fds[0]);
        snprintf(num, sizeof(num), "%d", getpid());
        char *a[] = {test_self, "execpid", num, NULL};
        execv(test_self, a);
        exit(100 + errno);
    }
    close(fds[1]);
    close(fds[0]);
    check("exec keeps the pid", fork_wait(pid) == 0);

    // argv (with spaces) and envp exactly as given, nothing else in the environment
    char *a2[] = {"first", "execargs", "with space", "", "last", NULL};
    char *e2[] = {"MYOS_A=1", "MYOS_B=two words", NULL};
    check("exec: argv and envp", exec_child(test_self, a2, e2) == 0);
    char *a3[] = {test_self, "execargc", "0", NULL};
    check("exec: envp NULL is an empty environment", exec_child(test_self, a3, NULL) == 0);

    // Many arguments; too many fail with E2BIG and the program goes on
    char *many[70];
    many[0] = test_self;
    many[1] = "execargc";
    many[2] = "64";
    for(int i = 3; i < 64; i++)
        many[i] = "x";
    many[64] = NULL;
    check("exec: 64 arguments", exec_child(test_self, many, environ) == 0);
    for(int i = 64; i < 66; i++)
        many[i] = "x";
    many[66] = NULL;
    check("exec: 66 arguments fail with E2BIG", execve(test_self, many, environ) == -1 && errno == E2BIG);
    // Programs of the shell get theirs through spawn
    pid = spawn(test_self, "execargc 24 x x x x x x x x x x x x x x x x x x x x x", SPAWN_BACKGROUND);
    check("spawn: 24 arguments", pid > 0 && fork_wait(pid) == 0);

    // Errors: the caller keeps running
    char *a4[] = {"x", NULL};
    check("exec a missing file: ENOENT", execve("no/such/program", a4, NULL) == -1 && errno == ENOENT);
    check("exec a directory: EACCES", execve("/", a4, NULL) == -1 && errno == EACCES);
    int fd = open("/tmp/notelf", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    write(fd, "#!/bin/sh\necho hi\n", 18);
    close(fd);
    check("exec a text file: ENOEXEC", execve("/tmp/notelf", a4, NULL) == -1 && errno == ENOEXEC);
    remove("/tmp/notelf");
    check("exec with a bad argv: EFAULT", syscall(SYS_EXECVE, test_self, (char **) 0x10, NULL) == -1 && errno == EFAULT);
    char *a5[] = {(char *) 0x10, NULL};
    check("exec with a bad string: EFAULT", execve(test_self, a5, NULL) == -1 && errno == EFAULT);
    check("exec with a bad path: EFAULT", syscall(SYS_EXECVE, (char *) 0x10, a4, NULL) == -1 && errno == EFAULT);

    // Open files stay: the new program writes to the parent's pipe as stdout
    pipe(fds);
    pid = fork();
    if(pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        close(fds[1]);
        char *a[] = {test_self, "say", "from exec", NULL};
        execv(test_self, a);
        exit(100 + errno);
    }
    close(fds[1]);
    char buf[64];
    int n = 0, r;
    while(n < (int) sizeof(buf) - 1 && (r = read(fds[0], buf + n, sizeof(buf) - 1 - n)) > 0)
        n += r;
    buf[n] = 0;
    close(fds[0]);
    check("exec keeps open files (stdout to a pipe)", fork_wait(pid) == 0 && strcmp(buf, "from exec\n") == 0);

    // The current directory stays
    pid = fork();
    if(pid == 0) {
        chdir("/tmp");
        char *a[] = {test_self, "execcwd", NULL};
        execv(test_self, a);
        exit(100 + errno);
    }
    check("exec keeps the current directory", fork_wait(pid) == 0);

    // Caught signals go back to the default action, ignored ones stay ignored.
    // The new program tells (through the pipe) when it runs
    signal(SIGTERM, exit_on_signal);
    signal(SIGINT, SIG_IGN);
    pipe(fds);
    pid = fork();
    if(pid == 0) {
        close(fds[0]);
        snprintf(num, sizeof(num), "%d", fds[1]);
        char *a[] = {test_self, "execready", num, NULL};
        execv(test_self, a);
        exit(100 + errno);
    }
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    close(fds[1]);
    char c = 0;
    int ready = read(fds[0], &c, 1) == 1 && c == 'r';
    close(fds[0]);
    int status = -1;
    int alive = ready && kill(pid, SIGINT) == 0 && (msleep(50), waitpid(pid, &status, WNOHANG) == 0);
    check("exec: an ignored signal stays ignored", alive);
    check("exec: a caught signal gets the default action",
          kill(pid, SIGTERM) == 0 && waitpid(pid, &status, 0) == pid &&
          WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);

    // execl and execvp (PATH: a missing directory, then the one of this program)
    pid = fork();
    if(pid == 0) {
        execl(test_self, test_self, "code", "12", NULL);
        exit(100 + errno);
    }
    check("execl", fork_wait(pid) == 12);
    pid = fork();
    if(pid == 0) {
        char dir[256];
        int len = (int) (base - test_self);
        memcpy(dir, "/no/such:", 9);
        memcpy(dir + 9, test_self, len > 1 ? len - 1 : len);
        dir[9 + (len > 1 ? len - 1 : len)] = 0;
        setenv("PATH", dir, 1);
        char *a[] = {base, "code", "13", NULL};
        execvp(base, a);
        exit(100 + errno);
    }
    check("execvp searches PATH", fork_wait(pid) == 13);

    // exec from a child with a big heap: the old address space is freed
    mx_memory_info_t before, after;
    mem_info(&before);
    int ok = 1;
    for(int i = 0; i < 30 && ok; i++) {
        pid = fork();
        if(pid == 0) {
            char *big = (char *) malloc(1024 * 1024);
            if(big)
                memset(big, 'e', 1024 * 1024);
            snprintf(num, sizeof(num), "%d", i);
            char *a[] = {test_self, "code", num, NULL};
            execv(test_self, a);
            exit(100 + errno);
        }
        ok = fork_wait(pid) == i;
    }
    mem_settled(&before, &after);
    check("fork + exec + waitpid 30 times", ok);
    printf("free memory %lu KB -> %lu KB, kernel heap used %lu KB -> %lu KB\n",
           (unsigned long) before.free_kb, (unsigned long) after.free_kb,
           (unsigned long) before.kernel_heap_used_kb, (unsigned long) after.kernel_heap_used_kb);
    check("exec: no memory lost", nothing_lost(&before, &after));
}

/*
 * What the new program looks at after exec: 0 if it is as it should be
 */
int mode_execargs(int argc, char **argv) {
    int n = 0;
    while(environ && environ[n])
        n++;
    int ok = argc == 5 && strcmp(argv[0], "first") == 0 && strcmp(argv[2], "with space") == 0 &&
             argv[3][0] == 0 && strcmp(argv[4], "last") == 0 && argv[5] == NULL && n == 2 &&
             strcmp(getenv("MYOS_A"), "1") == 0 && strcmp(getenv("MYOS_B"), "two words") == 0;
    return ok ? 0 : 1;
}

// argv[2]: the expected argc (0: also an empty environment)
int mode_execargc(int argc, char **argv) {
    int want = argc > 2 ? atoi(argv[2]) : -1;
    if(want == 0)
        return (argc == 3 && (environ == NULL || environ[0] == NULL)) ? 0 : 1;
    return (argc == want && argv[argc] == NULL) ? 0 : 1;
}

int mode_execcwd(int argc, char **argv) {
    (void) argc;
    (void) argv;
    char cwd[256];
    return (getcwd(cwd, sizeof(cwd)) != NULL && strcmp(cwd, "/tmp") == 0) ? 0 : 1;
}

// Tells through the pipe argv[2] that it runs, then waits for a signal
int mode_execready(int argc, char **argv) {
    int fd = argc > 2 ? atoi(argv[2]) : -1;
    write(fd, "r", 1);
    close(fd);
    while(1)
        msleep(1000);
}
