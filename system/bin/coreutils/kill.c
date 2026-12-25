#include "util.h"
#include <signal.h>

/*
 * kill [-SIGNAL] <pid>...   sends a signal to programs (default SIGTERM; proc
 *                           lists them). -SIGNAL: a number (-9) or a name (-KILL,
 *                           -INT, -SIGUSR1). A negative pid is a process group.
 * kill -l                   lists the signals
 */
static struct {
    const char *name;
    int sig;
} names[] = {
    {"HUP", SIGHUP}, {"INT", SIGINT}, {"QUIT", SIGQUIT}, {"ILL", SIGILL}, {"TRAP", SIGTRAP},
    {"ABRT", SIGABRT}, {"BUS", SIGBUS}, {"FPE", SIGFPE}, {"KILL", SIGKILL}, {"USR1", SIGUSR1},
    {"SEGV", SIGSEGV}, {"USR2", SIGUSR2}, {"PIPE", SIGPIPE}, {"ALRM", SIGALRM}, {"TERM", SIGTERM},
    {"CHLD", SIGCHLD}, {NULL, 0}
};

static int parse_signal(char *s) {
    if(*s >= '0' && *s <= '9') {
        int n = atoi(s);
        return (n > 0 && n < NSIG) ? n : -1;
    }
    if(strncmp(s, "SIG", 3) == 0)
        s += 3;
    for(int i = 0; names[i].name; i++)
        if(strcmp(s, names[i].name) == 0)
            return names[i].sig;
    return -1;
}

int main(int argc, char **argv) {
    if(argc == 2 && strcmp(argv[1], "-l") == 0) {
        for(int i = 0; names[i].name; i++)
            printf("%2d %-5s %s\n", names[i].sig, names[i].name, strsignal(names[i].sig));
        return 0;
    }
    int sig = SIGTERM, first = 1;
    if(argc > 1 && argv[1][0] == '-' && !(argv[1][1] >= '0' && argv[1][1] <= '9' && argc == 2)) {
        sig = parse_signal(argv[1] + 1);
        if(sig < 0) {
            fprintf(stderr, "kill: %s: unknown signal (kill -l lists them)\n", argv[1] + 1);
            return 1;
        }
        first = 2;
    }
    if(first >= argc) {
        printf("usage: kill [-SIGNAL] <pid>...  (proc lists the programs, kill -l the signals)\n");
        return 1;
    }
    int err = 0;
    for(int i = first; i < argc; i++) {
        int pid = atoi(argv[i]);
        if(pid == 0 || kill(pid, sig) != 0) {
            if(pid == 0)
                errno = EINVAL;
            fprintf(stderr, "kill: %s: %s%s\n", argv[i], strerror(errno),
                    errno == EPERM ? " (a kernel thread or a program of another user)" : "");
            err = 1;
        }
    }
    return err;
}
