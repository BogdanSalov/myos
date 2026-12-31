/*
 * Runs the test programs beside it, one for each part of the system, and counts the ones
 * that failed (make test: test/run.py, test/run-test.sh)
 *
 *     systest                      all of them
 *     systest fstest memtest:mmap,shm
 *                                  only these; with ":" only these groups of a program
 *     systest -fstest proctest     all but these
 *
 * Without arguments the variable "systest" says the same with ';' between the programs. init
 * passes it on from the kernel command line: systest=fstest;memtest:mmap,shm
 *
 * A new test program: system/tests/<name>/ and its name in programs[]
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <sys/wait.h>
#include <myos.h>
#include <libsys.h>

static const char *const programs[] = {
    "fstest", "proctest", "threadtest", "schedtest", "memtest", "ttytest", "socktest", "objtest", "devtest",
    "libtest", "jstest", "webtest"
};
#define PROGRAMS (int) (sizeof(programs) / sizeof(programs[0]))

static struct {
    int wanted;
    const char *groups;         // NULL: all
    const char *result;         // what went wrong, NULL: nothing
} runs[PROGRAMS];

// "name" or "name:group,group"; 0 if there is no such program
static int choose(const char *spec, int wanted) {
    int len = strcspn(spec, ":");
    for(int i = 0; i < PROGRAMS; i++)
        if(strncmp(programs[i], spec, len) == 0 && programs[i][len] == 0) {
            runs[i].wanted = wanted;
            runs[i].groups = spec[len] ? spec + len + 1 : NULL;
            return 1;
        }
    printf("systest: no program %s; there are:", spec);
    for(int i = 0; i < PROGRAMS; i++)
        printf(" %s", programs[i]);
    printf("\n");
    return 0;
}

// It is the foreground job of the terminal, like in the shell: some tests look at that
static const char *run(const char *name, const char *groups) {
    char *argv[] = { (char *) name, (char *) groups, NULL };
    static char text[32];
    int status = -1, pid = spawnvp(name, argv, SPAWN_FOREGROUND);
    if(pid < 0) {
        snprintf(text, sizeof(text), "not started (%d)", errno);
        return strdup(text);
    }
    waitpid(pid, &status, 0);
    tcsetpgrp(0, getpgrp());
    if(status == 0)
        return NULL;
    if(WIFSIGNALED(status))
        snprintf(text, sizeof(text), "signal %d", WTERMSIG(status));
    else
        snprintf(text, sizeof(text), "%d checks", WEXITSTATUS(status));
    return strdup(text);
}

int main(int argc, char **argv) {
    char *all[PROGRAMS + 1], *env = getenv("systest");
    char **specs = argv + 1;
    int n = argc - 1;
    if(n == 0 && env) {
        specs = all;
        env = strdup(env);
        for(char *s = strtok(env, ";"); s && n < PROGRAMS; s = strtok(NULL, ";"))
            all[n++] = s;
    }
    int but = n > 0 && specs[0][0] == '-';
    for(int i = 0; i < PROGRAMS; i++)
        runs[i].wanted = n == 0 || but;
    for(int i = 0; i < n; i++)
        if(!choose(specs[i] + (i == 0 && but), !but))
            return 1;

    int failed = 0;
    // The tests of the services need it: without it they would only be left out
    mx_handle_t registry;
    if(getppid() == 1 && mx_svc_root(&registry) != MX_OK) {
        printf("systest: init gave no registry channel: FAILED\n");
        failed++;
    }
    for(int i = 0; i < PROGRAMS; i++) {
        if(!runs[i].wanted)
            continue;
        printf("---- %s ----\n", programs[i]);
        fflush(stdout);
        runs[i].result = run(programs[i], runs[i].groups);
        failed += runs[i].result != NULL;
    }
    for(int i = 0; i < PROGRAMS; i++)
        if(runs[i].result)
            printf("systest: %s FAILED: %s\n", programs[i], runs[i].result);
    printf("systest: %d failed\n", failed);
    return failed != 0;
}
