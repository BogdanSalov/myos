/*
 * seatd: gives the screen and the input devices to one session at a time
 * (include/lib/seat.h). Started by init; the service "seat" of init's
 * registry (libsys/svc.h).
 *
 * Sessions connect through the registry and register virtual terminals:
 * consoled VT 1..6, the compositor VT 7. Nothing else is given the screen
 * (other programs go through the compositor: a window, or its full screen
 * mode). Everything goes over libsys handles: each session has a channel to
 * seatd, and the devices travel on it as fd handles with only the rights the
 * session needs.
 *
 * For every session seatd opens /dev/fb itself (it holds the master, so it
 * may) and keeps that descriptor; showing a session makes its open the fb
 * master and gives it handles to that open and to new opens of the input
 * devices. seatd keeps a descriptor of each open it hands out: leaving a
 * session revokes its input opens (INPUTIO_REVOKE: every descriptor and
 * handle of them is dead, a handle gets MX_SIGNAL_ERROR) and tells it to stop
 * drawing.
 *
 * Ctrl+Alt+F1..F12 switches: seatd reads the keyboard too (an open of its own,
 * never revoked; a session that grabs the keyboard hides it, then the session
 * asks with SEAT_SWITCH). When the session shown goes away (its channel
 * closes), VT 1 (or the lowest one left) comes back; with no session at all
 * the kernel's console shows.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <input.h>
#include <fb.h>
#include <seat.h>
#include <keymap.h>
#include <libsys.h>

#define MAX_CLIENTS 8
#define ACK_WAIT    500     // ms a session gets to stop drawing

// Rights of the device handles a session gets
#define RIGHTS_FB    (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHTS_FD)
#define RIGHTS_INPUT (MX_RIGHT_READ | MX_RIGHTS_FD)

typedef struct client {
    mx_handle_t ch;         // our end of its channel; MX_HANDLE_INVALID: free
    int first, count;       // its VTs
    int fb;                 // our copy of its /dev/fb open
    int kbd, mouse;         // our copies of its input opens (to revoke them)
} client_t;

static client_t clients[MAX_CLIENTS];
static int active = -1;     // the client shown
static int active_vt = 0;

static int owner(int vt) {
    for(int i = 0; i < MAX_CLIENTS; i++)
        if(clients[i].ch != MX_HANDLE_INVALID && clients[i].count > 0 && vt >= clients[i].first &&
           vt < clients[i].first + clients[i].count)
            return i;
    return -1;
}

// A message with the handles hv (they move; closed if it can't be sent)
static int send_msg(client_t *c, uint32_t type, int vt, int value, mx_handle_t *hv, uint32_t nh) {
    seat_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.vt = vt;
    m.value = value;
    if(mx_channel_write(c->ch, &m, sizeof(m), hv, nh) == MX_OK)
        return 0;
    for(uint32_t i = 0; i < nh; i++)
        mx_handle_close(hv[i]);
    return -1;
}

// A whole message from a client: 1, 0 nothing within wait_ms, -1 gone
static int read_msg(client_t *c, seat_msg_t *m, int wait_ms) {
    while(1) {
        mx_handle_t hv[4];
        uint32_t nb = 0, nh = 0;
        mx_status_t st = mx_channel_read_wait(c->ch, m, sizeof(*m), hv, 4,
                                              wait_ms > 0 ? MX_MSEC(wait_ms) : 0, &nb, &nh);
        if(st == MX_ERR_SHOULD_WAIT || st == MX_ERR_TIMED_OUT || st == MX_ERR_INTERRUPTED)
            return 0;
        if(st != MX_OK)
            return -1;
        for(uint32_t i = 0; i < nh; i++)
            mx_handle_close(hv[i]);     // sessions send none
        if(nb == sizeof(*m))
            return 1;
    }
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

// A handle to our descriptor's open with rights, added to hv
static void add_device(int fd, mx_rights_t rights, int bit, mx_handle_t *hv, uint32_t *n, int *devs) {
    if(fd >= 0 && mx_handle_from_fd(fd, rights, &hv[*n]) == MX_OK) {
        (*n)++;
        *devs |= bit;
    }
}

static int open_input(const char *path) {
    return open((char *) path, O_RDONLY | O_CLOEXEC);
}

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
    if(c->ch == MX_HANDLE_INVALID)
        return;         // went away while the other one was asked to stop
    if(c->fb < 0)
        c->fb = open("/dev/fb", O_RDWR | O_CLOEXEC);
    mx_handle_t hv[3];
    uint32_t n = 0;
    int devs = 0;
    if(c->fb >= 0 && ioctl(c->fb, FBIO_SET_MASTER, 0) == 0)
        add_device(c->fb, RIGHTS_FB, SEAT_DEV_FB, hv, &n, &devs);
    c->kbd = open_input("/dev/input/keyboard");
    add_device(c->kbd, RIGHTS_INPUT, SEAT_DEV_KBD, hv, &n, &devs);
    c->mouse = open_input("/dev/input/mouse");
    add_device(c->mouse, RIGHTS_INPUT, SEAT_DEV_MOUSE, hv, &n, &devs);
    active = o;
    active_vt = vt;
    if(send_msg(c, SEAT_ENABLE, vt, devs, hv, n) < 0)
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
    if(c->ch == MX_HANDLE_INVALID)
        return;
    revoke(c);
    close_fd(&c->fb);
    mx_handle_close(c->ch);
    c->ch = MX_HANDLE_INVALID;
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
    c->fb = open("/dev/fb", O_RDWR | O_CLOEXEC);
    send_msg(c, SEAT_OPENED, first, count, NULL, 0);
    // The first session is shown at once, and a new one asked for (not VT 1..6
    // at the start: consoled comes first)
    if(active < 0 || first > 6)
        switch_to(first);
}

// Everything client i sent (or its end: dropped)
static void client_requests(int i) {
    while(clients[i].ch != MX_HANDLE_INVALID) {
        seat_msg_t m;
        int r = read_msg(&clients[i], &m, 0);
        if(r < 0) {
            drop_client(i);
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
}

// New sessions: the registry sends each one's channel end
static void accept_clients(mx_handle_t svc) {
    mx_handle_t ch;
    while(mx_svc_accept(svc, 0, &ch) == MX_OK) {
        int slot = -1;
        for(int i = 0; i < MAX_CLIENTS && slot < 0; i++)
            if(clients[i].ch == MX_HANDLE_INVALID)
                slot = i;
        if(slot < 0) {
            mx_handle_close(ch);    // its open sees the channel closed
            continue;
        }
        clients[slot].ch = ch;
        clients[slot].count = 0;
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

static void read_keys(int watch, keymap_t *km) {
    input_event_t ev[32];
    long got;
    while((got = read(watch, ev, sizeof(ev))) > 0) {
        for(int i = 0; i < (int) (got / sizeof(input_event_t)); i++) {
            if(ev[i].type != EV_KEY)
                continue;
            uint32_t mods = keymap_update(km, ev[i].code, ev[i].value);
            int f = fkey(ev[i].code);
            if(f && ev[i].value == 1 &&
               (mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) == (INPUT_MOD_CTRL | INPUT_MOD_ALT))
                switch_to(f);
        }
    }
}

int main() {
    for(int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].ch = MX_HANDLE_INVALID;
        clients[i].fb = clients[i].kbd = clients[i].mouse = -1;
    }
    mx_handle_t root, svc;
    mx_status_t st = mx_svc_root(&root);
    if(st == MX_OK)
        st = mx_svc_register(root, SEAT_SERVICE, &svc);
    if(st != MX_OK) {
        fprintf(stderr, "seatd: can't register \"%s\" with init: %s\n", SEAT_SERVICE, strerror(-st));
        return 1;
    }
    int watch = open_input("/dev/input/keyboard");
    mx_handle_t watch_h = MX_HANDLE_INVALID;
    if(watch >= 0) {
        fcntl(watch, F_SETFL, O_NONBLOCK);
        mx_handle_from_fd(watch, MX_RIGHT_WAIT, &watch_h);
    } else {
        fprintf(stderr, "seatd: no keyboard: Ctrl+Alt+Fn does not switch\n");
    }
    keymap_t km;
    memset(&km, 0, sizeof(km));

    while(1) {
        // Level-triggered: after a wake everything is looked at again
        mx_waitset_t ws;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, svc, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        if(watch_h != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, watch_h, MX_SIGNAL_READABLE, 0);
        for(int i = 0; i < MAX_CLIENTS; i++)
            if(clients[i].ch != MX_HANDLE_INVALID)
                mx_waitset_add(&ws, clients[i].ch, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        mx_wait_result_t res[2 + MAX_CLIENTS];
        uint32_t n = 0;
        mx_waitset_wait(&ws, MX_TIME_INFINITE, res, 2 + MAX_CLIENTS, &n);
        if(mx_object_wait_one(svc, MX_SIGNAL_PEER_CLOSED, 0, NULL) == MX_OK &&
           mx_object_wait_one(svc, MX_SIGNAL_READABLE, 0, NULL) != MX_OK) {
            fprintf(stderr, "seatd: init closed the registry\n");
            return 1;
        }
        accept_clients(svc);
        if(watch >= 0)
            read_keys(watch, &km);
        for(int i = 0; i < MAX_CLIENTS; i++)
            client_requests(i);
        show_something();
    }
    return 0;
}
