/*
 * appd: application catalog and launcher.
 *
 * The service deliberately owns desktop-file parsing and executable lookup.
 * Clients see stable application IDs and use the protocol in <app.h>.
 * File associations are declared by X-MyOS-Extensions in application entries.
 * APP_OP_OPEN is the one "open by click" path of Files, the Shell desktop,
 * the Start menu and the `open` command: a directory opens in Files, a
 * .desktop shortcut starts its Exec (Type=Application) or opens its URL
 * (Type=Link), any other file starts the application registered for its
 * extension with the path as the final argument. Terminal=true programs run
 * inside the terminal emulator.
 *
 * appd belongs to the system, the applications to the users: a program starts in
 * the subject of the client that asked, with the user's environment (authd) and
 * a registry channel of that subject. A client sees and ends only what its
 * subject started.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <libsys.h>
#include <app.h>
#include <auth.h>
#include <myos.h>

/* A program has its .desktop file beside it: /apps/term/terminal.desktop. */
#define APPS_DIR          "/apps"
#define MAX_CLIENTS       24
#define MAX_SUBSCRIBERS   24
#define MAX_ARGS          32
#define DESKTOP_LINE      512
#define DESKTOP_PATH      384
#define APP_EXEC_VALUE    (APP_EXEC_MAX + APP_ARGS_MAX)
#define APP_EXTENSIONS_MAX 128
#define TERMINAL_PATH     "/apps/term/term"

enum { DESKTOP_OTHER, DESKTOP_APPLICATION, DESKTOP_LINK };

/* The fields of one [Desktop Entry] group. */
typedef struct desktop_file {
    int type;
    int terminal, windowed, hidden, no_display, priority;
    char name[APP_NAME_MAX];
    char exec[APP_EXEC_VALUE];
    char icon[APP_ICON_MAX];
    char categories[APP_CATEGORIES_MAX];
    char extensions[APP_EXTENSIONS_MAX];
    char url[APP_TARGET_MAX];
} desktop_file_t;

extern char **environ;

typedef struct app_process {
    mx_handle_t handle;
    app_instance_t info;
    mx_koid_t owner;            /* The subject it runs in; 0: the system's. */
} app_process_t;

typedef struct app_peer {
    mx_handle_t channel;
    mx_handle_t subject;        /* MX_HANDLE_INVALID: the system. */
    mx_koid_t koid;
    uint32_t uid;
} app_peer_t;

static app_entry_t catalog[APP_MAX_APPS];
static char catalog_extensions[APP_MAX_APPS][APP_EXTENSIONS_MAX];
static int catalog_open_priority[APP_MAX_APPS];
static uint32_t catalog_count;
static app_process_t processes[APP_MAX_INSTANCES];
static uint32_t process_hint;
static app_peer_t clients[MAX_CLIENTS];
static const app_peer_t *peer;     /* Whose request is being served. */
static mx_handle_t subscribers[MAX_SUBSCRIBERS];
static uint64_t catalog_generation;
static uint64_t catalog_signature;
static int catalog_snapshot_valid;
static mx_handle_t registry = MX_HANDLE_INVALID;
static mx_handle_t service = MX_HANDLE_INVALID;

static int has_nul(const char *s, size_t n) {
    for(size_t i = 0; i < n; i++)
        if(s[i] == 0)
            return 1;
    return 0;
}

static char *trim(char *s) {
    while(*s == ' ' || *s == '\t')
        s++;
    size_t n = strlen(s);
    while(n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
    return s;
}

/* Parse the executable token and preserve the remaining command line. */
static int parse_exec(const char *value, char *path, size_t path_size,
                      char *args, size_t args_size) {
    const char *p = value;
    size_t n = 0;
    int quoted = 0;
    while(*p == ' ' || *p == '\t')
        p++;
    if(*p == '"') {
        quoted = 1;
        p++;
    }
    while(*p && (quoted ? *p != '"' : *p != ' ' && *p != '\t')) {
        if(*p == '%' || n + 1 >= path_size)
            return -1;               /* Desktop field codes are not supported yet. */
        if(*p == '\\' && p[1])
            p++;
        path[n++] = *p++;
    }
    if(quoted) {
        if(*p != '"')
            return -1;
        p++;
        if(*p && *p != ' ' && *p != '\t')
            return -1;
    }
    path[n] = 0;
    while(*p == ' ' || *p == '\t')
        p++;
    if(strlen(p) >= args_size || strchr(p, '%'))
        return -1;
    strcpy(args, p);
    return n ? 0 : -1;
}

static void copy_value(char *dst, size_t size, const char *value) {
    strncpy(dst, value, size - 1);
    dst[size - 1] = 0;
}

static int read_desktop_file(const char *path, desktop_file_t *d) {
    char line[DESKTOP_LINE];
    int in_entry = 0;
    memset(d, 0, sizeof(*d));
    FILE *f = fopen((char *)path, "r");
    if(!f)
        return -1;
    while(fgets(line, sizeof(line), f)) {
        char *v = trim(line);
        if(*v == '#' || !*v)
            continue;
        if(*v == '[') {
            in_entry = strcmp(v, "[Desktop Entry]") == 0;
            continue;
        }
        if(!in_entry)
            continue;
        char *eq = strchr(v, '=');
        if(!eq)
            continue;
        *eq++ = 0;
        char *key = trim(v);
        v = trim(eq);
        if(strcmp(key, "Type") == 0)
            d->type = strcmp(v, "Application") == 0 ? DESKTOP_APPLICATION :
                      strcmp(v, "Link") == 0 ? DESKTOP_LINK : DESKTOP_OTHER;
        else if(strcmp(key, "Name") == 0)
            copy_value(d->name, sizeof(d->name), v);
        else if(strcmp(key, "Exec") == 0)
            copy_value(d->exec, sizeof(d->exec), v);
        else if(strcmp(key, "URL") == 0)
            copy_value(d->url, sizeof(d->url), v);
        else if(strcmp(key, "Icon") == 0)
            copy_value(d->icon, sizeof(d->icon), v);
        else if(strcmp(key, "Categories") == 0)
            copy_value(d->categories, sizeof(d->categories), v);
        else if(strcmp(key, "Terminal") == 0)
            d->terminal = strcmp(v, "true") == 0;
        else if(strcmp(key, "X-MyOS-Windowed") == 0)
            d->windowed = strcmp(v, "true") == 0;
        else if(strcmp(key, "Hidden") == 0 && strcmp(v, "true") == 0)
            d->hidden = 1;
        else if(strcmp(key, "NoDisplay") == 0 && strcmp(v, "true") == 0)
            d->no_display = 1;
        else if(strcmp(key, "X-MyOS-Extensions") == 0)
            copy_value(d->extensions, sizeof(d->extensions), v);
        else if(strcmp(key, "X-MyOS-OpenPriority") == 0)
            d->priority = atoi(v);
    }
    fclose(f);
    return 0;
}

/* An Application entry as an app_entry_t: absolute, executable Exec. The
 * directory of a program will do ("/apps/textedit"), as in find_program. */
static int desktop_app(const desktop_file_t *d, app_entry_t *app) {
    char exec[sizeof(app->exec)];
    if(d->type != DESKTOP_APPLICATION || !d->exec[0] ||
       parse_exec(d->exec, exec, sizeof(exec), app->args, sizeof(app->args)) < 0 ||
       exec[0] != '/' || !find_program(exec, app->exec, sizeof(app->exec)))
        return 0;
    strcpy(app->name, d->name);
    strcpy(app->icon, d->icon);
    strcpy(app->categories, d->categories);
    app->flags = (d->terminal ? APP_FLAG_TERMINAL : 0) |
                 (d->windowed ? APP_FLAG_WINDOWED : 0) |
                 (d->hidden ? APP_FLAG_HIDDEN : 0) |
                 (d->no_display ? APP_FLAG_NO_DISPLAY : 0);
    return 1;
}

static int load_entry(const char *dir, const char *filename, app_entry_t *app,
                      char *extensions, size_t extensions_size, int *open_priority) {
    char path[DESKTOP_PATH];
    desktop_file_t d;
    size_t fn_len = strlen(filename);
    if(fn_len < 9 || fn_len - 8 >= sizeof(app->id))
        return 0;

    memset(app, 0, sizeof(*app));
    memcpy(app->id, filename, fn_len - 8);
    app->id[fn_len - 8] = 0;
    snprintf(path, sizeof(path), "%s/%s", dir, filename);
    if(read_desktop_file(path, &d) < 0 || !d.name[0] || !desktop_app(&d, app))
        return 0;
    copy_value(extensions, extensions_size, d.extensions);
    *open_priority = d.priority;
    return 1;
}

static void broadcast_catalog_changed(void) {
    app_event_t event = {
        APP_EVENT_CATALOG_CHANGED,
        catalog_count,
        catalog_generation
    };
    for(uint32_t i = 0; i < MAX_SUBSCRIBERS; i++) {
        if(subscribers[i] == MX_HANDLE_INVALID)
            continue;
        mx_signals_t pending = 0;
        if(mx_object_wait_one(subscribers[i], MX_SIGNAL_PEER_CLOSED, 0, &pending) == MX_OK) {
            mx_handle_close(subscribers[i]);
            subscribers[i] = MX_HANDLE_INVALID;
            continue;
        }
        /* A full queue does not invalidate a subscription. One queued
         * catalog-changed event is enough: clients always fetch a fresh list. */
        mx_status_t st = mx_channel_write(subscribers[i], &event, sizeof(event), 0, 0);
        if(st == MX_ERR_PEER_CLOSED || st == MX_ERR_BAD_HANDLE) {
            mx_handle_close(subscribers[i]);
            subscribers[i] = MX_HANDLE_INVALID;
        }
    }
}

static void prune_subscribers(void) {
    for(uint32_t i = 0; i < MAX_SUBSCRIBERS; i++) {
        if(subscribers[i] == MX_HANDLE_INVALID)
            continue;
        if(mx_object_wait_one(subscribers[i], MX_SIGNAL_PEER_CLOSED, 0, 0) == MX_OK) {
            mx_handle_close(subscribers[i]);
            subscribers[i] = MX_HANDLE_INVALID;
        }
    }
}

static uint64_t hash_bytes(uint64_t hash, const void *data, size_t size) {
    const unsigned char *p = data;
    for(size_t i = 0; i < size; i++) {
        hash ^= p[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static uint64_t current_catalog_signature(void) {
    uint64_t hash = 14695981039346656037ULL;
    hash = hash_bytes(hash, &catalog_count, sizeof(catalog_count));
    for(uint32_t i = 0; i < catalog_count; i++) {
        hash = hash_bytes(hash, &catalog[i], sizeof(catalog[i]));
        hash = hash_bytes(hash, catalog_extensions[i],
                          strlen(catalog_extensions[i]) + 1);
        hash = hash_bytes(hash, &catalog_open_priority[i],
                          sizeof(catalog_open_priority[i]));
    }
    return hash;
}

static void scan_app(const char *dir) {
    struct dirent *entry;
    DIR *d = opendir(dir);
    while(d && (entry = readdir(d)) != 0 && catalog_count < APP_MAX_APPS) {
        size_t n = strlen(entry->d_name);
        if(n < 9 || strcmp(entry->d_name + n - 8, ".desktop") != 0)
            continue;
        if(load_entry(dir, entry->d_name, &catalog[catalog_count],
                      catalog_extensions[catalog_count],
                      sizeof(catalog_extensions[catalog_count]),
                      &catalog_open_priority[catalog_count]))
            catalog_count++;
    }
    if(d)
        closedir(d);
}

static int scan_catalog(void) {
    char path[DESKTOP_PATH];
    struct dirent *entry;
    DIR *dir = opendir(APPS_DIR);
    catalog_count = 0;
    if(!dir)
        return -errno;
    while((entry = readdir(dir)) != 0) {
        if(entry->d_type != DT_DIR || entry->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), "%s/%s", APPS_DIR, entry->d_name);
        scan_app(path);
    }
    closedir(dir);
    for(uint32_t i = 0; i < catalog_count; i++) {
        for(uint32_t j = i + 1; j < catalog_count; j++) {
            if(strcmp(catalog[i].name, catalog[j].name) > 0) {
                app_entry_t tmp = catalog[i];
                char ext_tmp[APP_EXTENSIONS_MAX];
                int priority_tmp = catalog_open_priority[i];
                catalog[i] = catalog[j];
                catalog[j] = tmp;
                memcpy(ext_tmp, catalog_extensions[i], sizeof(ext_tmp));
                memcpy(catalog_extensions[i], catalog_extensions[j], sizeof(ext_tmp));
                memcpy(catalog_extensions[j], ext_tmp, sizeof(ext_tmp));
                catalog_open_priority[i] = catalog_open_priority[j];
                catalog_open_priority[j] = priority_tmp;
            }
        }
    }

    uint64_t signature = current_catalog_signature();
    if(!catalog_snapshot_valid) {
        catalog_signature = signature;
        catalog_generation = 1;
        catalog_snapshot_valid = 1;
    } else if(signature != catalog_signature) {
        catalog_signature = signature;
        catalog_generation++;
        broadcast_catalog_changed();
    }
    return 0;
}

static app_entry_t *find_app(const char *id) {
    if(!id[0])
        return 0;
    for(uint32_t i = 0; i < catalog_count; i++)
        if(strcmp(catalog[i].id, id) == 0)
            return &catalog[i];
    return 0;
}

static int extension_equal(const char *a, size_t n, const char *b) {
    if(strlen(b) != n)
        return 0;
    for(size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if(x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if(y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if(x != y)
            return 0;
    }
    return 1;
}

static int app_matches_extension(uint32_t index, const char *extension) {
    const char *p = catalog_extensions[index];
    while(*p) {
        while(*p == ' ' || *p == '\t' || *p == ';') p++;
        const char *start = p;
        while(*p && *p != ';') p++;
        const char *end = p;
        while(end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
        if(end > start && extension_equal(start, (size_t)(end - start), extension))
            return 1;
    }
    return 0;
}

static app_entry_t *find_open_handler(const char *target) {
    const char *base = strrchr(target, '/');
    const char *dot;
    int best_priority = -2147483647;
    app_entry_t *best = 0;
    base = base ? base + 1 : target;
    dot = strrchr(base, '.');
    if(!dot || dot == base || !dot[1])
        return 0;
    /* Windowed programs first; a terminal one only when nothing else fits. */
    for(int terminal = 0; terminal < 2 && !best; terminal++) {
        for(uint32_t i = 0; i < catalog_count; i++) {
            if(!catalog_extensions[i][0] ||
               !(catalog[i].flags & APP_FLAG_TERMINAL) != !terminal)
                continue;
            if(!app_matches_extension(i, dot + 1))
                continue;
            if(!best || catalog_open_priority[i] > best_priority) {
                best = &catalog[i];
                best_priority = catalog_open_priority[i];
            }
        }
    }
    return best;
}

static void reap_processes(void) {
    for(uint32_t i = 0; i < APP_MAX_INSTANCES; i++) {
        app_process_t *p = &processes[i];
        mx_process_info_t info;
        if(p->handle == MX_HANDLE_INVALID)
            continue;
        if(mx_object_wait_one(p->handle, MX_SIGNAL_TERMINATED, 0, 0) != MX_OK)
            continue;
        if(mx_process_get_info(p->handle, &info) == MX_OK)
            p->info.status = info.status;
        p->info.flags = APP_INSTANCE_EXITED;
        mx_handle_close(p->handle);
        p->handle = MX_HANDLE_INVALID;
    }
}

static int process_slot(void) {
    for(uint32_t n = 0; n < APP_MAX_INSTANCES; n++) {
        uint32_t i = (process_hint + n) % APP_MAX_INSTANCES;
        if(processes[i].handle == MX_HANDLE_INVALID) {
            process_hint = (i + 1) % APP_MAX_INSTANCES;
            return (int) i;
        }
    }
    return -1;
}

/* The account of the client that is being served. */
static mx_status_t peer_user(auth_user_t *user) {
    mx_handle_t auth;
    mx_status_t st = auth_connect(registry, MX_SEC(1), &auth);
    if(st != MX_OK)
        return st;
    st = auth_lookup(auth, 0, peer->uid, user);
    mx_handle_close(auth);
    return st;
}

static mx_status_t launch_app(app_entry_t *app, const mx_handle_t *passed,
                              uint32_t npassed, const char *file_arg, int32_t *pid) {
    char args[APP_ARGS_MAX];
    char *argv[MAX_ARGS + 1];
    char **command = argv + 1;
    mx_handle_t child_registry;
    mx_handle_t child_handles[MX_CHANNEL_MAX_HANDLES + 1];
    mx_handle_t process;
    mx_process_info_t info;
    mx_status_t st;
    int argc, slot;

    reap_processes();
    slot = process_slot();
    if(slot < 0)
        return MX_ERR_NO_RESOURCES;
    strcpy(args, app->args);
    argv[1] = app->exec;
    argc = app_split_exec(args, argv + 2, MAX_ARGS - 1);
    if(argc < 0 || (file_arg && argc >= MAX_ARGS - 2))
        return MX_ERR_INVALID_ARGS;
    if(file_arg) {
        argv[argc + 2] = (char *)file_arg;
        argv[argc + 3] = 0;
    }
    /* A terminal program gets its own terminal window: term runs it on a pty. */
    if(app->flags & APP_FLAG_TERMINAL) {
        if(access(TERMINAL_PATH, X_OK) != 0)
            return MX_ERR_NOT_SUPPORTED;
        argv[0] = TERMINAL_PATH;
        command = argv;
    }
    /* Each child receives its own registry channel as startup handle 0. */
    if(npassed > MX_CHANNEL_MAX_HANDLES || npassed >= MX_CHANNEL_MAX_HANDLES)
        return MX_ERR_INVALID_ARGS;
    if(peer->subject != MX_HANDLE_INVALID) {
        auth_user_t user;
        mx_spawn_t spawn = { command[0], command, environ, passed, npassed, MX_SPAWN_NEW_PGROUP, user.home };
        st = peer_user(&user);
        if(st == MX_OK)
            st = auth_spawn(registry, peer->subject, &user, &spawn, &process);
        if(st != MX_OK)
            return st;
    } else {
        st = mx_svc_clone(registry, &child_registry);
        if(st != MX_OK)
            return st;
        child_handles[0] = child_registry;
        for(uint32_t i = 0; i < npassed; i++)
            child_handles[i + 1] = passed[i];
        st = mx_process_spawn(command[0], command, environ, child_handles, npassed + 1,
                              MX_SPAWN_NEW_PGROUP, &process);
        if(st != MX_OK) {
            mx_handle_close(child_registry);
            return st;
        }
    }
    memset(&processes[slot], 0, sizeof(processes[slot]));
    processes[slot].handle = process;
    processes[slot].owner = peer->koid;
    processes[slot].info.flags = APP_INSTANCE_RUNNING;
    strncpy(processes[slot].info.id, app->id, sizeof(processes[slot].info.id) - 1);
    if(mx_process_get_info(process, &info) == MX_OK)
        processes[slot].info.pid = info.pid;
    if(pid)
        *pid = processes[slot].info.pid;
    return MX_OK;
}

static int has_suffix(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n > m && extension_equal(s + n - m, m, suffix);
}

static mx_status_t open_target(const char *target, int follow_links, int32_t *pid);

/* A .desktop shortcut: Application starts its Exec, Link opens its URL. */
static mx_status_t open_shortcut(const char *path, int follow_links, int32_t *pid) {
    desktop_file_t d;
    app_entry_t app;
    if(read_desktop_file(path, &d) < 0)
        return MX_ERR_NOT_FOUND;
    if(d.type == DESKTOP_LINK) {
        const char *url = strncmp(d.url, "file://", 7) == 0 ? d.url + 7 : d.url;
        if(url[0] != '/' || !follow_links)
            return MX_ERR_INVALID_ARGS;
        return open_target(url, 0, pid);
    }
    memset(&app, 0, sizeof(app));
    if(!desktop_app(&d, &app))
        return MX_ERR_NOT_FOUND;
    /* The shortcut's name (without .desktop) identifies the instance. */
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    size_t n = strlen(base) - 8;
    if(n >= sizeof(app.id))
        n = sizeof(app.id) - 1;
    memcpy(app.id, base, n);
    app.id[n] = 0;
    return launch_app(&app, 0, 0, 0, pid);
}

static mx_status_t open_target(const char *target, int follow_links, int32_t *pid) {
    struct stat stbuf;
    app_entry_t *app;
    if(target[0] != '/')
        return MX_ERR_INVALID_ARGS;     /* appd's cwd is not the client's */
    if(stat(target, &stbuf) < 0)
        return MX_ERR_NOT_FOUND;
    if(!S_ISREG(stbuf.st_mode) && !S_ISDIR(stbuf.st_mode))
        return MX_ERR_INVALID_ARGS;
    if(!catalog_snapshot_valid)
        return MX_ERR_NOT_FOUND;
    if(S_ISDIR(stbuf.st_mode)) {
        app = find_app("files");
        return app ? launch_app(app, 0, 0, target, pid) : MX_ERR_NOT_FOUND;
    }
    if(has_suffix(target, ".desktop")) {
        mx_status_t st = open_shortcut(target, follow_links, pid);
        /* Not a usable shortcut: fall back to the extension (a text editor). */
        if(st != MX_ERR_NOT_FOUND)
            return st;
    }
    app = find_open_handler(target);
    return app ? launch_app(app, 0, 0, target, pid) : MX_ERR_NOT_FOUND;
}

static void reply_header(app_reply_t *reply, uint32_t op, mx_status_t status) {
    memset(reply, 0, sizeof(*reply));
    reply->op = op;
    reply->status = status;
}

/* The system sees everything, a subject what runs in it. */
static int visible(const app_process_t *p) {
    return peer->koid == 0 || p->owner == peer->koid;
}

static int serve_request(const app_peer_t *client) {
    mx_handle_t channel = client->channel;
    peer = client;
    app_request_t req;
    app_reply_t reply;
    mx_handle_t received[MX_CHANNEL_MAX_HANDLES];
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = mx_channel_read(channel, &req, sizeof(req), received,
                                     MX_CHANNEL_MAX_HANDLES, &bytes, &handles);
    if(st != MX_OK || (bytes != sizeof(req) &&
       bytes != offsetof(app_request_t, target) + APP_TARGET_SHORT_MAX)) {
        for(uint32_t i = 0; i < handles; i++)
            mx_handle_close(received[i]);
        mx_handle_close(channel);
        return 0;
    }
    if((req.op == APP_OP_LAUNCH && handles > MX_CHANNEL_MAX_HANDLES) ||
       (req.op == APP_OP_SUBSCRIBE ? handles != 1 :
        (req.op != APP_OP_LAUNCH && handles != 0))) {
        for(uint32_t i = 0; i < handles; i++)
            mx_handle_close(received[i]);
        mx_handle_close(channel);
        return 0;
    }

    reap_processes();
    reply_header(&reply, req.op, MX_OK);
    switch(req.op) {
        case APP_OP_LIST:
            /* Serve the cached catalog; only APP_OP_REFRESH performs I/O. */
            st = catalog_snapshot_valid ? MX_OK : MX_ERR_NOT_FOUND;
            if(st == MX_OK) {
                reply.count = catalog_count;
                memcpy(reply.data.apps, catalog, catalog_count * sizeof(app_entry_t));
            }
            reply.status = st;
            break;
        case APP_OP_GET: {
            app_entry_t *app = catalog_snapshot_valid ? find_app(req.id) : 0;
            st = catalog_snapshot_valid ? MX_OK : MX_ERR_NOT_FOUND;
            if(st == MX_OK && !app)
                st = MX_ERR_NOT_FOUND;
            reply.status = st;
            if(st == MX_OK)
                reply.data.app = *app;
            break;
        }
        case APP_OP_LAUNCH: {
            app_entry_t *app;
            int32_t pid = -1;
            st = catalog_snapshot_valid ? MX_OK : MX_ERR_NOT_FOUND;
            app = st == MX_OK ? find_app(req.id) : 0;
            if(st == MX_OK && !app)
                st = MX_ERR_NOT_FOUND;
            if(st == MX_OK)
                st = launch_app(app, received, handles, 0, &pid);
            if(st != MX_OK)
                for(uint32_t i = 0; i < handles; i++)
                    mx_handle_close(received[i]);
            reply.status = st;
            if(st == MX_OK)
                reply.data.launch.pid = pid;
            break;
        }
        case APP_OP_REFRESH:
            st = scan_catalog();
            reply.status = st;
            break;
        case APP_OP_LIST_RUNNING:
            for(uint32_t i = 0; i < APP_MAX_INSTANCES; i++) {
                if(processes[i].handle == MX_HANDLE_INVALID || !visible(&processes[i]))
                    continue;
                reply.data.instances[reply.count++] = processes[i].info;
            }
            break;
        case APP_OP_TERMINATE: {
            int found = 0;
            for(uint32_t i = 0; i < APP_MAX_INSTANCES; i++) {
                if(processes[i].handle != MX_HANDLE_INVALID && visible(&processes[i]) &&
                   processes[i].info.pid == req.value) {
                    st = mx_process_kill(processes[i].handle);
                    found = 1;
                    break;
                }
            }
            if(!found)
                st = MX_ERR_NOT_FOUND;
            reply.status = st;
            break;
        }
        case APP_OP_OPEN: {
            int32_t pid = -1;
            if(!req.target[0] || !has_nul(req.target, bytes - offsetof(app_request_t, target)))
                st = MX_ERR_INVALID_ARGS;
            else
                st = open_target(req.target, 1, &pid);
            reply.status = st;
            if(st == MX_OK)
                reply.data.launch.pid = pid;
            break;
        }
        case APP_OP_SUBSCRIBE: {
            mx_object_info_t info;
            int slot = -1;
            st = mx_object_get_info(received[0], &info);
            if(st == MX_OK && info.type != MX_OBJ_TYPE_CHANNEL)
                st = MX_ERR_INVALID_ARGS;
            if(st == MX_OK) {
                for(int i = 0; i < MAX_SUBSCRIBERS; i++) {
                    if(subscribers[i] == MX_HANDLE_INVALID) {
                        slot = i;
                        break;
                    }
                }
                if(slot < 0)
                    st = MX_ERR_NO_RESOURCES;
            }
            if(st == MX_OK) {
                subscribers[slot] = received[0];
                received[0] = MX_HANDLE_INVALID; /* ownership retained by appd */
            }
            reply.status = st;
            break;
        }
        default:
            reply.status = MX_ERR_INVALID_ARGS;
            break;
    }
    if(req.op != APP_OP_LAUNCH)
        for(uint32_t i = 0; i < handles; i++)
            if(received[i] != MX_HANDLE_INVALID)
                mx_handle_close(received[i]);

    uint32_t reply_size = (uint32_t) offsetof(app_reply_t, data);
    if(reply.status == MX_OK) {
        if(req.op == APP_OP_LIST)
            reply_size += reply.count * sizeof(app_entry_t);
        else if(req.op == APP_OP_GET)
            reply_size += sizeof(app_entry_t);
        else if(req.op == APP_OP_LAUNCH || req.op == APP_OP_OPEN)
            reply_size += sizeof(reply.data.launch);
        else if(req.op == APP_OP_LIST_RUNNING)
            reply_size += reply.count * sizeof(app_instance_t);
    }
    if(mx_channel_write(channel, &reply, reply_size, 0, 0) != MX_OK) {
        mx_handle_close(channel);
        return 0;
    }
    return 1;
}

static void drop_client(app_peer_t *client) {
    mx_handle_close(client->subject);
    memset(client, 0, sizeof(*client));
}

static void accept_clients(void) {
    while(1) {
        app_peer_t client = { 0 };
        mx_subject_info_t info;
        mx_status_t st = mx_svc_accept_client(service, 0, &client.channel, &client.subject);
        if(st != MX_OK)
            break;
        if(client.subject != MX_HANDLE_INVALID) {
            if(mx_subject_get_info(client.subject, &info) != MX_OK) {
                mx_handle_close(client.channel);
                mx_handle_close(client.subject);
                continue;
            }
            client.koid = info.koid;
            client.uid = auth_badge_uid(info.badge);
        }
        int slot = -1;
        for(int i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i].channel == MX_HANDLE_INVALID) {
                slot = i;
                break;
            }
        }
        if(slot < 0) {
            mx_handle_close(client.channel);
            mx_handle_close(client.subject);
        } else {
            clients[slot] = client;
        }
    }
}

int main(void) {
    for(uint32_t i = 0; i < MAX_SUBSCRIBERS; i++)
        subscribers[i] = MX_HANDLE_INVALID;
    for(uint32_t i = 0; i < APP_MAX_INSTANCES; i++)
        processes[i].handle = MX_HANDLE_INVALID;

    mx_status_t st = mx_svc_root(&registry);
    if(st == MX_OK)
        st = mx_svc_register(registry, APP_SERVICE_NAME, &service);
    if(st != MX_OK) {
        fprintf(stderr, "appd: can't register service '%s': %s\n",
                APP_SERVICE_NAME, strerror(-st));
        return 1;
    }
    st = scan_catalog();
    if(st != MX_OK)
        fprintf(stderr, "appd: can't read %s: %s\n", APPS_DIR, strerror(-st));
    printf("appd: registered '%s', %u applications\n", APP_SERVICE_NAME, catalog_count);

    for(;;) {
        mx_waitset_t waitset;
        mx_wait_result_t results[1 + MAX_CLIENTS];
        uint32_t count = 0;
        mx_waitset_init(&waitset);
        mx_waitset_add(&waitset, service, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        for(uint32_t i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i].channel != MX_HANDLE_INVALID)
                mx_waitset_add(&waitset, clients[i].channel, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, i + 1);
        }
        st = mx_waitset_wait(&waitset, MX_TIME_INFINITE, results,
                             1 + MAX_CLIENTS, &count);
        if(st != MX_OK && st != MX_ERR_INTERRUPTED)
            continue;
        prune_subscribers();
        if(mx_object_wait_one(service, MX_SIGNAL_PEER_CLOSED, 0, 0) == MX_OK) {
            fprintf(stderr, "appd: service registry disconnected\n");
            return 1;
        }
        accept_clients();
        for(uint32_t i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i].channel == MX_HANDLE_INVALID)
                continue;
            mx_signals_t pending = 0;
            mx_status_t ws = mx_object_wait_one(clients[i].channel,
                MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0, &pending);
            if(ws != MX_OK)
                continue;
            if((pending & MX_SIGNAL_READABLE) && !serve_request(&clients[i])) {
                drop_client(&clients[i]);
                continue;
            }
            if(mx_object_wait_one(clients[i].channel, MX_SIGNAL_PEER_CLOSED, 0, 0) == MX_OK) {
                mx_handle_close(clients[i].channel);
                drop_client(&clients[i]);
            }
        }
        reap_processes();
    }
    return 0;
}
