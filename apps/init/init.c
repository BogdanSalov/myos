/*
 * init: the first program (pid 1), /apps/core/init on the disk (the system
 * programs are in /apps/core). The kernel starts it last (kernel/proc/init.c) and it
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
 * names as a mode overrides boot_profile from init.cfg. Older configurations
 * without that setting keep the implicit "default" mode.
 *
 * The configuration: -f, else /config/init.cfg, else apps/init/init.cfg on the disk
 * init was started from (/mnt/<disk>/config/init.cfg), else the built-in one.
 * Format: see apps/init/init.cfg.
 * Commands without '/' are looked for in PATH, like execvp: /apps/core:/apps from
 * the kernel (with the apps folders of init's disk first, if it is not the root).
 *
 * Built on the kernel objects (libsys): entries are started
 * with mx_process_spawn (no fork) and watched through their process handles;
 * one wait set holds those, the restart timers (a service that keeps ending
 * soon after its start waits longer each time), the channels of the service
 * registry (every spawned program gets one as startup handle 0, see
 * libsys/svc.h) and an event the signal handlers set. SIGCHLD and waitpid
 * also reap adopted children.
 *
 * Signals: SIGTERM reboots, SIGUSR1 and SIGUSR2 power off (busybox init does the
 * same). Signals init doesn't catch can't end it (the kernel drops them).
 * Run as another pid (tests), power off and reboot only end init.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <signal.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <myos.h>
#include <proctext.h>
#include <libsys.h>

#define MAX_ENTRIES     48
#define MAX_ARGS        16
#define LINE_LEN        512
#define PATH_LEN        256
#define MAX_RESTARTS    3       // ends this many times in RESTART_WINDOW ms: given up
#define RESTART_WINDOW  5000
#define RESTART_DELAY   250     // ms before starting again a service that ended soon after its start,
#define RESTART_DELAY_MAX 8000  // doubled for each such end in a row, at most this
#define MAX_CLIENTS     40      // registry channels init serves
#define SYSTEM_CLIENTS  8       // of them only for the system: users can't use up all
#define MAX_SERVICES    24      // registered names
#define SYSTEM_SERVICES 12      // of them only for the system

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
    int running;
    int pid;                    // while running (spawn: -1 if unknown)
    mx_handle_t proc;           // spawned: its process handle
    mx_handle_t timer;          // the restart timer, made when first needed
    int restart_wait;           // the timer is armed: start again when it fires
    unsigned long started;      // ticks() of the last start
    int quick;                  // ends soon after the start, in a row
    int given_up;
    int count;
    unsigned long ends[MAX_RESTARTS];
} entry_t;

static entry_t entries[MAX_ENTRIES];
static int nentries;
static const char *mode = "default";
static char boot_profile[128];
static char self_disk[PATH_LEN];        // the disk of init: "" (root) or "/mnt/hda"
static int is_pid1;
static volatile int shutdown_req;       // A_POWEROFF or A_REBOOT, from a signal
static int stopping;                    // power off or reboot under way: nothing starts again

/* Regular boot and recovery when no configuration file is available. */
static const char builtin_config[] =
    "boot_profile = graphical\n"
    "      : *,/dev/fb                          : sysinit  : fontd --console\n"
    "      : *                          : respawn  : fontd\n"
    "      : *                          : respawn  : netd\n"
    "      : graphical,console,default  : respawn  : authd\n"
    "      : *                          : respawn  : audiod\n"
    "      : *                          : respawn  : clipd\n"
    "      : graphical,console,default,/dev/fb : respawn : seatd\n"
    "      : graphical,console,default,/dev/fb : respawn : consoled\n"
    "      : graphical,console,default,/config/applications : respawn : appd\n"
    "      : graphical,/dev/fb          : respawn  : login -a user compositor\n"
    "ttyS0 : graphical,console,default,!/dev/fb : respawn : login\n"
    "ttyS0 : graphical,console,default  : fallback : login\n"
    "console : single                   : respawn  : sh\n"
    "      : autotest                   : wait     : systest\n"
    "      : autotest                   : poweroff :\n";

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
 * 0 for a setting, comment or empty line, 1 for an entry, -1 for an error
 */
static int parse_line(char *line, int number) {
    char *s = trim(line);
    if(*s == 0 || *s == '#')
        return 0;
    /* Settings appear before the first colon. Commands may contain '='. */
    char *equals = strchr(s, '=');
    char *colon = strchr(s, ':');
    if(equals && (!colon || equals < colon)) {
        *equals = 0;
        char *value = trim(equals + 1);
        if(strcmp(trim(s), "boot_profile") != 0) {
            printf("init: config line %d: unknown setting '%s'\n", number, s);
            return -1;
        }
        if(!*value || strlen(value) >= sizeof(boot_profile)) {
            printf("init: config line %d: invalid boot_profile\n", number);
            return -1;
        }
        copy(boot_profile, value, sizeof(boot_profile));
        return 0;
    }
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
        if(*w && *w != '/' && *w != '!' && strcmp(w, "*") != 0 && strcmp(w, word) == 0)
            return 1;
        s = comma ? comma + 1 : NULL;
    }
    return 0;
}

static int known_mode(const char *word) {
    if(strcmp(word, "default") == 0)
        return 1;
    for(int i = 0; i < nentries; i++)
        if(names_mode(entries[i].when, word))
            return 1;
    return 0;
}

static const char *select_mode(char *const *words, int count) {
    for(int i = 0; i < count; i++)
        if(known_mode(words[i]))
            return words[i];
    if(boot_profile[0]) {
        if(known_mode(boot_profile))
            return boot_profile;
        printf("init: unknown boot_profile '%s', using default\n", boot_profile);
    }
    return "default";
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
 * PATH (and LD_LIBRARY_PATH) for init and everything it starts: the one from the kernel (/apps/core:/apps),
 * with the apps folders of init's own disk first when that is not the root disk
 * (root=tmpfs: init in /mnt/<disk>/apps/core). The shared libraries of those
 * programs are on that disk too: the dynamic linker only looks in /system/libs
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
    if(self_disk[0] && getenv("LD_LIBRARY_PATH") == NULL) {
        snprintf(path, sizeof(path), "%s/system/libs", self_disk);
        setenv("LD_LIBRARY_PATH", path, 1);
    }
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

/* ------------------------------------------------------------------------- */
/* The service registry                                                      */
/* ------------------------------------------------------------------------- */

/*
 * Every program init spawns gets startup handle 0: a channel to init (a
 * "client" here). Over it, it can register a name, connect to a registered
 * name or ask for another registry channel (libsys/svc.h has the protocol,
 * lib/libsys/src/svc.c the client calls). init keeps its end of each client
 * channel, with the subject it belongs to, and of each registered service's
 * channel; nothing else is kept.
 *
 * Whom a client speaks for is not what it says but what it holds: its channel
 * was made for a subject, by a program that had a handle to that subject.
 */

typedef struct {
    char name[MX_SVC_NAME_MAX];
    mx_handle_t ch;             // init's end: connections are sent here
    mx_koid_t owner;            // the subject that registered it, 0: the system
} service_t;

typedef struct {
    mx_handle_t ch;             // init's end
    mx_handle_t subject;        // whom it speaks for, MX_HANDLE_INVALID: the system
    mx_koid_t koid;             // of the subject, 0: the system
} client_t;

static client_t clients[MAX_CLIENTS];
static service_t services[MAX_SERVICES];

/**
 * A new registry channel for subject (moves here if it works; MX_HANDLE_INVALID:
 * the system): init keeps one end as a client, *theirs gets the other
 */
static mx_status_t client_new(mx_handle_t subject, mx_koid_t koid, mx_handle_t *theirs) {
    int slot = -1, room = 0;
    for(int i = 0; i < MAX_CLIENTS; i++) {
        if(clients[i].ch != MX_HANDLE_INVALID)
            continue;
        if(slot < 0)
            slot = i;
        room++;
    }
    if(room <= (koid ? SYSTEM_CLIENTS : 0))
        return MX_ERR_NO_RESOURCES;
    mx_handle_t mine;
    mx_status_t st = mx_channel_create(0, &mine, theirs);
    if(st == MX_OK)
        clients[slot] = (client_t) { mine, subject, koid };
    return st;
}

static void client_drop(int i) {
    mx_handle_close(clients[i].ch);
    if(clients[i].subject != MX_HANDLE_INVALID)
        mx_handle_close(clients[i].subject);
    clients[i] = (client_t) { MX_HANDLE_INVALID, MX_HANDLE_INVALID, 0 };
}

// A client's end without its process (spawn failed): taken back
static void client_forget(mx_handle_t theirs) {
    mx_handle_close(theirs);
    for(int i = 0; i < MAX_CLIENTS; i++) {
        mx_signals_t s = 0;
        if(clients[i].ch != MX_HANDLE_INVALID &&
           mx_object_wait_one(clients[i].ch, MX_SIGNAL_PEER_CLOSED, 0, &s) == MX_OK)
            client_drop(i);
    }
}

/**
 * CLONE: a channel for the client's own subject, or for the one it sent
 */
static mx_status_t client_clone(client_t *c, mx_handle_t given, mx_handle_t *theirs) {
    mx_object_info_t o;
    mx_subject_info_t info;
    if(given == MX_HANDLE_INVALID) {
        if(c->subject == MX_HANDLE_INVALID)
            return client_new(MX_HANDLE_INVALID, 0, theirs);
        given = c->subject;
    } else if(mx_object_get_info(given, &o) != MX_OK || o.type != MX_OBJ_TYPE_SUBJECT ||
              (o.rights & MX_RIGHTS_SUBJECT) != MX_RIGHTS_SUBJECT) {
        return MX_ERR_ACCESS_DENIED;    // not a proof that it may act for it
    }
    mx_status_t st = mx_subject_get_info(given, &info);
    if(st != MX_OK)
        return st;
    if(info.parent_koid == 0)
        return client_new(MX_HANDLE_INVALID, 0, theirs);
    mx_handle_t mine;
    st = mx_handle_duplicate(given, MX_RIGHTS_SUBJECT, &mine);
    if(st == MX_OK && (st = client_new(mine, info.koid, theirs)) != MX_OK)
        mx_handle_close(mine);
    return st;
}

// Is the service still there (its end of the channel open)?
static int service_alive(service_t *s) {
    return mx_object_wait_one(s->ch, MX_SIGNAL_PEER_CLOSED, 0, NULL) == MX_ERR_TIMED_OUT;
}

static void service_drop(service_t *s) {
    mx_handle_close(s->ch);
    s->ch = MX_HANDLE_INVALID;
    s->name[0] = 0;
}

static service_t *service_find(const char *name, mx_koid_t owner) {
    for(int i = 0; i < MAX_SERVICES; i++) {
        service_t *s = &services[i];
        if(s->ch == MX_HANDLE_INVALID || s->owner != owner || strcmp(s->name, name) != 0)
            continue;
        if(service_alive(s))
            return s;
        service_drop(s);
    }
    return NULL;
}

// The answer to a request; h (if any) goes with it, or is closed
static void reply(mx_handle_t c, mx_status_t status, mx_handle_t h) {
    mx_svc_msg_t m;
    memset(&m, 0, sizeof(m));
    m.op = MX_SVC_REPLY;
    m.status = status;
    int n = h != MX_HANDLE_INVALID;
    if(mx_channel_write(c, &m, sizeof(m), n ? &h : NULL, n) != MX_OK && n)
        mx_handle_close(h);
}

static mx_status_t svc_connect(client_t *c, const char *name, mx_handle_t *out) {
    // The system's services first; its programs never meet somebody else's
    service_t *s = service_find(name, 0);
    if(s == NULL && c->koid)
        s = service_find(name, c->koid);
    if(s == NULL)
        return MX_ERR_NOT_FOUND;
    mx_handle_t a, hv[2];
    int n = 1;
    mx_status_t st = mx_channel_create(0, &a, &hv[0]);
    if(st != MX_OK)
        return st;
    if(c->koid) {
        st = mx_handle_duplicate(c->subject, MX_RIGHTS_SUBJECT, &hv[1]);
        if(st != MX_OK) {
            mx_handle_close(a);
            mx_handle_close(hv[0]);
            return st;
        }
        n = 2;
    }
    mx_svc_msg_t m;
    memset(&m, 0, sizeof(m));
    m.op = MX_SVC_CONNECT;
    copy(m.name, s->name, sizeof(m.name));
    st = mx_channel_write(s->ch, &m, sizeof(m), hv, n);
    if(st != MX_OK) {
        mx_handle_close(a);
        for(int i = 0; i < n; i++)
            mx_handle_close(hv[i]);
        if(st == MX_ERR_PEER_CLOSED) {
            service_drop(s);
            st = MX_ERR_NOT_FOUND;
        }
        return st;
    }
    *out = a;
    return MX_OK;
}

static mx_status_t svc_register(client_t *c, const char *name, mx_handle_t *out) {
    if(name[0] == 0)
        return MX_ERR_INVALID_ARGS;
    if(service_find(name, 0) || (c->koid && service_find(name, c->koid)))
        return MX_ERR_ALREADY_EXISTS;
    int room = 0;
    for(int i = 0; i < MAX_SERVICES; i++)
        room += services[i].ch == MX_HANDLE_INVALID;
    if(c->koid && room <= SYSTEM_SERVICES)
        return MX_ERR_NO_RESOURCES;
    for(int i = 0; i < MAX_SERVICES; i++) {
        service_t *s = &services[i];
        if(s->ch != MX_HANDLE_INVALID)
            continue;
        mx_status_t st = mx_channel_create(0, &s->ch, out);
        if(st != MX_OK) {
            s->ch = MX_HANDLE_INVALID;
            return st;
        }
        copy(s->name, name, sizeof(s->name));
        s->owner = c->koid;
        return MX_OK;
    }
    return MX_ERR_NO_RESOURCES;
}

/**
 * One request of client i (or its end: the client is dropped)
 */
static void serve_client(int i) {
    client_t *cl = &clients[i];
    mx_handle_t c = cl->ch;
    mx_svc_msg_t m;
    mx_handle_t hv[4];
    uint32_t nb = 0, nh = 0;
    mx_status_t st = mx_channel_read(c, &m, sizeof(m), hv, 4, &nb, &nh);
    if(st == MX_ERR_SHOULD_WAIT)
        return;
    if(st != MX_OK) {
        // Gone, or a message too big for the protocol (it would stay queued)
        client_drop(i);
        return;
    }
    if(nb != sizeof(m)) {
        for(uint32_t k = 0; k < nh; k++)
            mx_handle_close(hv[k]);
        reply(c, MX_ERR_INVALID_ARGS, MX_HANDLE_INVALID);
        return;
    }
    m.name[MX_SVC_NAME_MAX - 1] = 0;
    mx_handle_t h = MX_HANDLE_INVALID;
    if(m.op == MX_SVC_CONNECT)
        st = svc_connect(cl, m.name, &h);
    else if(m.op == MX_SVC_REGISTER)
        st = svc_register(cl, m.name, &h);
    else if(m.op == MX_SVC_CLONE)
        st = client_clone(cl, nh ? hv[0] : MX_HANDLE_INVALID, &h);
    else
        st = MX_ERR_INVALID_ARGS;
    for(uint32_t k = 0; k < nh; k++)
        mx_handle_close(hv[k]);
    reply(c, st, st == MX_OK ? h : MX_HANDLE_INVALID);
}

/* ------------------------------------------------------------------------- */
/* Starting programs                                                         */
/* ------------------------------------------------------------------------- */

static void describe(int status, char *out, int size) {
    if(MX_WAIT_SIGNALED(status))
        snprintf(out, size, "signal %d", MX_WAIT_TERM_SIGNAL(status));
    else
        snprintf(out, size, "code %d", MX_WAIT_EXIT_CODE(status));
}

/* Bind the requested tty to the child's standard descriptors. A spawn
 * transfers the registry handle and acquires the tty in a new session. */
static mx_status_t spawn_on_tty(const char *tty, mx_spawn_t *spawn, mx_handle_t *proc) {
    int saved[3] = {-1, -1, -1};
    int changed = 0;
    int fd = -1;
    mx_status_t st = MX_OK;
    for(int i = 0; i < 3; i++) {
        saved[i] = fcntl(i, F_DUPFD_CLOEXEC, 3);
        if(saved[i] < 0 && errno != EBADF) {
            st = -errno;
            goto restore;
        }
    }
    fd = open(tty, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if(fd < 0) {
        st = -errno;
        goto restore;
    }
    /* Keep a separate source descriptor even if a standard fd was closed. */
    if(fd < 3) {
        int standard = fd;
        fd = fcntl(standard, F_DUPFD_CLOEXEC, 3);
        int error = errno;
        close(standard);
        if(fd < 0) {
            st = -error;
            goto restore;
        }
    }
    for(int i = 0; i < 3; i++) {
        if(dup2(fd, i) < 0) {
            st = -errno;
            goto restore;
        }
        changed++;
    }
    spawn->options = MX_SPAWN_NEW_SESSION;
    st = mx_spawn(spawn, proc);

restore:
    if(fd >= 0)
        close(fd);
    for(int i = 0; i < 3; i++) {
        if(i < changed) {
            if(saved[i] >= 0)
                dup2(saved[i], i);
            else
                close(i);
        }
        if(saved[i] >= 0)
            close(saved[i]);
    }
    return st;
}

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
    // It starts in the directory of its disk ("/", "/mnt/hda")
    char disk[PATH_LEN];
    disk_of(path, disk, sizeof(disk));
    e->started = ticks();

    mx_handle_t reg = MX_HANDLE_INVALID;
    if(client_new(MX_HANDLE_INVALID, 0, &reg) != MX_OK)
        reg = MX_HANDLE_INVALID;        // it runs without the registry
    mx_spawn_t s = { path, argv, environ, &reg, reg != MX_HANDLE_INVALID, MX_SPAWN_NEW_PGROUP,
                     disk[0] ? disk : "/" };
    mx_handle_t proc;
    mx_status_t st;
    if(e->tty[0]) {
        char tty[64];
        snprintf(tty, sizeof(tty), "/dev/%s", e->tty);
        st = spawn_on_tty(tty, &s, &proc);
    } else {
        st = mx_spawn(&s, &proc);
    }
    if(st != MX_OK) {
        printf("init: %s: %s\n", path, strerror(-st));
        if(reg != MX_HANDLE_INVALID)
            client_forget(reg);         // a failed spawn leaves it with init
        return 0;
    }
    mx_process_info_t info;
    e->pid = mx_process_get_info(proc, &info) == MX_OK ? info.pid : -1;
    e->proc = proc;
    e->running = 1;
    return 1;
}

/**
 * The program of an entry ended: respawn counts the ends, and starts it again
 * after a delay that grows while it keeps ending soon after the start
 */
static void ended(entry_t *e, int status) {
    if(e->proc != MX_HANDLE_INVALID)
        mx_handle_close(e->proc);
    e->proc = MX_HANDLE_INVALID;
    e->pid = 0;
    e->running = 0;
    char what[64];
    describe(status, what, sizeof(what));
    if(stopping || (e->action != A_RESPAWN && e->action != A_FALLBACK)) {
        printf("init: %s ended with %s\n", e->command, what);
        return;
    }
    unsigned long now = ticks();
    e->ends[e->count++ % MAX_RESTARTS] = now;
    if(e->count >= MAX_RESTARTS && now - e->ends[e->count % MAX_RESTARTS] < RESTART_WINDOW) {
        printf("init: %s ended %d times in a few seconds: not started again\n", e->command, MAX_RESTARTS);
        e->given_up = 1;
        return;
    }
    // Ended soon after the start: wait before the next try, longer each time
    e->quick = (now - e->started < RESTART_WINDOW) ? e->quick + 1 : 0;
    unsigned long delay = 0;
    if(e->quick) {
        delay = RESTART_DELAY << (e->quick - 1);
        if(delay > RESTART_DELAY_MAX)
            delay = RESTART_DELAY_MAX;
    }
    if(delay && e->timer == MX_HANDLE_INVALID && mx_timer_create(0, &e->timer) != MX_OK)
        e->timer = MX_HANDLE_INVALID;
    if(delay && e->timer != MX_HANDLE_INVALID &&
       mx_timer_start_once(e->timer, MX_MSEC(delay)) == MX_OK) {
        e->restart_wait = 1;
        printf("init: %s ended with %s, starting it again in %lu ms\n", e->command, what, delay);
    } else {
        printf("init: %s ended with %s, starting it again\n", e->command, what);
    }
}

/**
 * Removes the children that ended (orphans too, and those of entries).
 * Returns -1 when init has no children at all
 */
static int reap() {
    int status, pid;
    while((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for(int i = 0; i < nentries; i++) {
            entry_t *e = &entries[i];
            if(e->running && e->pid == pid) {
                ended(e, status);
                break;
            }
        }
    }
    return (pid < 0 && errno == ECHILD) ? -1 : 0;
}

/* ------------------------------------------------------------------------- */
/* The event loop                                                            */
/* ------------------------------------------------------------------------- */

/*
 * One wait for everything init watches: the process handles of the spawned
 * entries (TERMINATED), the restart timers (SIGNALED), the registry channels
 * (READABLE, PEER_CLOSED) and the event the signal handlers set (SIGCHLD:
 * orphans and children exited; SIGTERM, SIGUSR1/2: shutdown). The
 * set is built again for every wait: it is small, and nothing goes stale
 */
enum { W_WAKE, W_PROC, W_TIMER, W_CLIENT };
#define COOKIE(kind, i) (((uint64_t) (kind) << 32) | (uint32_t) (i))

static mx_handle_t wake = MX_HANDLE_INVALID;

static void on_signal(int sig) {
    if(sig != SIGCHLD)
        shutdown_req = (sig == SIGTERM) ? A_REBOOT : A_POWEROFF;
    if(wake != MX_HANDLE_INVALID)
        mx_object_signal(wake, 0, MX_SIGNAL_SIGNALED);
}

static void loop_once(mx_duration_t timeout) {
    mx_waitset_t ws;
    mx_waitset_init(&ws);
    if(wake != MX_HANDLE_INVALID)
        mx_waitset_add(&ws, wake, MX_SIGNAL_SIGNALED, COOKIE(W_WAKE, 0));
    for(int i = 0; i < nentries; i++) {
        entry_t *e = &entries[i];
        if(e->running && e->proc != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, e->proc, MX_SIGNAL_TERMINATED, COOKIE(W_PROC, i));
        if(e->restart_wait)
            mx_waitset_add(&ws, e->timer, MX_SIGNAL_SIGNALED, COOKIE(W_TIMER, i));
    }
    for(int i = 0; i < MAX_CLIENTS; i++)
        if(clients[i].ch != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, clients[i].ch, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, COOKIE(W_CLIENT, i));
    // No event (can't be): look at the children every second
    if(wake == MX_HANDLE_INVALID && (timeout < 0 || timeout > MX_SEC(1)))
        timeout = MX_SEC(1);

    static mx_wait_result_t res[MX_WAIT_MANY_MAX];
    uint32_t n = 0;
    mx_status_t st = mx_waitset_wait(&ws, timeout, res, MX_WAIT_MANY_MAX, &n);
    if(st != MX_OK && st != MX_ERR_TIMED_OUT && st != MX_ERR_INTERRUPTED && st != MX_ERR_CANCELED) {
        printf("init: wait: %s\n", mx_status_str(st));
        mx_nanosleep(MX_MSEC(100));
    }
    for(uint32_t k = 0; k < n; k++) {
        int kind = (int) (res[k].cookie >> 32), i = (int) (uint32_t) res[k].cookie;
        if(kind == W_PROC && entries[i].running && entries[i].proc == res[k].handle) {
            entry_t *e = &entries[i];
            mx_process_info_t info;
            int status = mx_process_get_info(e->proc, &info) == MX_OK ? info.status : 0;
            ended(e, status);
        } else if(kind == W_TIMER && entries[i].restart_wait) {
            mx_timer_ack(entries[i].timer, NULL);
            entries[i].restart_wait = 0;
        } else if(kind == W_CLIENT && clients[i].ch == res[k].handle) {
            serve_client(i);
        }
    }
    // The event first, then the children: a SIGCHLD after this sets it again
    if(wake != MX_HANDLE_INVALID)
        mx_object_signal(wake, MX_SIGNAL_SIGNALED, 0);
    reap();
}

/**
 * Runs an entry and waits for it (the loop goes on meanwhile: orphans,
 * registry requests)
 */
static void run_wait(entry_t *e) {
    if(!start(e))
        return;
    while(e->running && !shutdown_req)
        loop_once(MX_TIME_INFINITE);
}

/* ------------------------------------------------------------------------- */
/* Power off and reboot                                                      */
/* ------------------------------------------------------------------------- */

/**
 * Sends sig to every other program; returns how many got it
 */
static int signal_all(int sig) {
    static procinfo_t list[128];
    int n = proc_list(list, 128), sent = 0;
    int me = getpid();
    for(int i = 0; i < n; i++) {
        if(list[i].kernel || list[i].pid == me || list[i].pid <= 1)
            continue;
        if(kill(list[i].pid, sig) == 0)
            sent++;
    }
    return sent;
}

// Until every child ended, at most ms
static void wait_children(unsigned long ms) {
    unsigned long until = ticks() + ms;
    while(ticks() < until) {
        if(wake != MX_HANDLE_INVALID)
            mx_object_signal(wake, MX_SIGNAL_SIGNALED, 0);
        if(reap() < 0)
            return;
        unsigned long left = until - ticks();
        if(wake != MX_HANDLE_INVALID && (long) left > 0)
            mx_object_wait_one(wake, MX_SIGNAL_SIGNALED, MX_MSEC(left), NULL);
        else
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
    reboot(action == A_REBOOT ? RB_AUTOBOOT : RB_POWER_OFF);
    while(1)
        msleep(1000);
}

/* ------------------------------------------------------------------------- */

/**
 * Starts the respawn entries that don't run (and the fallbacks once a
 * respawn entry was given up)
 */
static void start_services() {
    int failed = 0;
    for(int i = 0; i < nentries; i++) {
        entry_t *e = &entries[i];
        if(e->action == A_RESPAWN && e->given_up && applies(e))
            failed = 1;
    }
    for(int i = 0; i < nentries; i++) {
        entry_t *e = &entries[i];
        if(stopping || e->running || e->restart_wait || e->given_up ||
           (e->action != A_RESPAWN && e->action != A_FALLBACK))
            continue;
        if(!applies(e) || (e->action == A_FALLBACK && !failed))
            continue;
        if(!start(e)) {
            e->given_up = 1;
            if(e->action == A_RESPAWN)
                i = -1, failed = 1;     // the fallbacks may start now
        }
    }
}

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
    mode = select_mode(words, nwords);
    printf("init: configuration %s, mode %s, PATH=%s\n", config, mode, getenv("PATH"));

    if(dry) {
        for(int i = 0; i < nentries; i++) {
            entry_t *e = &entries[i];
            if(applies(e))
                printf("%s:%s:%s\n", e->tty[0] ? e->tty : "console", action_names[e->action], e->command);
        }
        return 0;
    }

    if(mx_event_create(0, &wake) != MX_OK) {
        printf("init: no event object: waiting by polling\n");
        wake = MX_HANDLE_INVALID;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);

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
        start_services();
        loop_once(MX_TIME_INFINITE);
    }
}
