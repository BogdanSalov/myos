/*
 * seatd: gives the screen and the input devices to one session at a time
 * (include/lib/seat.h). Started by init.
 *
 * Sessions connect to SEAT_SOCKET and register virtual terminals: consoled
 * VT 1..6, the compositor VT 7. Nothing else is given the screen (other
 * programs go through the compositor: a window, or its full screen mode). For every session seatd opens /dev/fb itself
 * (it holds the master, so it may) and keeps that open; showing a session
 * makes its open the fb master and gives it new opens of the input devices. Leaving a
 * session revokes its input opens (INPUTIO_REVOKE) and tells it to stop drawing.
 *
 * Ctrl+Alt+F1..F12 switches: seatd reads the keyboard too (an open of its own,
 * never revoked; a session that grabs the keyboard hides it, then the session
 * asks with SEAT_SWITCH). When the session shown goes away, VT 1 (or the lowest
 * one left) comes back; with no session at all the kernel's console shows.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <input.h>
#include <fb.h>
#include <seat.h>
#include <keymap.h>

#define MAX_CLIENTS 8
#define ACK_WAIT    500     // ms a session gets to stop drawing

typedef struct client {
    int fd;                 // -1: free
    int first, count;       // its VTs
    int fb;                 // our copy of its /dev/fb open
    int kbd, mouse;         // our copies of its input opens (to revoke them)
} client_t;

static client_t clients[MAX_CLIENTS];
static int active = -1;     // the client shown
static int active_vt = 0;

static void log_msg(const char *s) {
    fprintf(stderr, "seatd: %s\n", s);
}

static int owner(int vt) {
    for(int i = 0; i < MAX_CLIENTS; i++)
        if(clients[i].fd >= 0 && clients[i].count > 0 && vt >= clients[i].first &&
           vt < clients[i].first + clients[i].count)
            return i;
    return -1;
}

static int send_msg(client_t *c, uint32_t type, int vt, int value, int *fds, int nfds) {
    seat_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.vt = vt;
    m.value = value;
    long r = nfds > 0 ? send_fds(c->fd, &m, sizeof(m), fds, nfds) : send(c->fd, &m, sizeof(m), MSG_NOSIGNAL);
    return r == (long) sizeof(m) ? 0 : -1;
}

// A whole message from a client: 1, 0 nothing within wait_ms, -1 closed
static int read_msg(client_t *c, seat_msg_t *m, int wait_ms) {
    struct pollfd pf = {c->fd, POLLIN, 0};
    if(poll(&pf, 1, wait_ms) <= 0)
        return 0;
    int got = 0;
    while(got < (int) sizeof(*m)) {
        long r = recv(c->fd, (char *) m + got, sizeof(*m) - got, 0);
        if(r <= 0) {
            if(r < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            return -1;
        }
        got += r;
    }
    return 1;
}

static void close_fd(int *fd) {
    if(*fd >= 0)
        close(*fd);
    *fd = -1;
}

static void revoke(client_t *c) {
    if(c->kbd >= 0)
        ioctl(c->kbd, INPUTIO_REVOKE, 0);
    if(c->mouse >= 0)
        ioctl(c->mouse, INPUTIO_REVOKE, 0);
    close_fd(&c->kbd);
    close_fd(&c->mouse);
}

static void drop_client(int i);

/**
 * Tells the session shown to stop drawing and waits a moment for its answer
 */
static void disable(int i) {
    client_t *c = &clients[i];
    revoke(c);
    if(send_msg(c, SEAT_DISABLE, active_vt, 0, NULL, 0) < 0)
        return;
    unsigned long end = ticks() + ACK_WAIT;
    while(ticks() < end) {
        seat_msg_t m;
        int r = read_msg(c, &m, (int) (end - ticks()));
        if(r < 0) {
            drop_client(i);
            return;
        }
        if(r == 1 && m.type == SEAT_DISABLED)
            return;
    }
}

static void switch_to(int vt);

/**
 * Shows VT vt (of a registered session)
 */
static void switch_to(int vt) {
    int o = owner(vt);
    if(o < 0 || (o == active && vt == active_vt))
        return;
    if(o == active) {
        // Another VT of the same session: it keeps its devices
        active_vt = vt;
        send_msg(&clients[o], SEAT_ENABLE, vt, 0, NULL, 0);
        return;
    }
    if(active >= 0) {
        int a = active;
        active = -1;
        disable(a);
    }
    client_t *c = &clients[o];
    if(c->fb < 0)
        c->fb = open("/dev/fb", O_RDWR);
    int fds[3], n = 0, devs = 0;
    if(c->fb >= 0 && ioctl(c->fb, FBIO_SET_MASTER, 0) == 0) {
        fds[n++] = c->fb;
        devs |= SEAT_DEV_FB;
    }
    c->kbd = open("/dev/input/keyboard", O_RDONLY);
    if(c->kbd >= 0) {
        fds[n++] = c->kbd;
        devs |= SEAT_DEV_KBD;
    }
    c->mouse = open("/dev/input/mouse", O_RDONLY);
    if(c->mouse >= 0) {
        fds[n++] = c->mouse;
        devs |= SEAT_DEV_MOUSE;
    }
    active = o;
    active_vt = vt;
    if(send_msg(c, SEAT_ENABLE, vt, devs, fds, n) < 0)
        drop_client(o);
}

// The VT to show when nothing is shown: 1 if someone has it, else the lowest one
static void show_something() {
    if(active >= 0)
        return;
    for(int vt = 1; vt <= SEAT_MAX_VT; vt++) {
        if(owner(vt) >= 0) {
            switch_to(vt);
            return;
        }
    }
}

static void drop_client(int i) {
    client_t *c = &clients[i];
    if(c->fd < 0)
        return;
    revoke(c);
    close_fd(&c->fb);
    close_fd(&c->fd);
    c->count = 0;
    if(active == i) {
        active = -1;
        active_vt = 0;
    }
}

static void open_request(int i, seat_msg_t *m) {
    client_t *c = &clients[i];
    int first = m->vt, count = m->value;
    if(count < 1)
        count = 1;
    // Only the consoles (VT 1..6) and the desktop (VT 7, the compositor) get the
    // screen: every other program shows through the compositor
    if(first == 0)
        first = SEAT_DESKTOP_VT;
    int ok = ((first == 1 && count <= SEAT_CONSOLE_VTS) || (first == SEAT_DESKTOP_VT && count == 1)) &&
             c->count == 0;
    for(int v = first; ok && v < first + count; v++)
        ok = owner(v) < 0;
    if(!ok) {
        send_msg(c, SEAT_OPENED, first, 0, NULL, 0);
        return;
    }
    c->first = first;
    c->count = count;
    c->fb = open("/dev/fb", O_RDWR);
    send_msg(c, SEAT_OPENED, first, count, NULL, 0);
    // The first session is shown at once, and a new one asked for (not VT 1..6
    // at the start: consoled comes first)
    if(active < 0 || first > 6)
        switch_to(first);
}

static void client_request(int i) {
    seat_msg_t m;
    int r = read_msg(&clients[i], &m, 0);
    if(r < 0) {
        drop_client(i);
        show_something();
        return;
    }
    if(r == 0)
        return;
    switch(m.type) {
        case SEAT_OPEN: open_request(i, &m); break;
        case SEAT_SWITCH: switch_to(m.vt); break;
        case SEAT_DISABLED: break;      // late: the wait was over
    }
}

static int fkey(uint16_t code) {
    if(code >= KC_F1 && code <= KC_F10)
        return code - KC_F1 + 1;
    if(code == KC_F11)
        return 11;
    if(code == KC_F12)
        return 12;
    return 0;
}

int main() {
    signal(SIGPIPE, SIG_IGN);
    for(int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].fd = clients[i].fb = clients[i].kbd = clients[i].mouse = -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, SEAT_SOCKET);
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if(ls < 0 || bind(ls, (struct sockaddr *) &addr, sizeof(addr)) < 0 || listen(ls, MAX_CLIENTS) < 0) {
        fprintf(stderr, "seatd: %s: %s\n", SEAT_SOCKET, strerror(errno));
        return 1;
    }
    int watch = open("/dev/input/keyboard", O_RDONLY);
    if(watch >= 0) {
        fcntl(watch, F_SETFD, FD_CLOEXEC);
        fcntl(watch, F_SETFL, O_NONBLOCK);
    } else {
        log_msg("no keyboard: Ctrl+Alt+Fn does not switch");
    }
    keymap_t km;
    memset(&km, 0, sizeof(km));
    input_event_t ev[32];

    while(1) {
        struct pollfd pf[2 + MAX_CLIENTS];
        int who[2 + MAX_CLIENTS];
        int n = 0;
        pf[n].fd = ls; pf[n].events = POLLIN; who[n++] = -1;
        if(watch >= 0) {
            pf[n].fd = watch; pf[n].events = POLLIN; who[n++] = -2;
        }
        for(int i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i].fd >= 0) {
                pf[n].fd = clients[i].fd;
                pf[n].events = POLLIN;
                who[n++] = i;
            }
        }
        if(poll(pf, n, -1) < 0)
            continue;
        for(int k = 0; k < n; k++) {
            if(pf[k].revents == 0)
                continue;
            if(who[k] == -1) {
                int c;
                while((c = accept(ls, NULL, NULL)) >= 0) {
                    int slot = -1;
                    for(int i = 0; i < MAX_CLIENTS && slot < 0; i++)
                        if(clients[i].fd < 0)
                            slot = i;
                    if(slot < 0) {
                        close(c);
                        continue;
                    }
                    fcntl(c, F_SETFD, FD_CLOEXEC);
                    clients[slot].fd = c;
                    clients[slot].count = 0;
                }
            } else if(who[k] == -2) {
                long got;
                while((got = read(watch, ev, sizeof(ev))) > 0) {
                    for(int i = 0; i < (int) (got / sizeof(input_event_t)); i++) {
                        if(ev[i].type != EV_KEY)
                            continue;
                        uint32_t mods = keymap_update(&km, ev[i].code, ev[i].value);
                        int f = fkey(ev[i].code);
                        if(f && ev[i].value == 1 &&
                           (mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) == (INPUT_MOD_CTRL | INPUT_MOD_ALT))
                            switch_to(f);
                    }
                }
            } else if(clients[who[k]].fd >= 0) {
                client_request(who[k]);
            }
        }
        show_something();
    }
    return 0;
}
