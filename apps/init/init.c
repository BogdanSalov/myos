/*
 * init: the first program (pid 1), /apps/core/init on the disk (the system
 * programs are in /apps/core). The kernel starts it last (proc/init.c) and it
 * starts everything else, as /config/init.cfg says: services that are started
 * again when they end (seatd, consoled), programs run once or waited for, a
 * shell on the serial line when the consoles can't run. It also removes the
 * programs that ended and that nobody waits for (orphans: their parent ended,
 * the kernel gives them to pid 1).
 *
 *   init [-f config] [-n] [mode ...]
 *
 * -f: another configuration; -n: only print what would run in that mode.
 * The mode comes from the kernel command line: the kernel passes init the words
 * it doesn't know ("autotest", "single"). The first argument that some entry
 * names as a mode is the mode, otherwise "default".
 *
 * The configuration: -f, else /config/init.cfg, else config/init.cfg on the disk
 * init was started from (/mnt/<disk>/config/init.cfg), else the built-in one (the
 * same as config/init.cfg of the sources). Format: see config/init.cfg.
 * Commands without '/' are looked for in PATH, like execvp: /apps/core:/apps from
 * the kernel (with the apps folders of init's disk first, if it is not the root).
 *
 * Signals: SIGTERM reboots, SIGUSR1 and SIGUSR2 power off (busybox init does the
 * same). Signals init doesn't catch can't end it (the kernel drops them).
 * Run as another pid (tests), power off and reboot only end init.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <signal.h>
#include <termios.h>
#include <sysinfo.h>

#define MAX_ENTRIES     32
#define MAX_ARGS        16
#define LINE_LEN        512
#define PATH_LEN        256
#define MAX_RESTARTS    3       // ends this many times in RESTART_WINDOW ms: given up
#define RESTART_WINDOW  5000

enum { A_SYSINIT, A_WAIT, A_ONCE, A_RESPAWN, A_FALLBACK, A_SHUTDOWN, A_POWEROFF, A_REBOOT };
static const char *action_names[] = {
    "sysinit", "wait", "once", "respawn", "fallback", "shutdown", "poweroff", "reboot", NULL
};

typedef struct {
    char tty[32];               // "": /dev/console, no controlling terminal
    char when[128];             // modes and path conditions, separated by commas
    int action;
    char command[LINE_LEN];
    int line;
    int pid;                    // 0: not running
    int given_up;
    int count;
    unsigned long ends[MAX_RESTARTS];
} entry_t;

static entry_t entries[MAX_ENTRIES];
static int nentries;
static const char *mode = "default";
static char self_disk[PATH_LEN];        // the disk of init: "" (root) or "/mnt/hda"
static int is_pid1;
static volatile int shutdown_req;       // A_POWEROFF or A_REBOOT, from a signal
static int stopping;                    // power off or reboot under way: nothing starts again

// Used when no configuration file is found: the same as config/init.cfg
static const char builtin_config[] =
    "      : /dev/fb  : respawn  : seatd\n"
    "      : /dev/fb  : respawn  : consoled\n"
    "ttyS0 : !/dev/fb : respawn  : sh\n"
    "ttyS0 :          : fallback : sh\n"
    "console : single : respawn  : sh\n"
    "      : autotest : wait     : systest\n"
    "      : autotest : poweroff :\n";

static void copy(char *dst, const char *src, int size) {
    int i = 0;
    for(; src[i] && i < size - 1; i++)
        dst[i] = src[i];
    dst[i] = 0;
}

static char *trim(char *s) {
    while(*s == ' ' || *s == '\t')
        s++;
    int n = strlen(s);
    while(n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
    return s;
}

/* ------------------------------------------------------------------------- */
/* The configuration                                                         */
/* ------------------------------------------------------------------------- */

/**
 * One line "tty:when:action:command" (the command may contain ':').
 * 0 for a comment or an empty line, 1 for an entry, -1 for an error
 */
static int parse_line(char *line, int number) {
    char *s = trim(line);
    if(*s == 0 || *s == '#')
        return 0;
    char *field[4];
    field[0] = s;
    for(int i = 1; i < 4; i++) {
        char *c = strchr(field[i - 1], ':');
        if(c == NULL) {
            printf("init: config line %d: expected tty:when:action:command\n", number);
            return -1;
        }
        *c = 0;
        field[i] = c + 1;
    }
    for(int i = 0; i < 4; i++)
        field[i] = trim(field[i]);
    int action = -1;
    for(int i = 0; action_names[i]; i++)
        if(strcmp(field[2], action_names[i]) == 0)
            action = i;
    if(action < 0) {
        printf("init: config line %d: unknown action '%s'\n", number, field[2]);
        return -1;
    }
    if(field[3][0] == 0 && action != A_POWEROFF && action != A_REBOOT) {
        printf("init: config line %d: no command\n", number);
        return -1;
    }
    if(nentries == MAX_ENTRIES) {
        printf("init: config line %d: more than %d entries\n", number, MAX_ENTRIES);
        return -1;
    }
    entry_t *e = &entries[nentries++];
    memset(e, 0, sizeof(*e));
    copy(e->tty, field[0], sizeof(e->tty));
    copy(e->when, field[1], sizeof(e->when));
    e->action = action;
    copy(e->command, field[3], sizeof(e->command));
    e->line = number;
    return 1;
}

/**
 * Parses a whole configuration (text). Lines with errors are skipped
 */
static void parse_text(char *text) {
    int number = 1;
    while(*text) {
        char *end = strchr(text, '\n');
        if(end)
            *end = 0;
        parse_line(text, number++);
        if(!end)
            break;
        text = end + 1;
    }
}

/**
 * Reads a configuration file: 1 if it exists
 */
static int load_file(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if(fd < 0)
        return 0;
    static char text[16384];
    long n = 0, r;
    while(n < (long) sizeof(text) - 1 && (r = read(fd, text + n, sizeof(text) - 1 - n)) > 0)
        n += r;
    close(fd);
    text[n] = 0;
    parse_text(text);
    return 1;
}

/**
 * The disk of a program: "/mnt/hda/apps/core/x" -> "/mnt/hda", "/apps/x" -> ""
 * (the part before "/apps/"; a path without it: its directory)
 */
static void disk_of(const char *path, char *out, int size) {
    copy(out, path, size);
    for(char *p = out; *p; p++) {
        if(strncmp(p, "/apps/", 6) == 0) {
            *p = 0;
            return;
        }
    }
    char *slash = strrchr(out, '/');
    if(slash)
        *slash = 0;
}

static const char *load_config(const char *file) {
    if(file) {
        if(load_file(file))
            return file;
        printf("init: %s: cannot read it, using the built-in configuration\n", file);
    } else {
        if(load_file("/config/init.cfg"))
            return "/config/init.cfg";
        static char path[PATH_LEN + 16];
        if(self_disk[0]) {
            snprintf(path, sizeof(path), "%s/config/init.cfg", self_disk);
            if(load_file(path))
                return path;
        }
    }
    static char text[sizeof(builtin_config)];
    memcpy(text, builtin_config, sizeof(text));
    parse_text(text);
    return "built-in";
}

/**
 * Does the "when" field name word as a mode?
 */
static int names_mode(const char *when, const char *word) {
    char buf[128];
    copy(buf, when, sizeof(buf));
    char *s = buf;
    while(s && *s) {
        char *comma = strchr(s, ',');
        if(comma)
            *comma = 0;
        char *w = trim(s);
        if(*w && *w != '/' && *w != '!' && strcmp(w, word) == 0)
            return 1;
        s = comma ? comma + 1 : NULL;
    }
    return 0;
}

/**
 * Is the entry for the current mode, and do its path conditions hold?
 */
static int applies(entry_t *e) {
    char buf[128];
    copy(buf, e->when, sizeof(buf));
    int any_mode = 0, mode_ok = 0;
    char *s = buf;
    while(s && *s) {
        char *comma = strchr(s, ',');
        if(comma)
            *comma = 0;
        char *w = trim(s);
        if(*w == '/') {
            if(access(w, F_OK) != 0)
                return 0;
        } else if(*w == '!') {
            if(access(trim(w + 1), F_OK) == 0)
                return 0;
        } else if(*w) {
            any_mode = 1;
            if(strcmp(w, "*") == 0 || strcmp(w, mode) == 0)
                mode_ok = 1;
        }
        s = comma ? comma + 1 : NULL;
    }
    return any_mode ? mode_ok : strcmp(mode, "default") == 0;
}

/* ------------------------------------------------------------------------- */
/* Starting programs                                                         */
/* ------------------------------------------------------------------------- */

static int is_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/**
 * The path of a program: as it is with a '/', else the first directory of PATH
 * that has it (like execvp; PATH is /apps/core:/apps, see main)
 */
static int find_program(const char *name, char *out) {
    if(strchr(name, '/')) {
        copy(out, name, PATH_LEN);
        return is_file(out);
    }
    char *path = getenv("PATH");
    char dirs[PATH_LEN];
    copy(dirs, path ? path : "", sizeof(dirs));
    char *s = dirs;
    while(s && *s) {
        char *colon = strchr(s, ':');
        if(colon)
            *colon = 0;
        snprintf(out, PATH_LEN, "%s/%s", s, name);
        if(*s && is_file(out))
            return 1;
        s = colon ? colon + 1 : NULL;
    }
    return 0;
}

/**
 * PATH for init and everything it starts: the one from the kernel (/apps/core:/apps),
 * with the apps folders of init's own disk first when that is not the root disk
 * (root=tmpfs: init in /mnt/<disk>/apps/core)
 */
static void set_path() {
    char *old = getenv("PATH");
    static char path[1024];
    if(self_disk[0])
        snprintf(path, sizeof(path), "%s/apps/core:%s/apps:%s", self_disk, self_disk,
                 old && *old ? old : "/apps/core:/apps");
    else
        snprintf(path, sizeof(path), "%s", old && *old ? old : "/apps/core:/apps");
    setenv("PATH", path, 1);
}

/**
 * Splits a command into argv (in buf): words, "quoted" ones may have spaces
 */
static int split_args(char *buf, char **argv) {
    int n = 0;
    char *s = buf;
    while(*s && n < MAX_ARGS - 1) {
        while(*s == ' ' || *s == '\t')
            s++;
        if(*s == 0)
            break;
        char end = ' ';
        if(*s == '"') {
            end = '"';
            s++;
        }
        argv[n++] = s;
        while(*s && *s != end && !(end == ' ' && *s == '\t'))
            s++;
        if(*s)
            *s++ = 0;
    }
    argv[n] = NULL;
    return n;
}

/**
 * Starts the program of an entry. Returns its pid, 0 if it can't start
 */
static int start(entry_t *e) {
    static char buf[LINE_LEN];
    char *argv[MAX_ARGS];
    char path[PATH_LEN];
    copy(buf, e->command, sizeof(buf));
    if(split_args(buf, argv) == 0)
        return 0;
    if(!find_program(argv[0], path)) {
        printf("init: %s not found\n", argv[0]);
        return 0;
    }
    argv[0] = path;     // the full path, like the kernel gives (programs start themselves again)
    char tty[64] = "";
    if(e->tty[0]) {
        snprintf(tty, sizeof(tty), "/dev/%s", e->tty);
        if(access(tty, F_OK) != 0) {
            printf("init: %s: no %s\n", argv[0], tty);
            return 0;
        }
    }
    int pid = fork();
    if(pid < 0) {
        printf("init: %s: fork failed\n", argv[0]);
        return 0;
    }
    if(pid == 0) {
        // The child: init's signal handlers and blocked signals are not for it
        for(int sig = 1; sig < NSIG; sig++)
            signal(sig, SIG_DFL);
        sigset_t none = 0;
        sigprocmask(SIG_SETMASK, &none, NULL);
        if(tty[0]) {
            // Its own session: the terminal becomes its controlling terminal
            setsid();
            int fd = open(tty, O_RDWR);
            if(fd < 0)
                exit(127);
            ioctl(fd, TIOCSCTTY, 0);
            for(int i = 0; i < 3; i++)
                dup2(fd, i);
            if(fd > 2)
                close(fd);
        } else {
            setpgid(0, 0);
        }
        // It starts in the directory of its disk ("/", "/mnt/hda")
        char disk[PATH_LEN];
        disk_of(path, disk, sizeof(disk));
        chdir(disk[0] ? disk : "/");
        execve(path, argv, environ);
        printf("init: %s: %s\n", path, strerror(errno));
        exit(127);
    }
    e->pid = pid;
    return pid;
}

/**
 * Something ended: the entry it belongs to is told (respawn counts the ends)
 */
static void ended(int pid, int status) {
    for(int i = 0; i < nentries; i++) {
        entry_t *e = &entries[i];
        if(e->pid != pid)
            continue;
        e->pid = 0;
        char what[64];
        if(WIFSIGNALED(status))
            snprintf(what, sizeof(what), "signal %d", WTERMSIG(status));
        else
            snprintf(what, sizeof(what), "code %d", WEXITSTATUS(status));
        if(stopping || (e->action != A_RESPAWN && e->action != A_FALLBACK)) {
            printf("init: %s ended with %s\n", e->command, what);
            return;
        }
        unsigned long now = ticks();
        e->ends[e->count++ % MAX_RESTARTS] = now;
        if(e->count >= MAX_RESTARTS && now - e->ends[e->count % MAX_RESTARTS] < RESTART_WINDOW) {
            printf("init: %s ended %d times in a few seconds: not started again\n", e->command, MAX_RESTARTS);
            e->given_up = 1;
        } else {
            printf("init: %s ended with %s, starting it again\n", e->command, what);
        }
        return;
    }
}

/**
 * Removes the children that ended (orphans too). With block, waits for one first.
 * Returns the pid removed (0: none, -1: no children at all)
 */
static int reap(int block) {
    int status;
    int pid = waitpid(-1, &status, block ? 0 : WNOHANG);
    if(pid > 0)
        ended(pid, status);
    else if(pid < 0 && errno == ECHILD)
        return -1;
    return pid > 0 ? pid : 0;
}

/**
 * Runs an entry and waits for it (orphans that end meanwhile are removed too)
 */
static void run_wait(entry_t *e) {
    int pid = start(e);
    while(pid && e->pid == pid && !shutdown_req)
        if(reap(1) < 0)
            break;
}

/* ------------------------------------------------------------------------- */
/* Power off and reboot                                                      */
/* ------------------------------------------------------------------------- */

/**
 * Sends sig to every other program; returns how many got it
 */
static int signal_all(int sig) {
    static procinfo_t list[128];
    int n = proclist(list, 128), sent = 0;
    int me = getpid();
    for(int i = 0; i < n; i++) {
        if(list[i].kernel || list[i].pid == me || list[i].pid <= 1)
            continue;
        if(kill(list[i].pid, sig) == 0)
            sent++;
    }
    return sent;
}

static void wait_children(unsigned long ms) {
    unsigned long until = ticks() + ms;
    while(ticks() < until) {
        int r = reap(0);
        if(r < 0)
            return;
        if(r == 0)
            msleep(50);
    }
}

static void shutdown_system(int action) {
    const char *what = action == A_REBOOT ? "reboot" : "power off";
    printf("init: %s: stopping the programs\n", what);
    stopping = 1;
    for(int i = 0; i < nentries; i++) {
        if(entries[i].action == A_SHUTDOWN && applies(&entries[i]))
            run_wait(&entries[i]);
    }
    if(is_pid1) {
        if(signal_all(SIGTERM))
            wait_children(2000);
        if(signal_all(SIGKILL))
            wait_children(1000);
    }
    printf("init: %s\n", what);
    if(!is_pid1)
        exit(0);
    if(action == A_REBOOT)
        reboot();
    else
        poweroff();
    while(1)
        msleep(1000);
}

static void on_signal(int sig) {
    shutdown_req = (sig == SIGTERM) ? A_REBOOT : A_POWEROFF;
}

/* ------------------------------------------------------------------------- */

static void usage() {
    printf("usage: init [-f config] [-n] [mode ...]\n");
    exit(1);
}

int main(int argc, char **argv) {
    const char *file = NULL;
    int dry = 0;
    char *words[MAX_ARGS];
    int nwords = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-f") == 0 && i + 1 < argc)
            file = argv[++i];
        else if(strcmp(argv[i], "-n") == 0)
            dry = 1;
        else if(argv[i][0] == '-' && argv[i][1])
            usage();
        else if(nwords < MAX_ARGS)
            words[nwords++] = argv[i];
    }
    is_pid1 = getpid() == 1;
    if(argv[0][0] == '/')
        disk_of(argv[0], self_disk, sizeof(self_disk));
    set_path();

    const char *config = load_config(file);
    // The mode: the first argument that some entry names as one
    for(int w = 0; w < nwords && strcmp(mode, "default") == 0; w++)
        for(int i = 0; i < nentries; i++)
            if(names_mode(entries[i].when, words[w])) {
                mode = words[w];
                break;
            }
    printf("init: configuration %s, mode %s, PATH=%s\n", config, mode, getenv("PATH"));

    if(dry) {
        for(int i = 0; i < nentries; i++) {
            entry_t *e = &entries[i];
            if(applies(e))
                printf("%s:%s:%s\n", e->tty[0] ? e->tty : "console", action_names[e->action], e->command);
        }
        return 0;
    }

    signal(SIGTERM, on_signal);
    signal(SIGUSR1, on_signal);
    signal(SIGUSR2, on_signal);

    // sysinit first, then wait, once, poweroff and reboot in the order of the file
    for(int i = 0; i < nentries && !shutdown_req; i++)
        if(entries[i].action == A_SYSINIT && applies(&entries[i]))
            run_wait(&entries[i]);
    for(int i = 0; i < nentries && !shutdown_req; i++) {
        entry_t *e = &entries[i];
        if(!applies(e))
            continue;
        if(e->action == A_WAIT)
            run_wait(e);
        else if(e->action == A_ONCE)
            start(e);
        else if(e->action == A_POWEROFF || e->action == A_REBOOT)
            shutdown_system(e->action);
    }

    // The services, started again when they end
    while(1) {
        if(shutdown_req)
            shutdown_system(shutdown_req);
        int failed = 0;
        for(int i = 0; i < nentries; i++) {
            entry_t *e = &entries[i];
            if(e->action == A_RESPAWN && e->given_up && applies(e))
                failed = 1;
        }
        for(int i = 0; i < nentries; i++) {
            entry_t *e = &entries[i];
            if(stopping || e->pid || e->given_up || (e->action != A_RESPAWN && e->action != A_FALLBACK))
                continue;
            if(!applies(e) || (e->action == A_FALLBACK && !failed))
                continue;
            if(!start(e)) {
                e->given_up = 1;
                if(e->action == A_RESPAWN)
                    i = -1, failed = 1;     // the fallbacks may start now
            }
        }
        // Until something ends (or a signal); no children: wait for orphans
        if(reap(1) < 0)
            msleep(1000);
    }
}
