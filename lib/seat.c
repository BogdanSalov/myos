/*
 * Client side of seatd (include/lib/seat.h)
 */

#include <types.h>
#include <lib/string.h>
#include <lib/errno.h>
#include <lib/unistd.h>
#include <lib/fcntl.h>
#include <lib/poll.h>
#include <lib/sys/socket.h>
#include <lib/seat.h>

static int send_msg(seat_t *s, uint32_t type, int vt, int value) {
    seat_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.vt = vt;
    m.value = value;
    return send(s->sock, &m, sizeof(m), MSG_NOSIGNAL) == (long) sizeof(m) ? 0 : -1;
}

static void cloexec(int fd) {
    if(fd >= 0)
        fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static void replace(int *slot, int fd) {
    if(*slot >= 0)
        close(*slot);
    *slot = fd;
    cloexec(fd);
}

// Reads a whole message (and its descriptors); 1, 0 nothing yet, -1 closed
static int read_msg(seat_t *s, seat_msg_t *m, int *fds, int *nfds, int wait) {
    struct pollfd pf = {s->sock, POLLIN, 0};
    if(poll(&pf, 1, wait ? -1 : 0) <= 0)
        return 0;
    int got = 0, n = SCM_MAX_FD;
    *nfds = 0;
    while(got < (int) sizeof(*m)) {
        int k = SCM_MAX_FD;
        long r = recv_fds(s->sock, (char *) m + got, sizeof(*m) - got, got ? NULL : fds, got ? NULL : &k);
        if(r <= 0) {
            if(r < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            return -1;
        }
        if(got == 0)
            n = k;
        got += r;
    }
    *nfds = n;
    return 1;
}

static void open_direct(seat_t *s) {
    replace(&s->fb, open("/dev/fb", O_RDWR | O_CLOEXEC));
    replace(&s->kbd, open("/dev/input/keyboard", O_RDONLY | O_CLOEXEC));
    replace(&s->mouse, open("/dev/input/mouse", O_RDONLY | O_CLOEXEC));
}

int seat_open(seat_t *s, int vt, int count) {
    memset(s, 0, sizeof(*s));
    s->sock = s->fb = s->kbd = s->mouse = -1;
    s->first = vt;
    s->count = count > 0 ? count : 1;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, SEAT_SOCKET);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if(fd >= 0 && connect(fd, (struct sockaddr *) &a, sizeof(a)) == 0) {
        s->sock = fd;
        seat_msg_t m;
        int fds[SCM_MAX_FD], nfds;
        if(send_msg(s, SEAT_OPEN, vt, s->count) == 0 && read_msg(s, &m, fds, &nfds, 1) == 1 &&
           m.type == SEAT_OPENED && m.value > 0) {
            for(int i = 0; i < nfds; i++)
                close(fds[i]);
            s->first = m.vt;
            s->count = m.value;
            return 0;
        }
        close(fd);
        s->sock = -1;
        errno = EBUSY;
        return -1;
    }
    if(fd >= 0)
        close(fd);
    // No seatd: the devices directly, the first VT shown now
    open_direct(s);
    if(s->fb < 0)
        return -1;
    if(s->first <= 0)
        s->first = 1;
    s->pending = s->first;
    return 0;
}

int seat_fd(seat_t *s) {
    return s->sock;
}

int seat_dispatch(seat_t *s, seat_event_t *e) {
    if(s->sock < 0) {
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
        int fds[SCM_MAX_FD], nfds;
        int r = read_msg(s, &m, fds, &nfds, 0);
        if(r <= 0)
            return r;
        if(m.type == SEAT_ENABLE) {
            int k = 0;
            int *slots[3] = {&s->fb, &s->kbd, &s->mouse};
            for(int b = 0; b < 3; b++)
                if((m.value & (1 << b)) && k < nfds)
                    replace(slots[b], fds[k++]);
            while(k < nfds)
                close(fds[k++]);
            s->vt = m.vt;
            e->type = SEAT_EV_ENABLE;
            e->vt = m.vt;
            return 1;
        }
        for(int i = 0; i < nfds; i++)
            close(fds[i]);
        if(m.type == SEAT_DISABLE) {
            e->type = SEAT_EV_DISABLE;
            e->vt = s->vt;
            s->vt = 0;
            // Revoked already: of no use any more
            replace(&s->kbd, -1);
            replace(&s->mouse, -1);
            return 1;
        }
    }
}

void seat_ack_disable(seat_t *s) {
    if(s->sock >= 0)
        send_msg(s, SEAT_DISABLED, 0, 0);
}

int seat_switch(seat_t *s, int vt) {
    if(s->sock >= 0)
        return send_msg(s, SEAT_SWITCH, vt, 0);
    if(vt >= s->first && vt < s->first + s->count && vt != s->vt) {
        s->pending = vt;
        return 0;
    }
    errno = EINVAL;
    return -1;
}

void seat_close(seat_t *s) {
    if(s->sock >= 0)
        close(s->sock);
    replace(&s->fb, -1);
    replace(&s->kbd, -1);
    replace(&s->mouse, -1);
    s->sock = -1;
}
