/*
 * Is there an internet behind the default route? An address and a link say
 * nothing about it: the router may have lost its line. netd opens TCP
 * connections to a few known hosts (/config/netd/online.cfg) at the same
 * time; one that is accepted means yes, none within CHECK_TIME means no.
 *
 * A check runs when the default route changes and when somebody's traffic
 * gets no answer (NETCTL_EV_UNANSWERED of the kernel, a DNS timeout), so a
 * lost line shows as soon as a program runs into it. Nothing tells an idle
 * computer that the line went or came back: that is what the slow repeated
 * check is for.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "netd.h"

#define TARGETS 4U
#define CHECK_TIME    MX_SEC(5)
#define ONLINE_PERIOD MX_SEC(60)
#define SUSPECT_GAP   MX_SEC(10)    /* between checks because of missing answers */
#define LIMITED_FIRST MX_SEC(3)     /* pauses while there is no internet: doubling ... */
#define LIMITED_MAX   MX_SEC(30)    /* ... up to this */

typedef struct {
    struct sockaddr_in address;
    int fd;                     /* -1: no connection is being made */
    mx_handle_t handle;
} target_t;

static target_t targets[TARGETS];
static uint32_t target_count;

/* The default route the state is about: everything 0 when there is none */
typedef struct {
    uint32_t ifindex;
    netd_addr_t address, gateway;
} path_t;

static path_t path;
static uint8_t state = NETD_NET_UNKNOWN;
static int checking;
static mx_time_t started;       /* the last check */
static mx_time_t next = NETD_NEVER;     /* the check's end or the next one's start */
static mx_duration_t pause_limited = LIMITED_FIRST;

static void add_target(const char *host, unsigned long port) {
    netd_addr_t a;
    if(target_count == TARGETS || netd_addr_parse(host, &a) < 0 || a.family != NETD_AF_INET ||
       port == 0 || port > 65535)
        return;
    target_t *t = &targets[target_count++];
    t->address.sin_family = AF_INET;
    t->address.sin_port = htons((uint16_t) port);
    t->address.sin_addr.s_addr = netd_addr_get_ipv4(&a);
}

void online_init(void) {
    char text[1024];
    memset(targets, 0, sizeof(targets));
    for(uint32_t i = 0; i < TARGETS; i++)
        targets[i].fd = -1;
    if(store_read(NETD_ONLINE_FILE_PATH, text, sizeof(text)) < 0)
        return;                 /* no file: no checks */
    for(char *line = text; line && *line;) {
        char *end = strchr(line, '\n');
        if(end)
            *end++ = 0;
        char host[32];
        unsigned port;
        if(strncmp(line, "off", 3) == 0) {
            target_count = 0;
            return;
        }
        if(sscanf(line, "check %31s %u", host, &port) == 2)
            add_target(host, port);
        line = end;
    }
}

uint8_t online_connectivity(const iface_t *f) {
    return f->link.ifindex == path.ifindex ? state : NETD_NET_UNKNOWN;
}

static void close_target(target_t *t) {
    if(t->fd < 0)
        return;
    mx_handle_close(t->handle);
    close(t->fd);
    t->fd = -1;
}

static void stop(void) {
    for(uint32_t i = 0; i < target_count; i++)
        close_target(&targets[i]);
    checking = 0;
}

static void set_state(uint8_t to) {
    if(state == to)
        return;
    if(to == NETD_NET_LIMITED)
        printf("netd: no internet connection\n");
    else if(state == NETD_NET_LIMITED && to == NETD_NET_ONLINE)
        printf("netd: the internet is back\n");
    state = to;
    service_notify(NETD_EVENT_INTERFACES, path.ifindex);
}

static void finish(int online) {
    stop();
    if(online) {
        pause_limited = LIMITED_FIRST;
        next = netd_now() + ONLINE_PERIOD;
    } else {
        next = netd_now() + pause_limited;
        pause_limited = pause_limited * 2 < LIMITED_MAX ? pause_limited * 2 : LIMITED_MAX;
    }
    set_state(online ? NETD_NET_ONLINE : NETD_NET_LIMITED);
}

/* 0: the connection is being made; -1: it can't be */
static int open_target(target_t *t) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if(fd < 0)
        return -1;
    if(fcntl(fd, F_SETFL, O_NONBLOCK) < 0 ||
       (connect(fd, (struct sockaddr *) &t->address, sizeof(t->address)) < 0 &&
        errno != EINPROGRESS) ||
       mx_handle_from_fd(fd, MX_RIGHT_WAIT, &t->handle) != MX_OK) {
        close(fd);
        return -1;
    }
    t->fd = fd;
    return 0;
}

static void check(void) {
    int open = 0;
    stop();
    started = netd_now();
    for(uint32_t i = 0; i < target_count; i++)
        open += open_target(&targets[i]) == 0;
    if(open == 0) {
        finish(0);
        return;
    }
    checking = 1;
    next = started + CHECK_TIME;
}

void online_update(void) {
    const iface_t *f = iface_default();
    path_t now;
    memset(&now, 0, sizeof(now));
    if(f) {
        now.ifindex = f->link.ifindex;
        now.address = f->addresses[0];
        now.gateway = f->gateway;
    }
    if(target_count == 0 || memcmp(&now, &path, sizeof(now)) == 0)
        return;
    stop();
    set_state(NETD_NET_UNKNOWN);
    path = now;
    pause_limited = LIMITED_FIRST;
    next = f ? netd_now() : NETD_NEVER;
}

void online_suspect(void) {
    /* Without internet missing answers are no news (the check's own among them) */
    if(checking || state != NETD_NET_ONLINE)
        return;
    netd_deadline(&next, started + SUSPECT_GAP);
}

void online_wait_add(mx_waitset_t *ws, mx_time_t *deadline) {
    for(uint32_t i = 0; i < target_count; i++)
        if(targets[i].fd >= 0)
            mx_waitset_add(ws, targets[i].handle, MX_SIGNAL_WRITABLE | MX_SIGNAL_ERROR,
                           NETD_COOKIE(NETD_SRC_ONLINE, i));
    netd_deadline(deadline, next);
}

void online_ready(uint32_t index) {
    if(index >= target_count || targets[index].fd < 0)
        return;
    int error = 0;
    socklen_t length = sizeof(error);
    if(getsockopt(targets[index].fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0)
        error = errno;
    close_target(&targets[index]);
    if(error == 0) {
        finish(1);
        return;
    }
    for(uint32_t i = 0; i < target_count; i++)
        if(targets[i].fd >= 0)
            return;
    finish(0);                  /* every one refused or is unreachable */
}

void online_timers(mx_time_t now) {
    if(next > now)
        return;
    if(checking)
        finish(0);
    else
        check();
}
