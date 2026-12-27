/*
 * authd: the user accounts (service "auth", protocol and client: lib/libauth).
 *
 *   authd [-d dir]
 *
 * The kernel has no users, only subjects (libsys, mx_subject_*). authd turns an
 * account into a subject: which files its programs can use, which privileges
 * they have, and the ids as the badge. Whoever proves to be the user gets a
 * handle to that subject and starts programs in it. A user has one subject
 * while authd runs, so the sessions of one user can work together (signals,
 * services a user's program registers).
 *
 * Accounts: /config/authd/accounts, closed to everybody but the system. A line
 * per account, "name:uid:gid:role:home:shell:password:new name:desktop". The
 * password is hashed with crypt ($6$: SHA-512, salted), empty: none. An account
 * without a password can only be used at the consoles and the login screen (they
 * run as the system). New name: one that waits (settle). Desktop: "desktop" for
 * the account whose desktop comes first at the start, "automatic" if it also opens
 * without its password. The last two may be missing. Every change
 * writes a new file and renames it. For the C library (getpwnam, getpwuid)
 * authd writes the open part to /config/authd/passwd and /config/authd/group.
 *
 * With no accounts file (a new disk) there are two accounts without passwords:
 * root (system) and user (admin), whose desktop starts by itself (core/greeter).
 *
 * -d: everything under dir instead of / (tests).
 *
 * A wrong password is answered after a delay; the other clients are served
 * meanwhile, and each subject has only a few connections.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <libsys.h>
#include <auth.h>
#include <myos_paths.h>

#define MAX_ACCOUNTS    32
#define MAX_CLIENTS     16
#define CLIENTS_EACH    4       // connections of one subject (the system: all)
#define FAIL_DELAY      MX_MSEC(1000)
#define HASH_MAX        128
#define FIRST_UID       1000
#define DB_DIR          "/config/authd"
#define DB_FILE         "/config/authd/accounts"
#define DB_NEW          "/config/authd/accounts.new"

typedef struct {
    auth_user_t u;              // name "": the slot is free
    char hash[HASH_MAX];
    mx_handle_t subject;        // made at the first session
} account_t;

typedef struct {
    mx_handle_t ch;             // MX_HANDLE_INVALID: free
    int system;
    mx_koid_t koid;             // its subject
    uint32_t uid;
    mx_time_t reply_at;         // a delayed answer waits until then (0: none)
    auth_reply_t reply;
} client_t;

static account_t accounts[MAX_ACCOUNTS];
static client_t clients[MAX_CLIENTS];
static const char *prefix = "";

static void wipe(void *p, size_t n) {
    for(volatile char *c = p; n; n--)
        *c++ = 0;
}

static char *under(char *out, size_t size, const char *path) {
    snprintf(out, size, "%s%s", prefix, path);
    return out;
}

/* ------------------------------------------------------------------------- */
/* Accounts                                                                  */
/* ------------------------------------------------------------------------- */

static account_t *by_name(const char *name) {
    for(int i = 0; i < MAX_ACCOUNTS; i++)
        if(name[0] && strcmp(accounts[i].u.name, name) == 0)
            return &accounts[i];
    return NULL;
}

static account_t *by_uid(uint32_t uid) {
    for(int i = 0; i < MAX_ACCOUNTS; i++)
        if(accounts[i].u.name[0] && accounts[i].u.uid == uid)
            return &accounts[i];
    return NULL;
}

// Lower case letters, digits, '_' and '-', not a digit or '-' first: safe as a
// directory, in the files of accounts and in /proc
static int valid_name(const char *s) {
    if(!((s[0] >= 'a' && s[0] <= 'z') || s[0] == '_'))
        return 0;
    size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789_-");
    return s[n] == 0 && n < AUTH_NAME_MAX;
}

// Another account than but has the name, or gets it soon
static int name_taken(const char *name, const account_t *but) {
    for(int i = 0; i < MAX_ACCOUNTS; i++) {
        const account_t *a = &accounts[i];
        if(a != but && a->u.name[0] && (strcmp(a->u.name, name) == 0 || strcmp(a->u.new_name, name) == 0))
            return 1;
    }
    return 0;
}

// The account whose desktop comes first: the chosen one, else the oldest that isn't
// of the system (those have no desktop). NULL: there is none
static account_t *desktop_account(void) {
    account_t *first = NULL;
    for(int i = 0; i < MAX_ACCOUNTS; i++) {
        account_t *a = &accounts[i];
        if(!a->u.name[0] || a->u.role == AUTH_ROLE_SYSTEM)
            continue;
        if(a->u.flags & AUTH_USER_DESKTOP)
            return a;
        if(first == NULL || a->u.uid < first->u.uid)
            first = a;
    }
    return first;
}

static account_t *add_account(const char *name, uint32_t uid, uint32_t gid, uint32_t role, const char *home) {
    if(!valid_name(name) || by_name(name) || by_uid(uid))
        return NULL;
    for(int i = 0; i < MAX_ACCOUNTS; i++) {
        account_t *a = &accounts[i];
        if(a->u.name[0])
            continue;
        memset(a, 0, sizeof(*a));
        snprintf(a->u.name, sizeof(a->u.name), "%s", name);
        a->u.uid = uid;
        a->u.gid = gid;
        a->u.role = role;
        snprintf(a->u.home, sizeof(a->u.home), "%s", home);
        snprintf(a->u.shell, sizeof(a->u.shell), MYOS_SH);
        a->u.flags = AUTH_USER_NO_PASSWORD;
        a->subject = MX_HANDLE_INVALID;
        return a;
    }
    return NULL;
}

/**
 * Replaces a file: a new one is written first, then renamed over it, so a
 * power cut leaves the old or the new one
 */
static int replace_file(const char *path, const char *tmp, const char *text) {
    char p[256], t[256];
    under(p, sizeof(p), path);
    under(t, sizeof(t), tmp);
    int fd = open(t, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    size_t len = strlen(text), done = 0;
    while(fd >= 0 && done < len) {
        ssize_t n = write(fd, text + done, len - done);
        if(n <= 0)
            break;
        done += n;
    }
    int ok = fd >= 0 && done == len && fsync(fd) == 0;
    if(fd >= 0)
        ok = close(fd) == 0 && ok;
    if(!ok || rename(t, p) < 0) {
        fprintf(stderr, "authd: %s: %s\n", p, strerror(errno));
        return 0;
    }
    return 1;
}

static int save(void) {
    static char db[MAX_ACCOUNTS * 512], passwd[MAX_ACCOUNTS * 320], group[MAX_ACCOUNTS * 64];
    int d = 0, p = 0, g = 0;
    db[0] = passwd[0] = group[0] = 0;
    for(int i = 0; i < MAX_ACCOUNTS; i++) {
        account_t *a = &accounts[i];
        auth_user_t *u = &a->u;
        if(!u->name[0])
            continue;
        d += snprintf(db + d, sizeof(db) - d, "%s:%u:%u:%s:%s:%s:%s:%s:%s\n", u->name, u->uid, u->gid,
                      auth_role_name(u->role), u->home, u->shell, a->hash, u->new_name,
                      !(u->flags & AUTH_USER_DESKTOP) ? "" :
                      u->flags & AUTH_USER_AUTOMATIC ? "automatic" : "desktop");
        p += snprintf(passwd + p, sizeof(passwd) - p, "%s:x:%u:%u::%s:%s\n", u->name, u->uid, u->gid,
                      u->home, u->shell);
        g += snprintf(group + g, sizeof(group) - g, "%s:x:%u:\n", u->name, u->gid);
    }
    int ok = replace_file(DB_FILE, DB_NEW, db);
    wipe(db, sizeof(db));
    if(ok) {
        replace_file("/config/authd/passwd", "/config/authd/passwd.new", passwd);
        replace_file("/config/authd/group", "/config/authd/group.new", group);
    }
    return ok;
}

// "name:uid:gid:role:home:shell:hash:new name:desktop"
static void load_line(char *line) {
    char *f[9];
    for(int i = 0; i < 9; i++)
        f[i] = strsep(&line, ":");
    uint32_t role;
    if(f[6] == NULL || !auth_role_parse(f[3], &role) || f[4][0] != '/' || f[5][0] != '/' ||
       strlen(f[6]) >= HASH_MAX) {
        fprintf(stderr, "authd: a wrong line in %s\n", DB_FILE);
        return;
    }
    account_t *a = add_account(f[0], strtoul(f[1], NULL, 10), strtoul(f[2], NULL, 10), role, f[4]);
    if(a == NULL)
        return;
    snprintf(a->u.shell, sizeof(a->u.shell), "%s", f[5]);
    strcpy(a->hash, f[6]);
    a->u.flags = a->hash[0] ? 0 : AUTH_USER_NO_PASSWORD;
    if(f[7] && valid_name(f[7]))
        strcpy(a->u.new_name, f[7]);
    if(f[8] && strcmp(f[8], "automatic") == 0)
        a->u.flags |= AUTH_USER_DESKTOP | AUTH_USER_AUTOMATIC;
    else if(f[8] && strcmp(f[8], "desktop") == 0)
        a->u.flags |= AUTH_USER_DESKTOP;
}

/**
 * Reads the accounts: 1, 0 if there is no such file, -1 if it can't be read
 */
static int load(const char *name) {
    static char text[MAX_ACCOUNTS * 512];
    char path[256];
    int fd = open(under(path, sizeof(path), name), O_RDONLY | O_CLOEXEC);
    if(fd < 0)
        return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
    ssize_t n, len = 0;
    while((n = read(fd, text + len, sizeof(text) - 1 - len)) > 0)
        len += n;
    close(fd);
    if(n < 0)
        return -1;
    text[len] = 0;
    char *rest = text, *line;
    while((line = strsep(&rest, "\n")) != NULL)
        if(line[0] && line[0] != '#')
            load_line(line);
    wipe(text, sizeof(text));
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Home directories                                                          */
/* ------------------------------------------------------------------------- */

static void make_dir(const char *path) {
    char p[256];
    if(mkdir(under(p, sizeof(p), path), 0755) < 0 && errno != EEXIST)
        fprintf(stderr, "authd: %s: %s\n", p, strerror(errno));
}

static void make_home(const auth_user_t *u) {
    static const char *const dirs[] = { "Desktop", "Documents" };
    char path[256], full[256];
    struct stat st;
    make_dir("/home");
    if(stat(under(full, sizeof(full), u->home), &st) == 0)
        return;
    make_dir(u->home);
    for(int i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/%s", u->home, dirs[i]);
        make_dir(path);
    }
}

/**
 * A disk from before there were users has the files of its only one in
 * /Desktop and /Documents: they go to the home directory of user
 */
static void adopt_files(const auth_user_t *u) {
    static const char *const files[][2] = {
        { "/Desktop", "/Desktop" }, { "/Documents", "/Documents" },
        { "/config/shell/desktop-layout.cfg", "/.desktop-layout.cfg" },
    };
    char from[256], to[256], path[256];
    for(int i = 0; i < 3; i++) {
        snprintf(path, sizeof(path), "%s%s", u->home, files[i][1]);
        // Replaces only the empty directories made just now
        if(rename(under(from, sizeof(from), files[i][0]), under(to, sizeof(to), path)) < 0 && errno != ENOENT)
            fprintf(stderr, "authd: %s stays there: %s\n", from, strerror(errno));
    }
}

/* ------------------------------------------------------------------------- */
/* Subjects                                                                  */
/* ------------------------------------------------------------------------- */

/**
 * The subject of an account. The system's accounts have the system's own. The
 * others see every directory and read the system's files, but change only their
 * own; what is in the accounts, the network's configuration (passphrases), the
 * devices and the home directories of others is closed to them.
 * The names of the closed paths are plain 8.3 ones, as the kernel wants
 */
static mx_status_t subject_of(account_t *a, mx_handle_t *out) {
    if(a->subject == MX_HANDLE_INVALID) {
        if(a->u.role == AUTH_ROLE_SYSTEM) {
            mx_status_t st = mx_subject_self(&a->subject);
            if(st != MX_OK)
                return st;
        } else {
            const uint32_t rw = MX_PATH_READ | MX_PATH_WRITE;
            int admin = a->u.role == AUTH_ROLE_ADMIN;
            const mx_subject_rule_t rules[] = {
                { "/", MX_PATH_READ, 0 },
                { "/config/authd", MX_PATH_LIST, 0 },
                { "/config/authd/passwd", MX_PATH_READ, 0 },
                { "/config/authd/group", MX_PATH_READ, 0 },
                { "/config/netd", MX_PATH_LIST, 0 },
                // What musl's resolver reads (getaddrinfo, getservbyname)
                { "/config/netd/dns.cfg", MX_PATH_READ, 0 },
                { "/config/netd/hosts", MX_PATH_READ, 0 },
                { "/config/netd/services", MX_PATH_READ, 0 },
                { "/root", MX_PATH_LIST, 0 },
                { "/home", MX_PATH_LIST, 0 },
                { a->u.home, rw, 0 },
                { "/tmp", rw, 0 },
                { "/mnt", admin ? rw : MX_PATH_READ, 0 },
                { "/dev", MX_PATH_LIST, 0 },
                { "/dev/null", rw, 0 },
                { "/dev/zero", rw, 0 },
                { "/dev/random", rw, 0 },
                { "/dev/urandom", rw, 0 },
                { "/dev/tty", rw, 0 },
                { "/dev/ptmx", rw, 0 },
                { "/dev/pts", rw, 0 },
                { "/dev/shm", rw, 0 },
            };
            mx_subject_args_t args = {
                .options = MX_SUBJECT_SET_IDENTITY,
                .parent = MX_HANDLE_INVALID,
                .privs = MX_PRIV_INSPECT | (admin ? MX_PRIV_NET | MX_PRIV_POWER : 0),
                .badge = ((uint64_t) a->u.gid << 32) | a->u.uid,
                .rules = rules,
                .num_rules = sizeof(rules) / sizeof(rules[0]),
            };
            strcpy(args.name, a->u.name);
            mx_status_t st = mx_subject_create(&args, &a->subject);
            if(st != MX_OK)
                return st;
        }
    }
    return mx_handle_duplicate(a->subject, MX_RIGHT_SAME_RIGHTS, out);
}

/* ------------------------------------------------------------------------- */
/* Passwords                                                                 */
/* ------------------------------------------------------------------------- */

static int same(const char *a, const char *b) {
    size_t n = strlen(a), diff = n ^ strlen(b);
    for(size_t i = 0; i < n && b[i]; i++)
        diff |= (unsigned char) (a[i] ^ b[i]);
    return diff == 0;
}

// a NULL (no such account): takes as long as a wrong password
static int password_ok(const account_t *a, const char *password) {
    const char *h = crypt(password, a && a->hash[0] ? a->hash : "$6$................$");
    return a && a->hash[0] && h && h[0] != '*' && same(h, a->hash);
}

static int set_password(account_t *a, const char *password) {
    char old[HASH_MAX];
    strcpy(old, a->hash);
    if(password[0]) {
        static const char digits[] = "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
        unsigned char r[16];
        char salt[32] = "$6$";
        if(getrandom(r, sizeof(r), 0) != sizeof(r))
            return 0;
        for(int i = 0; i < 16; i++)
            salt[3 + i] = digits[r[i] & 63];
        strcpy(salt + 19, "$");
        const char *h = crypt(password, salt);
        if(h == NULL || h[0] == '*' || strlen(h) >= HASH_MAX)
            return 0;
        strcpy(a->hash, h);
    } else {
        a->hash[0] = 0;
    }
    if(!save()) {
        strcpy(a->hash, old);
        return 0;
    }
    a->u.flags = (a->u.flags & ~AUTH_USER_NO_PASSWORD) | (a->hash[0] ? 0 : AUTH_USER_NO_PASSWORD);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Another name                                                              */
/* ------------------------------------------------------------------------- */

/**
 * Programs of the user run (or we can't tell): they live in the home directory,
 * and the rules of their subject have its path
 */
static int busy(const account_t *a) {
    if(a->u.role == AUTH_ROLE_SYSTEM)
        return 0;               // in the subject of the system: no rules
    mx_handle_t sys;
    if(mx_system_open(&sys) != MX_OK)
        return 1;
    uint32_t count = 0, room = 0, available = 0;
    mx_process_record_t *p = NULL;
    mx_status_t st;
    // Programs may start between the two calls
    while((st = mx_object_query(sys, MX_INFO_PROCESSES, p, (uint64_t) room * sizeof(*p), &count, &available)) == MX_OK &&
          available > room) {
        room = available + 8;
        mx_process_record_t *more = realloc(p, room * sizeof(*p));
        if(more == NULL) {
            st = MX_ERR_NO_MEMORY;
            break;
        }
        p = more;
    }
    mx_handle_close(sys);
    int found = st != MX_OK;
    for(uint32_t i = 0; i < count && !found; i++)
        found = p[i].state != MX_PROCESS_STOPPED && auth_badge_uid(p[i].subject_badge) == a->u.uid;
    free(p);
    return found;
}

/**
 * Gives an account the new name it waits for, and /home/<name> too. The power may
 * go off between the two: then the directory has its new name already
 */
static int rename_now(account_t *a) {
    auth_user_t old = a->u;
    char home[AUTH_PATH_MAX], from[256], to[256];
    struct stat st;
    int moved = 0;
    snprintf(home, sizeof(home), "/home/%s", old.name);
    if(strcmp(home, old.home) == 0) {
        snprintf(home, sizeof(home), "/home/%s", old.new_name);
        under(from, sizeof(from), old.home);
        under(to, sizeof(to), home);
        int there = stat(to, &st) == 0;
        if(stat(from, &st) < 0)
            strcpy(a->u.home, home);
        else if(!there && rename(from, to) == 0) {
            strcpy(a->u.home, home);
            moved = 1;
        } else
            fprintf(stderr, "authd: %s stays the home directory of %s: %s\n", from, old.new_name,
                    there ? "the other one exists" : strerror(errno));
    }
    strcpy(a->u.name, old.new_name);
    a->u.new_name[0] = 0;
    if(!save()) {
        a->u = old;
        if(moved)
            rename(to, from);
        return 0;
    }
    // The next session needs one with the new name and path
    if(a->subject != MX_HANDLE_INVALID)
        mx_handle_close(a->subject);
    a->subject = MX_HANDLE_INVALID;
    return 1;
}

// Renames the accounts that wait for it and whose programs have ended
static void settle(void) {
    for(int i = 0; i < MAX_ACCOUNTS; i++)
        if(accounts[i].u.name[0] && accounts[i].u.new_name[0] && !busy(&accounts[i]))
            rename_now(&accounts[i]);
}

static mx_status_t do_rename(account_t *a, const char *name) {
    char old[AUTH_NAME_MAX];
    if(a == NULL)
        return MX_ERR_NOT_FOUND;
    if(a->u.uid == 0)
        return MX_ERR_NOT_PERMITTED;    // su and the consoles look for root by its name
    if(!valid_name(name))
        return MX_ERR_INVALID_ARGS;
    if(name_taken(name, a))
        return MX_ERR_ALREADY_EXISTS;
    strcpy(old, a->u.new_name);
    strcpy(a->u.new_name, strcmp(name, a->u.name) == 0 ? "" : name);
    if(!save()) {
        strcpy(a->u.new_name, old);
        return MX_ERR_IO;
    }
    settle();
    return MX_OK;
}

/* ------------------------------------------------------------------------- */
/* Requests                                                                  */
/* ------------------------------------------------------------------------- */

static mx_status_t do_add(const char *name, uint32_t role, auth_user_t *out) {
    char home[AUTH_PATH_MAX];
    uint32_t uid = FIRST_UID;
    if(role > AUTH_ROLE_USER || !valid_name(name))
        return MX_ERR_INVALID_ARGS;
    if(name_taken(name, NULL))
        return MX_ERR_ALREADY_EXISTS;
    snprintf(home, sizeof(home), "/home/%s", name);
    for(int i = 0; i < MAX_ACCOUNTS; i++) {
        const auth_user_t *u = &accounts[i].u;
        if(!u->name[0])
            continue;
        if(u->uid >= uid)
            uid = u->uid + 1;
        if(strcmp(u->home, home) == 0)  // of one that was renamed and kept it
            return MX_ERR_ALREADY_EXISTS;
    }
    account_t *a = add_account(name, uid, uid, role, home);
    if(a == NULL)
        return MX_ERR_NO_RESOURCES;
    if(!save()) {
        a->u.name[0] = 0;
        return MX_ERR_IO;
    }
    make_home(&a->u);
    *out = a->u;
    return MX_OK;
}

static mx_status_t do_remove(const char *name) {
    account_t *a = by_name(name);
    if(a == NULL)
        return MX_ERR_NOT_FOUND;
    if(a->u.uid == 0)
        return MX_ERR_NOT_PERMITTED;    // somebody must be able to manage the rest
    account_t old = *a;
    a->u.name[0] = 0;
    if(!save()) {
        *a = old;
        return MX_ERR_IO;
    }
    if(old.subject != MX_HANDLE_INVALID)
        mx_handle_close(old.subject);
    wipe(a, sizeof(*a));
    return MX_OK;
}

static mx_status_t do_set_desktop(account_t *a, uint32_t flags) {
    uint32_t old[MAX_ACCOUNTS];
    if(a == NULL)
        return MX_ERR_NOT_FOUND;
    if(a->u.role == AUTH_ROLE_SYSTEM)
        return MX_ERR_NOT_PERMITTED;
    for(int i = 0; i < MAX_ACCOUNTS; i++) {
        old[i] = accounts[i].u.flags;
        accounts[i].u.flags &= ~(AUTH_USER_DESKTOP | AUTH_USER_AUTOMATIC);
    }
    a->u.flags |= AUTH_USER_DESKTOP | (flags & AUTH_USER_AUTOMATIC);
    if(save())
        return MX_OK;
    for(int i = 0; i < MAX_ACCOUNTS; i++)
        accounts[i].u.flags = old[i];
    return MX_ERR_IO;
}

// What a client may know about an account: which ones are open is nobody else's business
static mx_status_t tell(const client_t *c, const account_t *a, auth_user_t *out) {
    if(a == NULL)
        return MX_ERR_NOT_FOUND;
    *out = a->u;
    if(a == desktop_account())
        out->flags |= AUTH_USER_DESKTOP;
    if(!c->system && a->u.uid != c->uid)
        out->flags = 0;
    return MX_OK;
}

static int is_admin(const client_t *c) {
    const account_t *a = c->system ? NULL : by_uid(c->uid);
    return a && a->u.role == AUTH_ROLE_ADMIN;
}

// The account is the client's own, and the password (if it has one) is right
static int proves(const client_t *c, const account_t *a, const char *password) {
    return a && !c->system && a->u.uid == c->uid && (!a->hash[0] || password_ok(a, password));
}

/**
 * One request. *h: a handle that goes with the answer. 1: a wrong password,
 * the answer waits
 */
static int serve(client_t *c, auth_request_t *req, auth_reply_t *rep, mx_handle_t *h) {
    account_t *a = by_name(req->name);     // before settle: it may be renamed now
    settle();
    rep->status = MX_ERR_ACCESS_DENIED;
    switch(req->op) {
        case AUTH_OP_LOGIN:
            // Without a password the account is open to who sits at a console:
            // login asks as the system. Programs of other users can't use it
            if(!(a && !a->hash[0] && c->system) && !password_ok(a, req->password))
                return 1;
            break;
        case AUTH_OP_SESSION:
            if(!c->system)
                return 0;
            if(a == NULL) {
                rep->status = MX_ERR_NOT_FOUND;
                return 0;
            }
            break;
        case AUTH_OP_LOOKUP:
            if(!req->name[0])
                a = by_uid(req->uid);
            rep->status = tell(c, a, &rep->user);
            return 0;
        case AUTH_OP_LIST: {
            uint32_t n = req->uid;
            a = NULL;
            for(int i = 0; i < MAX_ACCOUNTS && a == NULL; i++)
                if(accounts[i].u.name[0] && n-- == 0)
                    a = &accounts[i];
            rep->status = tell(c, a, &rep->user);
            return 0;
        }
        case AUTH_OP_DESKTOP:
            rep->status = tell(c, desktop_account(), &rep->user);
            return 0;
        case AUTH_OP_SET_DESKTOP:
            if(!c->system) {
                if(!is_admin(c))
                    return 0;
                // Or its programs could open the desktop of somebody else to
                // whoever starts the computer
                if((req->flags & AUTH_USER_AUTOMATIC) && !proves(c, a, req->password))
                    return 1;
            }
            rep->status = do_set_desktop(a, req->flags);
            return 0;
        case AUTH_OP_RENAME:
            if(!c->system) {
                if(!is_admin(c))
                    return 0;
                if(!proves(c, a, req->password))
                    return 1;
            }
            rep->status = do_rename(a, req->new_name);
            if(rep->status == MX_OK)
                tell(c, a, &rep->user);
            return 0;
        case AUTH_OP_SET_PASSWORD:
            if(!c->system && !proves(c, a, req->password))
                return 1;
            rep->status = a == NULL ? MX_ERR_NOT_FOUND : set_password(a, req->new_password) ? MX_OK : MX_ERR_IO;
            return 0;
        case AUTH_OP_ADD:
            if(c->system)
                rep->status = do_add(req->name, req->role, &rep->user);
            return 0;
        case AUTH_OP_REMOVE:
            if(c->system)
                rep->status = do_remove(req->name);
            return 0;
        default:
            rep->status = MX_ERR_INVALID_ARGS;
            return 0;
    }
    // A session
    make_home(&a->u);
    rep->status = subject_of(a, h);
    rep->user = a->u;
    return 0;
}

static void client_drop(client_t *c) {
    mx_handle_close(c->ch);
    memset(c, 0, sizeof(*c));
}

static void client_read(client_t *c) {
    auth_request_t req;
    mx_handle_t hv[4], h = MX_HANDLE_INVALID;
    uint32_t nb = 0, nh = 0;
    mx_status_t st = mx_channel_read(c->ch, &req, sizeof(req), hv, 4, &nb, &nh);
    if(st == MX_ERR_SHOULD_WAIT)
        return;
    for(uint32_t i = 0; st == MX_OK && i < nh; i++)
        mx_handle_close(hv[i]);
    if(st != MX_OK || nb != sizeof(req)) {
        client_drop(c);
        return;
    }
    req.name[sizeof(req.name) - 1] = 0;
    req.password[sizeof(req.password) - 1] = 0;
    req.new_password[sizeof(req.new_password) - 1] = 0;
    req.new_name[sizeof(req.new_name) - 1] = 0;
    memset(&c->reply, 0, sizeof(c->reply));
    c->reply.op = req.op;
    int wrong = serve(c, &req, &c->reply, &h);
    wipe(&req, sizeof(req));
    if(wrong) {
        c->reply_at = mx_deadline_after(FAIL_DELAY);
        return;
    }
    if(mx_channel_write(c->ch, &c->reply, sizeof(c->reply), h != MX_HANDLE_INVALID ? &h : NULL,
                        h != MX_HANDLE_INVALID) != MX_OK) {
        if(h != MX_HANDLE_INVALID)
            mx_handle_close(h);
        client_drop(c);
    }
}

static void accept_client(mx_handle_t service) {
    mx_handle_t ch, subject;
    if(mx_svc_accept_client(service, 0, &ch, &subject) != MX_OK)
        return;
    mx_subject_info_t info;
    memset(&info, 0, sizeof(info));
    int system = subject == MX_HANDLE_INVALID, same_subject = 0;
    client_t *free_slot = NULL;
    mx_status_t st = system ? MX_OK : mx_subject_get_info(subject, &info);
    if(!system)
        mx_handle_close(subject);
    for(int i = 0; i < MAX_CLIENTS; i++) {
        if(clients[i].ch == MX_HANDLE_INVALID)
            free_slot = free_slot ? free_slot : &clients[i];
        else if(!system && !clients[i].system && clients[i].koid == info.koid)
            same_subject++;
    }
    if(st != MX_OK || free_slot == NULL || same_subject >= CLIENTS_EACH) {
        mx_handle_close(ch);
        return;
    }
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->ch = ch;
    free_slot->system = system;
    free_slot->koid = info.koid;
    free_slot->uid = auth_badge_uid(info.badge);
}

int main(int argc, char **argv) {
    if(argc == 3 && strcmp(argv[1], "-d") == 0) {
        prefix = argv[2];
    } else if(argc != 1) {
        fprintf(stderr, "usage: authd [-d dir]\n");
        return 2;
    }
    mx_handle_t root, service;
    mx_status_t st = mx_svc_root(&root);
    if(st == MX_OK)
        st = mx_svc_register(root, AUTH_SERVICE_NAME, &service);
    if(st != MX_OK) {
        fprintf(stderr, "authd: can't register service '%s': %s\n", AUTH_SERVICE_NAME, strerror(-st));
        return 1;
    }
    make_dir("/config");
    make_dir(DB_DIR);
    // Only the new file: the power went off while the old one was being replaced
    int r = load(DB_FILE);
    if(r == 0)
        r = load(DB_NEW);
    if(r < 0) {
        // Not a new disk: accounts without passwords would open it to everybody
        fprintf(stderr, "authd: can't read %s: %s\n", DB_FILE, strerror(errno));
        return 1;
    }
    if(r == 0) {
        add_account("root", 0, 0, AUTH_ROLE_SYSTEM, "/root");
        account_t *user = add_account("user", FIRST_UID, FIRST_UID, AUTH_ROLE_ADMIN, "/home/user");
        make_home(&user->u);
        adopt_files(&user->u);
        printf("authd: new accounts root and user, without passwords (set them with passwd)\n");
    }
    // Also after a start with only the new file, or without /config/authd/passwd
    save();

    while(1) {
        mx_waitset_t ws;
        mx_wait_result_t res[1 + MAX_CLIENTS];
        uint32_t n = 0;
        mx_time_t now = mx_clock_get_monotonic();
        mx_duration_t timeout = MX_TIME_INFINITE;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, service, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        for(int i = 0; i < MAX_CLIENTS; i++) {
            client_t *c = &clients[i];
            if(c->ch != MX_HANDLE_INVALID && c->reply_at && now >= c->reply_at) {
                c->reply_at = 0;
                if(mx_channel_write(c->ch, &c->reply, sizeof(c->reply), NULL, 0) != MX_OK)
                    client_drop(c);
            }
            if(c->ch == MX_HANDLE_INVALID)
                continue;
            if(c->reply_at) {
                if(timeout < 0 || c->reply_at - now < timeout)
                    timeout = c->reply_at - now;
            } else {
                mx_waitset_add(&ws, c->ch, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, i + 1);
            }
        }
        st = mx_waitset_wait(&ws, timeout, res, 1 + MAX_CLIENTS, &n);
        for(uint32_t k = 0; st == MX_OK && k < n; k++) {
            if(res[k].cookie == 0) {
                if(!(res[k].pending & MX_SIGNAL_READABLE)) {
                    fprintf(stderr, "authd: service registry disconnected\n");
                    return 1;
                }
                accept_client(service);
            } else {
                client_read(&clients[res[k].cookie - 1]);
            }
        }
    }
}
