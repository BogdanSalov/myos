/*
 * devmgr: starts drivers in user space and leads programs to them (service
 * "devmgr", protocol in lib/libdriver/include/driver_client.h).
 *
 * A driver is /system/drivers/<name>/<name> with a manifest <name>.drv beside it:
 *
 *   class = test                 the protocol of its requests, for clients
 *   match = pci 1234:11e8        a device it drives: vendor:device (hex, * any)
 *   match = pci-class 01:08:*    or class:subclass:progif
 *   open = any                   who may use it: system (default) or any
 *
 * One process per device. devmgr takes the device and gives it away: the driver
 * has a handle to that device and a channel to devmgr, and no privileges, no
 * files but /system and the firmware. devmgr is not on the way of requests: a
 * client gets a channel to the driver itself. When a driver ends, the kernel has
 * already silenced the device; devmgr starts it again, later each time.
 */

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <handle.h>
#include <libsys.h>
#include <driver_client.h>

#define MAX_DRIVERS     16
#define MAX_MATCHES     6
#define MAX_DEVICES     16
#define MAX_CLIENTS     16
#define ANY             0xFFFFFFFFu

#define DELAY_MIN       MX_MSEC(250)    // before it is started again, doubled each time
#define DELAY_MAX       MX_SEC(8)
#define LONG_ENOUGH     MX_SEC(5)       // it ran this long: the next failure is a first one
#define MAX_FAILURES    8               // in a row: given up

#define BADGE_NOBODY    ((65534ULL << 32) | 65534)      // no account of authd

typedef struct {
    int by_class;
    uint32_t id[3];                     // vendor, device; or class, subclass, progif
} match_t;

typedef struct {
    char name[16], class_name[16];
    match_t match[MAX_MATCHES];
    int matches;
    int open_any;
} driver_t;

// A device with a driver of ours
typedef struct {
    const driver_t *driver;
    uint32_t index;                     // in MX_INFO_DEVICES
    devmgr_record_t r;
    mx_handle_t process, control;       // INVALID: not running
    mx_time_t started, start_at;
    mx_duration_t delay;
    int failures;
} device_t;

typedef struct {
    mx_handle_t channel;
    int is_system;
} client_t;

static driver_t drivers[MAX_DRIVERS];
static int num_drivers;
static device_t devices[MAX_DEVICES];
static int num_devices;
static client_t clients[MAX_CLIENTS];
static char base[64];                   // of devmgr's disk: "" or "/mnt/<disk>"

/* ---- Manifests ---- */

// "a:b" or "a:b:c", hex or *. 0: something else
static int parse_ids(const char *s, uint32_t *id, int count) {
    for(int i = 0; i < count; i++) {
        char *end;
        if(*s == '*') {
            id[i] = ANY;
            end = (char *) s + 1;
        } else {
            id[i] = (uint32_t) strtoul(s, &end, 16);
            if(end == s)
                return 0;
        }
        if(*end != (i + 1 < count ? ':' : 0))
            return 0;
        s = end + 1;
    }
    return 1;
}

static int parse_match(driver_t *d, const char *value) {
    if(d->matches == MAX_MATCHES)
        return 0;
    match_t *m = &d->match[d->matches];
    if(strncmp(value, "pci ", 4) == 0) {
        m->by_class = 0;
        if(!parse_ids(value + 4, m->id, 2))
            return 0;
    } else if(strncmp(value, "pci-class ", 10) == 0) {
        m->by_class = 1;
        if(!parse_ids(value + 10, m->id, 3))
            return 0;
    } else {
        return 0;
    }
    d->matches++;
    return 1;
}

static char *trim(char *s) {
    while(*s == ' ' || *s == '\t')
        s++;
    char *end = s + strlen(s);
    while(end > s && strchr(" \t\r", end[-1]))
        *--end = 0;
    return s;
}

static int parse_manifest(driver_t *d, char *text) {
    int line = 0;
    for(char *next; text; text = next) {
        line++;
        if((next = strchr(text, '\n')) != NULL)
            *next++ = 0;
        char *key = trim(text), *value = strchr(key, '=');
        if(*key == 0 || *key == '#')
            continue;
        if(value) {
            *value++ = 0;
            key = trim(key);
            value = trim(value);
            if(strcmp(key, "class") == 0 && strlen(value) < sizeof(d->class_name)) {
                strcpy(d->class_name, value);
                continue;
            }
            if(strcmp(key, "match") == 0 && parse_match(d, value))
                continue;
            if(strcmp(key, "open") == 0 && (strcmp(value, "any") == 0 || strcmp(value, "system") == 0)) {
                d->open_any = value[0] == 'a';
                continue;
            }
        }
        dprintf(2, "devmgr: %s.drv: line %d is wrong\n", d->name, line);
        return 0;
    }
    return d->matches > 0;
}

static void read_drivers(void) {
    char path[128], text[1024];
    snprintf(path, sizeof(path), "%s/system/drivers", base);
    DIR *dir = opendir(path);
    if(dir == NULL)
        return;
    struct dirent *e;
    while((e = readdir(dir)) != NULL && num_drivers < MAX_DRIVERS) {
        driver_t *d = &drivers[num_drivers];
        if(e->d_name[0] == '.' || strlen(e->d_name) >= sizeof(d->name))
            continue;
        memset(d, 0, sizeof(*d));
        strcpy(d->name, e->d_name);
        snprintf(path, sizeof(path), "%s/system/drivers/%s/%s.drv", base, d->name, d->name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if(fd < 0)
            continue;
        ssize_t n = read(fd, text, sizeof(text) - 1);
        close(fd);
        if(n <= 0)
            continue;
        text[n] = 0;
        if(parse_manifest(d, text))
            num_drivers++;
    }
    closedir(dir);
}

/* ---- Devices ---- */

static int matches(const match_t *m, const mx_device_info_t *i) {
    if(i->bus != MX_BUS_PCI)
        return 0;
    uint32_t id[3] = { i->pci.vendor, i->pci.device, 0 };
    if(m->by_class) {
        id[0] = i->pci.class_code;
        id[1] = i->pci.subclass;
        id[2] = i->pci.progif;
    }
    for(int k = 0; k < (m->by_class ? 3 : 2); k++)
        if(m->id[k] != ANY && m->id[k] != id[k])
            return 0;
    return 1;
}

static const driver_t *find_driver(const mx_device_info_t *i) {
    for(int d = 0; d < num_drivers; d++)
        for(int m = 0; m < drivers[d].matches; m++)
            if(matches(&drivers[d].match[m], i))
                return &drivers[d];
    return NULL;
}

static void find_devices(void) {
    mx_handle_t system;
    mx_status_t st = mx_system_open(&system);
    if(st != MX_OK) {
        printf("devmgr: no list of devices: %s\n", mx_status_str(st));
        return;
    }
    uint32_t count;
    mx_device_info_t *list = h_query_list(system, MX_INFO_DEVICES, &count);
    mx_handle_close(system);
    for(uint32_t i = 0; list && i < count && num_devices < MAX_DEVICES; i++) {
        const mx_device_info_t *info = &list[i];
        const driver_t *drv = find_driver(info);
        if(drv == NULL || (info->flags & MX_DEVICE_TAKEN))
            continue;                   // nobody's, or the kernel drives it
        int number = 0;
        for(int k = 0; k < num_devices; k++)
            number += devices[k].driver == drv;
        device_t *d = &devices[num_devices++];
        d->driver = drv;
        d->index = i;
        d->delay = DELAY_MIN;
        snprintf(d->r.name, sizeof(d->r.name), "%s%d", drv->name, number);
        snprintf(d->r.device, sizeof(d->r.device), "%s", info->name);
        strcpy(d->r.class_name, drv->class_name);
        d->r.state = DEVMGR_WAITING;
    }
    free(list);
}

// What a driver may do besides its device: nothing
static mx_status_t make_subject(const device_t *d, mx_handle_t *out) {
    char system_dir[80];
    snprintf(system_dir, sizeof(system_dir), "%s/system", base);
    mx_subject_rule_t rules[] = {
        { system_dir, MX_PATH_READ, 0 },
        { "/config/firmware", MX_PATH_READ, 0 },
    };
    mx_subject_args_t a = {
        .options = MX_SUBJECT_SET_IDENTITY, .badge = BADGE_NOBODY, .rules = rules, .num_rules = 2,
    };
    snprintf(a.name, sizeof(a.name), "driver:%s", d->r.name);
    return mx_subject_create(&a, out);
}

static void start(device_t *d) {
    char path[128];
    mx_handle_t subject = MX_HANDLE_INVALID, theirs = MX_HANDLE_INVALID, device = MX_HANDLE_INVALID;
    d->started = mx_clock_get_monotonic();
    d->process = d->control = MX_HANDLE_INVALID;
    snprintf(path, sizeof(path), "%s/system/drivers/%s/%s", base, d->driver->name, d->driver->name);
    mx_status_t st = make_subject(d, &subject);
    if(st == MX_OK)
        st = mx_device_open(d->index, 0, &device);
    if(st == MX_OK)
        st = mx_channel_create(0, &d->control, &theirs);
    if(st == MX_OK) {
        mx_handle_t give[2] = { theirs, device };
        char *argv[] = { path, d->r.name, NULL };
        mx_spawn_t s = { .path = path, .argv = argv, .handles = give, .num_handles = 2, .options = MX_SPAWN_NEW_PGROUP };
        st = mx_spawn_as(&s, subject, &d->process);
    }
    if(st == MX_OK) {
        theirs = device = MX_HANDLE_INVALID;    // the driver's now
        mx_process_info_t info;
        if(mx_process_get_info(d->process, &info) == MX_OK)
            d->r.pid = info.pid;
        d->r.state = DEVMGR_STARTING;
    }
    mx_handle_close(subject);
    mx_handle_close(theirs);
    mx_handle_close(device);
    if(st != MX_OK) {
        dprintf(2, "devmgr: %s: can't start: %s\n", d->r.name, mx_status_str(st));
        mx_handle_close(d->control);
        d->control = MX_HANDLE_INVALID;
    }
}

// Not running: ended, or never started. ok: it wanted to end
static void ended(device_t *d, int ok) {
    mx_handle_close(d->process);
    mx_handle_close(d->control);
    d->process = d->control = MX_HANDLE_INVALID;
    d->r.pid = 0;
    mx_time_t now = mx_clock_get_monotonic();
    if(now - d->started >= LONG_ENOUGH) {
        d->failures = 0;
        d->delay = DELAY_MIN;
    }
    if(ok || ++d->failures == MAX_FAILURES) {
        d->r.state = DEVMGR_STOPPED;
        if(!ok)
            dprintf(2, "devmgr: %s: fails again and again, given up\n", d->r.name);
        return;
    }
    d->r.state = DEVMGR_WAITING;
    d->start_at = now + d->delay;
    d->delay = d->delay * 2 < DELAY_MAX ? d->delay * 2 : DELAY_MAX;
}

static void try_start(device_t *d) {
    start(d);
    if(d->process == MX_HANDLE_INVALID)
        ended(d, 0);
}

static void read_control(device_t *d) {
    drv_msg_t m;
    if(mx_channel_read(d->control, &m, sizeof(m), NULL, 0, NULL, NULL) != MX_OK) {
        mx_handle_close(d->control);    // its end will be seen by its process handle
        d->control = MX_HANDLE_INVALID;
    } else if(m.op == DRV_CTL_READY) {
        d->r.state = DEVMGR_RUNNING;
    }
}

/* ---- Clients ---- */

static mx_status_t open_driver(const client_t *c, const char *name, mx_handle_t *out) {
    for(int i = 0; i < num_devices; i++) {
        device_t *d = &devices[i];
        if(strncmp(d->r.name, name, sizeof(d->r.name)) != 0)
            continue;
        if(!c->is_system && !d->driver->open_any)
            return MX_ERR_NOT_PERMITTED;
        if(d->r.state == DEVMGR_WAITING)
            return MX_ERR_SHOULD_WAIT;
        if(d->control == MX_HANDLE_INVALID)
            return MX_ERR_PEER_CLOSED;
        mx_handle_t theirs;
        mx_status_t st = mx_channel_create(0, out, &theirs);
        if(st != MX_OK)
            return st;
        drv_msg_t m = { .op = DRV_CTL_CLIENT };
        if((st = mx_channel_write(d->control, &m, sizeof(m), &theirs, 1)) != MX_OK) {
            mx_handle_close(theirs);
            mx_handle_close(*out);
            *out = MX_HANDLE_INVALID;
            return st == MX_ERR_PEER_CLOSED ? MX_ERR_SHOULD_WAIT : st;      // it has just ended
        }
        return MX_OK;
    }
    return MX_ERR_NOT_FOUND;
}

// Answers one request; 0: the client is to be dropped
static int serve(client_t *c) {
    devmgr_msg_t m;
    mx_handle_t give = MX_HANDLE_INVALID;
    uint32_t bytes = 0;
    if(mx_channel_read(c->channel, &m, sizeof(m), NULL, 0, &bytes, NULL) != MX_OK || bytes != sizeof(m))
        return 0;
    if(m.op == DEVMGR_OP_LIST) {
        m.status = m.value < (uint32_t) num_devices ? MX_OK : MX_ERR_NOT_FOUND;
        if(m.status == MX_OK)
            m.record = devices[m.value].r;
    } else if(m.op == DEVMGR_OP_OPEN) {
        m.status = open_driver(c, m.record.name, &give);
    } else {
        m.status = MX_ERR_INVALID_ARGS;
    }
    if(mx_channel_write(c->channel, &m, sizeof(m), &give, give != MX_HANDLE_INVALID) == MX_OK)
        return 1;
    mx_handle_close(give);
    return 0;
}

static void accept_clients(mx_handle_t service) {
    mx_handle_t channel, subject;
    while(mx_svc_accept_client(service, 0, &channel, &subject) == MX_OK) {
        int i = 0;
        while(i < MAX_CLIENTS && clients[i].channel != MX_HANDLE_INVALID)
            i++;
        if(i < MAX_CLIENTS)
            clients[i] = (client_t) { channel, subject == MX_HANDLE_INVALID };
        else
            mx_handle_close(channel);
        mx_handle_close(subject);
    }
}

/* ---- The loop ---- */

#define WHAT(kind, i)   ((uint64_t) (kind) << 32 | (uint32_t) (i))
enum { SERVICE, CLIENT, CONTROL, PROCESS };

int main(void) {
    mx_handle_t registry, service;
    if(getcwd(base, sizeof(base)) == NULL || strcmp(base, "/") == 0)
        base[0] = 0;
    for(int i = 0; i < MAX_CLIENTS; i++)
        clients[i].channel = MX_HANDLE_INVALID;
    mx_status_t st = mx_svc_root(&registry);
    if(st == MX_OK)
        st = mx_svc_register(registry, DEVMGR_SERVICE, &service);
    if(st != MX_OK) {
        dprintf(2, "devmgr: can't register the service: %s\n", mx_status_str(st));
        return 1;
    }
    read_drivers();
    find_devices();
    for(int i = 0; i < num_devices; i++)
        try_start(&devices[i]);
    for(;;) {
        mx_waitset_t ws;
        mx_wait_result_t ready[1 + MAX_CLIENTS + 2 * MAX_DEVICES];
        uint32_t count = 0;
        mx_duration_t timeout = MX_TIME_INFINITE;
        mx_time_t now = mx_clock_get_monotonic();
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, service, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, WHAT(SERVICE, 0));
        for(int i = 0; i < MAX_CLIENTS; i++)
            if(clients[i].channel != MX_HANDLE_INVALID)
                mx_waitset_add(&ws, clients[i].channel, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, WHAT(CLIENT, i));
        for(int i = 0; i < num_devices; i++) {
            device_t *d = &devices[i];
            if(d->r.state == DEVMGR_WAITING) {
                if(d->start_at <= now)
                    try_start(d);
                if(d->r.state == DEVMGR_WAITING && (timeout < 0 || d->start_at - now < timeout))
                    timeout = d->start_at - now;
            }
            if(d->process != MX_HANDLE_INVALID)
                mx_waitset_add(&ws, d->process, MX_SIGNAL_TERMINATED, WHAT(PROCESS, i));
            if(d->control != MX_HANDLE_INVALID)
                mx_waitset_add(&ws, d->control, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, WHAT(CONTROL, i));
        }
        st = mx_waitset_wait(&ws, timeout, ready, sizeof(ready) / sizeof(ready[0]), &count);
        if(st != MX_OK && st != MX_ERR_TIMED_OUT && st != MX_ERR_INTERRUPTED)
            mx_nanosleep(MX_MSEC(50));  // out of memory for the moment
        for(uint32_t r = 0; st == MX_OK && r < count; r++) {
            uint32_t i = (uint32_t) ready[r].cookie;
            int32_t status = 1;
            switch(ready[r].cookie >> 32) {
                case SERVICE:
                    if(!(ready[r].pending & MX_SIGNAL_READABLE)) {
                        dprintf(2, "devmgr: service registry disconnected\n");
                        return 1;       // the drivers end too: their control channels close
                    }
                    accept_clients(service);
                    break;
                case CLIENT:
                    if(!(ready[r].pending & MX_SIGNAL_READABLE) || !serve(&clients[i])) {
                        mx_handle_close(clients[i].channel);
                        clients[i].channel = MX_HANDLE_INVALID;
                    }
                    break;
                case CONTROL:
                    if(devices[i].control == ready[r].handle)
                        read_control(&devices[i]);
                    break;
                case PROCESS:
                    mx_process_wait(devices[i].process, 0, &status);
                    dprintf(2, "devmgr: %s: the driver ended (status 0x%x)\n", devices[i].r.name, status);
                    devices[i].r.restarts++;
                    ended(&devices[i], status == 0);
                    break;
            }
        }
    }
}
