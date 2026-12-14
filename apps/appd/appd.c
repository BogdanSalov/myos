/*
 * appd: application catalog and launcher.
 *
 * The service deliberately owns desktop-file parsing and executable lookup.
 * Clients see stable application IDs and use the protocol in <app.h>.
 * File associations are declared by X-MyOS-Extensions in application entries.
 * The service resolves a file path to an application and launches it with the
 * path as the final argument.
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

#define DESKTOP_DIR       "/config/applications"
#define MAX_CLIENTS       24
#define MAX_SUBSCRIBERS   24
#define CATALOG_POLL_NS   MX_SEC(1)
#define MAX_ARGS          32
#define DESKTOP_LINE      512
#define DESKTOP_PATH      384
#define APP_EXEC_VALUE    (APP_EXEC_MAX + APP_ARGS_MAX)
#define APP_EXTENSIONS_MAX 128

extern char **environ;

typedef struct app_process {
    mx_handle_t handle;
    app_instance_t info;
} app_process_t;

static app_entry_t catalog[APP_MAX_APPS];
static char catalog_extensions[APP_MAX_APPS][APP_EXTENSIONS_MAX];
static int catalog_open_priority[APP_MAX_APPS];
static uint32_t catalog_count;
static app_process_t processes[APP_MAX_INSTANCES];
static uint32_t process_hint;
static mx_handle_t clients[MAX_CLIENTS];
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

static int load_entry(const char *filename, app_entry_t *app,
                      char *extensions, size_t extensions_size, int *open_priority) {
    char path[DESKTOP_PATH], line[DESKTOP_LINE], exec_value[APP_EXEC_VALUE];
    int in_entry = 0, type_ok = 0, have_name = 0, have_exec = 0;
    int terminal = 0, windowed = 0, hidden = 0, no_display = 0;
    int priority = 0;
    size_t fn_len = strlen(filename);
    if(fn_len < 9 || fn_len - 8 >= sizeof(app->id))
        return 0;

    memset(app, 0, sizeof(*app));
    memcpy(app->id, filename, fn_len - 8);
    app->id[fn_len - 8] = 0;
    snprintf(path, sizeof(path), "%s/%s", DESKTOP_DIR, filename);
    FILE *f = fopen(path, "r");
    if(!f)
        return 0;
    exec_value[0] = 0;
    if(extensions && extensions_size)
        extensions[0] = 0;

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
            type_ok = strcmp(v, "Application") == 0;
        else if(strcmp(key, "Name") == 0) {
            strncpy(app->name, v, sizeof(app->name) - 1);
            have_name = app->name[0] != 0;
        } else if(strcmp(key, "Exec") == 0) {
            strncpy(exec_value, v, sizeof(exec_value) - 1);
            exec_value[sizeof(exec_value) - 1] = 0;
            have_exec = 1;
        } else if(strcmp(key, "Icon") == 0)
            strncpy(app->icon, v, sizeof(app->icon) - 1);
        else if(strcmp(key, "Categories") == 0)
            strncpy(app->categories, v, sizeof(app->categories) - 1);
        else if(strcmp(key, "Terminal") == 0)
            terminal = strcmp(v, "true") == 0;
        else if(strcmp(key, "X-MyOS-Windowed") == 0)
            windowed = strcmp(v, "true") == 0;
        else if(strcmp(key, "Hidden") == 0 && strcmp(v, "true") == 0)
            hidden = 1;
        else if(strcmp(key, "NoDisplay") == 0 && strcmp(v, "true") == 0)
            no_display = 1;
        else if(strcmp(key, "X-MyOS-Extensions") == 0 && extensions && extensions_size) {
            strncpy(extensions, v, extensions_size - 1);
            extensions[extensions_size - 1] = 0;
        } else if(strcmp(key, "X-MyOS-OpenPriority") == 0)
            priority = atoi(v);
    }
    fclose(f);

    if(!type_ok || !have_name || !have_exec ||
       parse_exec(exec_value, app->exec, sizeof(app->exec), app->args, sizeof(app->args)) < 0)
        return 0;
    /* MyOS application entries currently use absolute paths under /apps. */
    if(strncmp(app->exec, "/apps/", 6) != 0 || access(app->exec, X_OK) != 0)
        return 0;
    if(terminal)
        app->flags |= APP_FLAG_TERMINAL;
    if(windowed)
        app->flags |= APP_FLAG_WINDOWED;
    if(hidden)
        app->flags |= APP_FLAG_HIDDEN;
    if(no_display)
        app->flags |= APP_FLAG_NO_DISPLAY;
    if(open_priority)
        *open_priority = priority;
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

static int scan_catalog(void) {
    DIR *dir;
    struct dirent *entry;
    catalog_count = 0;
    dir = opendir(DESKTOP_DIR);
    if(!dir)
        return -errno;
    while((entry = readdir(dir)) != 0 && catalog_count < APP_MAX_APPS) {
        size_t n = strlen(entry->d_name);
        if(n < 9 || strcmp(entry->d_name + n - 8, ".desktop") != 0)
            continue;
        if(load_entry(entry->d_name, &catalog[catalog_count],
                      catalog_extensions[catalog_count],
                      sizeof(catalog_extensions[catalog_count]),
                      &catalog_open_priority[catalog_count]))
            catalog_count++;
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
    for(uint32_t i = 0; i < catalog_count; i++) {
        if(!catalog_extensions[i][0] || (catalog[i].flags & APP_FLAG_TERMINAL))
            continue;
        if(!app_matches_extension(i, dot + 1))
            continue;
        if(!best || catalog_open_priority[i] > best_priority) {
            best = &catalog[i];
            best_priority = catalog_open_priority[i];
        }
    }
    return best;
}

/* Turn the preserved Exec arguments into argv. Quotes and backslash escapes
 * are supported; shell expansion and Desktop field codes intentionally are not. */
static int split_args(char *s, char **argv, int max) {
    int argc = 0;
    char *p = s;
    while(*p) {
        char *out, *next;
        int quoted = 0;
        while(*p == ' ' || *p == '\t')
            p++;
        if(!*p)
            break;
        if(argc >= max - 1)
            return -1;
        argv[argc++] = out = p;
        while(*p) {
            if(*p == '"') {
                quoted = !quoted;
                p++;
            } else if(!quoted && (*p == ' ' || *p == '\t')) {
                break;
            } else {
                if(*p == '\\' && p[1])
                    p++;
                *out++ = *p++;
            }
        }
        if(quoted)
            return -1;
        next = *p ? p + 1 : p;
        *out = 0;
        p = next;
    }
    argv[argc] = 0;
    return argc;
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

static mx_status_t launch_app(app_entry_t *app, const mx_handle_t *passed,
                              uint32_t npassed, const char *file_arg, int32_t *pid) {
    char args[APP_ARGS_MAX];
    char *argv[MAX_ARGS];
    mx_handle_t child_registry;
    mx_handle_t child_handles[MX_CHANNEL_MAX_HANDLES + 1];
    mx_handle_t process;
    mx_process_info_t info;
    mx_status_t st;
    int argc, slot;

    /* Interactive applications need a terminal-session broker, not appd. */
    if(app->flags & APP_FLAG_TERMINAL)
        return MX_ERR_NOT_SUPPORTED;
    reap_processes();
    slot = process_slot();
    if(slot < 0)
        return MX_ERR_NO_RESOURCES;
    strcpy(args, app->args);
    argv[0] = app->exec;
    argc = split_args(args, argv + 1, MAX_ARGS - 1);
    if(argc < 0 || (file_arg && argc >= MAX_ARGS - 2))
        return MX_ERR_INVALID_ARGS;
    if(file_arg) {
        argv[argc + 1] = (char *)file_arg;
        argv[argc + 2] = 0;
    }
    /* Each child receives its own registry channel as startup handle 0. */
    if(npassed > MX_CHANNEL_MAX_HANDLES || npassed >= MX_CHANNEL_MAX_HANDLES)
        return MX_ERR_INVALID_ARGS;
    st = mx_svc_clone(registry, &child_registry);
    if(st != MX_OK)
        return st;
    child_handles[0] = child_registry;
    for(uint32_t i = 0; i < npassed; i++)
        child_handles[i + 1] = passed[i];
    st = mx_process_spawn(app->exec, argv, environ, child_handles, npassed + 1,
                          MX_SPAWN_NEW_PGROUP, &process);
    if(st != MX_OK) {
        mx_handle_close(child_registry);
        return st;
    }
    memset(&processes[slot], 0, sizeof(processes[slot]));
    processes[slot].handle = process;
    processes[slot].info.flags = APP_INSTANCE_RUNNING;
    strncpy(processes[slot].info.id, app->id, sizeof(processes[slot].info.id) - 1);
    if(mx_process_get_info(process, &info) == MX_OK)
        processes[slot].info.pid = info.pid;
    if(pid)
        *pid = processes[slot].info.pid;
    return MX_OK;
}

static void reply_header(app_reply_t *reply, uint32_t op, mx_status_t status) {
    memset(reply, 0, sizeof(*reply));
    reply->op = op;
    reply->status = status;
}

static int serve_request(mx_handle_t channel) {
    app_request_t req;
    app_reply_t reply;
    mx_handle_t received[MX_CHANNEL_MAX_HANDLES];
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = mx_channel_read(channel, &req, sizeof(req), received,
                                     MX_CHANNEL_MAX_HANDLES, &bytes, &handles);
    if(st != MX_OK || bytes != sizeof(req)) {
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
        case APP_OP_REFRESH:
            st = scan_catalog();
            if(st == MX_OK && req.op == APP_OP_LIST) {
                reply.count = catalog_count;
                memcpy(reply.data.apps, catalog, catalog_count * sizeof(app_entry_t));
            }
            reply.status = st;
            break;
        case APP_OP_GET: {
            app_entry_t *app;
            st = scan_catalog();
            app = st == MX_OK ? find_app(req.id) : 0;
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
            st = scan_catalog();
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
        case APP_OP_LIST_RUNNING:
            for(uint32_t i = 0; i < APP_MAX_INSTANCES; i++) {
                if(processes[i].handle == MX_HANDLE_INVALID)
                    continue;
                reply.data.instances[reply.count++] = processes[i].info;
            }
            break;
        case APP_OP_TERMINATE: {
            int found = 0;
            for(uint32_t i = 0; i < APP_MAX_INSTANCES; i++) {
                if(processes[i].handle != MX_HANDLE_INVALID &&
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
            struct stat stbuf;
            app_entry_t *app;
            int32_t pid = -1;
            if(!req.target[0] || !has_nul(req.target, sizeof(req.target))) {
                st = MX_ERR_INVALID_ARGS;
                reply.status = st;
                break;
            }
            if(stat(req.target, &stbuf) < 0) {
                st = MX_ERR_NOT_FOUND;
                reply.status = st;
                break;
            }
            if(!S_ISREG(stbuf.st_mode)) {
                st = MX_ERR_INVALID_ARGS;
                reply.status = st;
                break;
            }
            st = scan_catalog();
            app = st == MX_OK ? find_open_handler(req.target) : 0;
            if(st == MX_OK && !app)
                st = MX_ERR_NOT_FOUND;
            if(st == MX_OK)
                st = launch_app(app, 0, 0, req.target, &pid);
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

static void accept_clients(void) {
    while(1) {
        mx_handle_t channel;
        mx_status_t st = mx_svc_accept(service, 0, &channel);
        if(st != MX_OK)
            break;
        int slot = -1;
        for(int i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i] == MX_HANDLE_INVALID) {
                slot = i;
                break;
            }
        }
        if(slot < 0)
            mx_handle_close(channel);
        else
            clients[slot] = channel;
    }
}

int main(void) {
    for(uint32_t i = 0; i < MAX_CLIENTS; i++)
        clients[i] = MX_HANDLE_INVALID;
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
        fprintf(stderr, "appd: can't read %s: %s\n", DESKTOP_DIR, strerror(-st));
    printf("appd: registered '%s', %u applications\n", APP_SERVICE_NAME, catalog_count);

    mx_handle_t catalog_timer = MX_HANDLE_INVALID;
    st = mx_timer_create(0, &catalog_timer);
    if(st == MX_OK)
        st = mx_timer_set(catalog_timer, CATALOG_POLL_NS, CATALOG_POLL_NS,
                          MX_TIMER_RELATIVE);
    if(st != MX_OK) {
        fprintf(stderr, "appd: can't start catalog timer: %s\n", strerror(-st));
        return 1;
    }

    for(;;) {
        mx_waitset_t waitset;
        mx_wait_result_t results[2 + MAX_CLIENTS];
        uint32_t count = 0;
        mx_waitset_init(&waitset);
        mx_waitset_add(&waitset, service, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        mx_waitset_add(&waitset, catalog_timer, MX_SIGNAL_SIGNALED, 1);
        for(uint32_t i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i] != MX_HANDLE_INVALID)
                mx_waitset_add(&waitset, clients[i], MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, i + 1);
        }
        st = mx_waitset_wait(&waitset, MX_TIME_INFINITE, results,
                             2 + MAX_CLIENTS, &count);
        if(st != MX_OK && st != MX_ERR_INTERRUPTED)
            continue;
        if(mx_object_wait_one(catalog_timer, MX_SIGNAL_SIGNALED, 0, 0) == MX_OK) {
            mx_timer_ack(catalog_timer, 0);
            mx_status_t scan_status = scan_catalog();
            if(scan_status != MX_OK)
                fprintf(stderr, "appd: catalog scan failed: %s\n", strerror(-scan_status));
        }
        prune_subscribers();
        if(mx_object_wait_one(service, MX_SIGNAL_PEER_CLOSED, 0, 0) == MX_OK) {
            fprintf(stderr, "appd: service registry disconnected\n");
            return 1;
        }
        accept_clients();
        for(uint32_t i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i] == MX_HANDLE_INVALID)
                continue;
            mx_signals_t pending = 0;
            mx_status_t ws = mx_object_wait_one(clients[i],
                MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0, &pending);
            if(ws != MX_OK)
                continue;
            if((pending & MX_SIGNAL_READABLE) && !serve_request(clients[i])) {
                clients[i] = MX_HANDLE_INVALID;
                continue;
            }
            if(clients[i] != MX_HANDLE_INVALID &&
               mx_object_wait_one(clients[i], MX_SIGNAL_PEER_CLOSED, 0, 0) == MX_OK) {
                mx_handle_close(clients[i]);
                clients[i] = MX_HANDLE_INVALID;
            }
        }
        reap_processes();
    }
    return 0;
}
