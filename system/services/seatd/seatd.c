/*
 * seatd: gives the screen and the input devices to one session at a time
 * (lib/libseat/include/seat.h). Started by init; the service "seat" of init's
 * registry (libsys/svc.h).
 *
 * Sessions connect through the registry and register virtual terminals:
 * consoled VT 1..6, the compositor VT 7. Nothing else is given the screen
 * (other programs go through the compositor: a window, or its full screen
 * mode). Everything goes over libsys handles: each session has a channel to
 * seatd, and the devices travel on it.
 *
 * For every session seatd opens /dev/fb itself (it holds the master, so it
 * may) and keeps that descriptor; showing a session makes its open the fb
 * master and hands it an fd handle to that open.
 *
 * The input devices are channels (kernel/include/shared/input.h): seatd is the one
 * program connected to the kernel's keyboard and mouse (mx_input_connect).
 * The session shown gets a new channel per device (its end without WRITE)
 * and seatd forwards every message of the device to it. Leaving a session
 * closes seatd's ends: whatever was queued can still be read, then the
 * session sees PEER_CLOSED. Nothing in the kernel has to be revoked, and a
 * driver in a program could hand seatd its channel the same way later.
 *
 * Ctrl+Alt+F1..F12 switches: seatd sees every key before the session and
 * keeps those. When the session shown goes away (its channel closes), VT 1
 * (or the lowest one left) comes back; with no session at all the kernel's
 * console shows. After the desktop its last picture stays for a moment: the
 * next one (login screen, desktop) takes its place without the consoles between.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <myos.h>
#include <input.h>
#include <fb.h>
#include <seat.h>
#include <keymap.h>
#include <libsys.h>

#define MAX_CLIENTS 8
#define ACK_WAIT    500     // ms a session gets to stop drawing
#define DESKTOP_GAP 1000    // ms the next desktop gets to come

// Rights of the device handles a session gets
#define RIGHTS_FB    (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHTS_FD)
#define RIGHTS_INPUT (MX_RIGHT_READ | MX_RIGHT_WAIT | MX_RIGHT_TRANSFER)

#define DEV_KBD     0
#define DEV_MOUSE   1
#define NDEVS       2

typedef struct client {
    mx_handle_t ch;         // our end of its channel; MX_HANDLE_INVALID: free
    int first, count;       // its VTs
    int fb;                 // our copy of its /dev/fb open
    mx_handle_t in[NDEVS];  // our ends of its input channels (while shown)
    int dropped[NDEVS];     // a message did not fit: SYN_DROPPED goes first
} client_t;

static client_t clients[MAX_CLIENTS];
static int active = -1;     // the client shown
static int active_vt = 0;
static int held_fb = -1;    // the open of a desktop that ended: still the master, nobody draws
static unsigned long held_until;
static mx_handle_t devs[NDEVS];     // our connections to the kernel's devices
static keymap_t km;                 // Ctrl and Alt held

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

// Its input ends: it gets what was sent, then PEER_CLOSED
static void revoke(client_t *c) {
    for(int d = 0; d < NDEVS; d++) {
        mx_handle_close(c->in[d]);
        c->in[d] = MX_HANDLE_INVALID;
        c->dropped[d] = 0;
    }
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

/**
 * A new channel for device d of c: our end kept, the other one (READ, WAIT,
 * TRANSFER) added to hv
 */
static void add_input(client_t *c, int d, int bit, mx_handle_t *hv, uint32_t *n, int *bits) {
    mx_handle_t ours, theirs;
    if(devs[d] == MX_HANDLE_INVALID || mx_channel_create(0, &ours, &theirs) != MX_OK)
        return;
    if(mx_handle_replace(theirs, RIGHTS_INPUT, &theirs) != MX_OK) {
        mx_handle_close(ours);
        return;
    }
    c->in[d] = ours;
    c->dropped[d] = 0;
    hv[(*n)++] = theirs;
    *bits |= bit;
    // The device's state (the pointer's position) follows the events queued
    input_get_info(devs[d]);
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
    int bits = 0;
    if(c->fb >= 0 && ioctl(c->fb, FBIO_SET_MASTER, 0) == 0)
        add_device(c->fb, RIGHTS_FB, SEAT_DEV_FB, hv, &n, &bits);
    close_fd(&held_fb);
    add_input(c, DEV_KBD, SEAT_DEV_KBD, hv, &n, &bits);
    add_input(c, DEV_MOUSE, SEAT_DEV_MOUSE, hv, &n, &bits);
    active = o;
    active_vt = vt;
    if(send_msg(c, SEAT_ENABLE, vt, bits, hv, n) < 0)
        drop_client(o);
}

// The VT to show when nothing is shown: 1 if someone has it, else the lowest one
static void show_something() {
    if(active >= 0 || (held_fb >= 0 && ticks() < held_until))
        return;
    for(int vt = 1; vt <= SEAT_MAX_VT; vt++) {
        if(owner(vt) >= 0) {
            switch_to(vt);
            return;
        }
    }
    close_fd(&held_fb);
}

static void drop_client(int i) {
    client_t *c = &clients[i];
    if(c->ch == MX_HANDLE_INVALID)
        return;
    revoke(c);
    if(active == i && c->first == SEAT_DESKTOP_VT) {
        close_fd(&held_fb);
        held_fb = c->fb;
        held_until = ticks() + DESKTOP_GAP;
        c->fb = -1;
    }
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

// A message of device d to the session shown (if it lost some: SYN_DROPPED first)
static void forward(int d, input_msg_t *m, uint32_t size) {
    if(active < 0 || clients[active].in[d] == MX_HANDLE_INVALID)
        return;
    client_t *c = &clients[active];
    if(c->dropped[d]) {
        input_msg_t drop;
        memset(&drop, 0, INPUT_MSG_SIZE(1));
        drop.type = INPUT_MSG_EVENTS;
        drop.count = 1;
        drop.ev[0].time_ns = m->type == INPUT_MSG_EVENTS ? m->ev[0].time_ns : 0;
        drop.ev[0].type = EV_SYN;
        drop.ev[0].code = SYN_DROPPED;
        if(mx_channel_write(c->in[d], &drop, INPUT_MSG_SIZE(1), NULL, 0) != MX_OK)
            return;
        c->dropped[d] = 0;
    }
    mx_status_t st = mx_channel_write(c->in[d], m, size, NULL, 0);
    if(st == MX_ERR_SHOULD_WAIT) {
        c->dropped[d] = 1;
        if(d == DEV_MOUSE) input_get_info(devs[d]);
    } else if(st != MX_OK) {
        // It closed that channel: it doesn't want this device
        mx_handle_close(c->in[d]);
        c->in[d] = MX_HANDLE_INVALID;
    }
}

static void forward_keys(input_msg_t *m);

// Everything device d sent
static void read_device(int d) {
    static input_msg_t m;
    int r;
    while((r = input_read(devs[d], &m)) == 1) {
        if(d == DEV_KBD && m.type == INPUT_MSG_EVENTS)
            forward_keys(&m);
        else {
            if(d == DEV_MOUSE && m.type == INPUT_MSG_EVENTS)
                for(uint32_t i = 0; i < m.count; i++)
                    if(m.ev[i].type == EV_SYN && m.ev[i].code == SYN_DROPPED)
                        input_get_info(devs[d]);
            forward(d, &m, m.type == INPUT_MSG_EVENTS ? INPUT_MSG_SIZE(m.count) : INPUT_INFO_SIZE);
        }
    }
    if(r < 0) {
        fprintf(stderr, "seatd: input device %d went away\n", d);
        mx_handle_close(devs[d]);
        devs[d] = MX_HANDLE_INVALID;
    }
}

/**
 * Keys: group by group (a message may hold several), a group with the press
 * of Ctrl+Alt+Fn switches and goes to no session; the groups before it go
 * to the session that was shown, the ones after it to the new one
 */
static void forward_keys(input_msg_t *m) {
    static input_msg_t out;
    out.type = INPUT_MSG_EVENTS;
    out.count = 0;
    uint32_t start = 0;
    int vt = 0;
    for(uint32_t i = 0; i < m->count; i++) {
        input_event_t *e = &m->ev[i];
        if(e->type == EV_KEY) {
            uint32_t mods = keymap_update(&km, e->code, e->value);
            int f = fkey(e->code);
            if(f && e->value == 1 && (mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) == (INPUT_MOD_CTRL | INPUT_MOD_ALT))
                vt = f;
        }
        if(i + 1 < m->count && !(e->type == EV_SYN && e->code == SYN_REPORT))
            continue;
        // The group start..i
        if(vt) {
            if(out.count)
                forward(DEV_KBD, &out, INPUT_MSG_SIZE(out.count));
            out.count = 0;
            switch_to(vt);
            vt = 0;
        } else {
            memcpy(&out.ev[out.count], &m->ev[start], (i + 1 - start) * sizeof(input_event_t));
            out.count += i + 1 - start;
        }
        start = i + 1;
    }
    if(out.count)
        forward(DEV_KBD, &out, INPUT_MSG_SIZE(out.count));
}

int main() {
    for(int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].ch = MX_HANDLE_INVALID;
        clients[i].fb = -1;
        for(int d = 0; d < NDEVS; d++)
            clients[i].in[d] = MX_HANDLE_INVALID;
    }
    mx_handle_t root, svc;
    mx_status_t st = mx_svc_root(&root);
    if(st == MX_OK)
        st = mx_svc_register(root, SEAT_SERVICE, &svc);
    if(st != MX_OK) {
        fprintf(stderr, "seatd: can't register \"%s\" with init: %s\n", SEAT_SERVICE, strerror(-st));
        return 1;
    }
    static const uint32_t kinds[NDEVS] = { MX_INPUT_KEYBOARD, MX_INPUT_MOUSE };
    for(int d = 0; d < NDEVS; d++) {
        if((st = mx_input_connect(kinds[d], 0, &devs[d])) != MX_OK) {
            fprintf(stderr, "seatd: input device %d: %s\n", d, strerror(-st));
            devs[d] = MX_HANDLE_INVALID;
        }
    }

    while(1) {
        // Level-triggered: after a wake everything is looked at again
        mx_waitset_t ws;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, svc, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        for(int d = 0; d < NDEVS; d++)
            if(devs[d] != MX_HANDLE_INVALID)
                mx_waitset_add(&ws, devs[d], MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        for(int i = 0; i < MAX_CLIENTS; i++)
            if(clients[i].ch != MX_HANDLE_INVALID)
                mx_waitset_add(&ws, clients[i].ch, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        mx_wait_result_t res[1 + NDEVS + MAX_CLIENTS];
        uint32_t n = 0;
        unsigned long now = ticks();
        mx_waitset_wait(&ws, held_fb < 0 ? MX_TIME_INFINITE : MX_MSEC(held_until > now ? held_until - now : 0), res, 1 + NDEVS + MAX_CLIENTS, &n);
        if(mx_object_wait_one(svc, MX_SIGNAL_PEER_CLOSED, 0, NULL) == MX_OK &&
           mx_object_wait_one(svc, MX_SIGNAL_READABLE, 0, NULL) != MX_OK) {
            fprintf(stderr, "seatd: init closed the registry\n");
            return 1;
        }
        accept_clients(svc);
        for(int d = 0; d < NDEVS; d++)
            if(devs[d] != MX_HANDLE_INVALID)
                read_device(d);
        for(int i = 0; i < MAX_CLIENTS; i++)
            client_requests(i);
        show_something();
    }
    return 0;
}
