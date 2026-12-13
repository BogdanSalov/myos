/*
 * Client side of seatd (include/lib/seat.h): a channel from init's registry,
 * the devices as handles (libsys)
 */

#include <types.h>
#include <lib/string.h>
#include <lib/errno.h>
#include <lib/unistd.h>
#include <lib/fcntl.h>
#include <lib/seat.h>
#include <libsys.h>

#define CONNECT_TRIES   40      // seatd may not have registered yet (both start at boot)
#define CONNECT_PAUSE   50      // ms between the tries

static int fail(mx_status_t st) {
    errno = -st;
    return -1;
}

static int send_msg(seat_t *s, uint32_t type, int vt, int value) {
    seat_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.vt = vt;
    m.value = value;
    mx_status_t st = mx_channel_write(s->ch, &m, sizeof(m), NULL, 0);
    return st == MX_OK ? 0 : fail(st);
}

static void set_fd(int *slot, int fd) {
    if(*slot >= 0)
        close(*slot);
    *slot = fd;
}

static void set_handle(mx_handle_t *slot, mx_handle_t h) {
    mx_handle_close(*slot);
    *slot = h;
}

static void close_handles(mx_handle_t *hv, uint32_t n) {
    for(uint32_t i = 0; i < n; i++)
        mx_handle_close(hv[i]);
}

// A device from seatd: a descriptor for it; the handle is kept in *keep (input) or closed
static void take_device(mx_handle_t h, int *fd, mx_handle_t *keep) {
    int nfd = -1;
    if(mx_handle_to_fd(h, MX_FD_CLOEXEC, &nfd) != MX_OK)
        nfd = -1;
    set_fd(fd, nfd);
    if(keep)
        set_handle(keep, nfd >= 0 ? h : MX_HANDLE_INVALID);
    if(!keep || nfd < 0)
        mx_handle_close(h);
}

// An input device opened here (no seatd): a handle to wait on too
static void open_input(const char *path, int *fd, mx_handle_t *h) {
    set_fd(fd, open((char *) path, O_RDONLY | O_CLOEXEC));
    mx_handle_t nh = MX_HANDLE_INVALID;
    if(*fd >= 0 && mx_handle_from_fd(*fd, MX_RIGHT_READ | MX_RIGHT_WAIT, &nh) != MX_OK)
        nh = MX_HANDLE_INVALID;
    set_handle(h, nh);
}

static void open_direct(seat_t *s) {
    set_fd(&s->fb, open("/dev/fb", O_RDWR | O_CLOEXEC));
    open_input("/dev/input/keyboard", &s->kbd, &s->kbd_h);
    open_input("/dev/input/mouse", &s->mouse, &s->mouse_h);
}

// The channel to seatd, MX_HANDLE_INVALID if there is no registry or no seatd
static mx_handle_t connect_seatd() {
    mx_handle_t root, ch = MX_HANDLE_INVALID;
    if(mx_svc_root(&root) != MX_OK)
        return MX_HANDLE_INVALID;
    for(int i = 0; i < CONNECT_TRIES; i++) {
        if(mx_svc_connect(root, SEAT_SERVICE, &ch) != MX_ERR_NOT_FOUND)
            break;
        mx_nanosleep(MX_MSEC(CONNECT_PAUSE));
    }
    return ch;
}

int seat_open(seat_t *s, int vt, int count) {
    memset(s, 0, sizeof(*s));
    s->fb = s->kbd = s->mouse = -1;
    s->ch = s->kbd_h = s->mouse_h = MX_HANDLE_INVALID;
    s->first = vt;
    s->count = count > 0 ? count : 1;
    mx_handle_t ch = connect_seatd();
    if(ch != MX_HANDLE_INVALID) {
        seat_msg_t req, rep;
        memset(&req, 0, sizeof(req));
        req.type = SEAT_OPEN;
        req.vt = vt;
        req.value = s->count;
        mx_handle_t hv[4];
        uint32_t nb = 0, nh = 0;
        mx_channel_call_args_t a = { &req, NULL, sizeof(req), 0, &rep, hv, sizeof(rep), 4 };
        mx_status_t st = mx_channel_call(ch, &a, MX_TIME_INFINITE, &nb, &nh);
        if(st == MX_OK)
            close_handles(hv, nh);
        if(st == MX_OK && nb == sizeof(rep) && rep.type == SEAT_OPENED && rep.value > 0) {
            s->ch = ch;
            s->first = rep.vt;
            s->count = rep.value;
            return 0;
        }
        mx_handle_close(ch);
        errno = EBUSY;
        return -1;
    }
    // No seatd: the devices directly, the first VT shown now
    open_direct(s);
    if(s->fb < 0)
        return -1;
    if(s->first <= 0)
        s->first = 1;
    s->pending = s->first;
    return 0;
}

mx_handle_t seat_handle(seat_t *s) {
    return s->ch;
}

int seat_poll(seat_t *s, int ms) {
    if(s->ch == MX_HANDLE_INVALID)
        return s->pending ? 1 : 0;
    mx_signals_t got = 0;
    mx_status_t st = mx_object_wait_one(s->ch, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,
                                        ms < 0 ? MX_TIME_INFINITE : MX_MSEC(ms), &got);
    if(got & MX_SIGNAL_READABLE)
        return 1;
    if((got & MX_SIGNAL_PEER_CLOSED) || (st != MX_OK && st != MX_ERR_TIMED_OUT && st != MX_ERR_INTERRUPTED))
        return -1;
    return 0;
}

int seat_dispatch(seat_t *s, seat_event_t *e) {
    if(s->ch == MX_HANDLE_INVALID) {
        if(!s->pending)
            return 0;
        s->vt = s->pending;
        s->pending = 0;
        e->type = SEAT_EV_ENABLE;
        e->vt = s->vt;
        return 1;
    }
    while(1) {
        seat_msg_t m;
        mx_handle_t hv[4];
        uint32_t nb = 0, nh = 0;
        mx_status_t st = mx_channel_read(s->ch, &m, sizeof(m), hv, 4, &nb, &nh);
        if(st == MX_ERR_SHOULD_WAIT)
            return 0;
        if(st != MX_OK)
            return -1;      // gone (or a message that isn't ours: it would stay)
        if(nb != sizeof(m)) {
            close_handles(hv, nh);
            continue;
        }
        if(m.type == SEAT_ENABLE) {
            uint32_t k = 0;
            if((m.value & SEAT_DEV_FB) && k < nh)
                take_device(hv[k++], &s->fb, NULL);
            if((m.value & SEAT_DEV_KBD) && k < nh)
                take_device(hv[k++], &s->kbd, &s->kbd_h);
            if((m.value & SEAT_DEV_MOUSE) && k < nh)
                take_device(hv[k++], &s->mouse, &s->mouse_h);
            close_handles(hv + k, nh - k);
            s->vt = m.vt;
            e->type = SEAT_EV_ENABLE;
            e->vt = m.vt;
            return 1;
        }
        close_handles(hv, nh);
        if(m.type == SEAT_DISABLE) {
            e->type = SEAT_EV_DISABLE;
            e->vt = s->vt;
            s->vt = 0;
            // Revoked already: of no use any more
            set_fd(&s->kbd, -1);
            set_fd(&s->mouse, -1);
            set_handle(&s->kbd_h, MX_HANDLE_INVALID);
            set_handle(&s->mouse_h, MX_HANDLE_INVALID);
            return 1;
        }
    }
}

void seat_ack_disable(seat_t *s) {
    if(s->ch != MX_HANDLE_INVALID)
        send_msg(s, SEAT_DISABLED, 0, 0);
}

int seat_switch(seat_t *s, int vt) {
    if(s->ch != MX_HANDLE_INVALID)
        return send_msg(s, SEAT_SWITCH, vt, 0);
    if(vt >= s->first && vt < s->first + s->count && vt != s->vt) {
        s->pending = vt;
        return 0;
    }
    errno = EINVAL;
    return -1;
}

void seat_close(seat_t *s) {
    set_handle(&s->ch, MX_HANDLE_INVALID);
    set_fd(&s->fb, -1);
    set_fd(&s->kbd, -1);
    set_fd(&s->mouse, -1);
    set_handle(&s->kbd_h, MX_HANDLE_INVALID);
    set_handle(&s->mouse_h, MX_HANDLE_INVALID);
}
