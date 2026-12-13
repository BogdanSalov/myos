/*
 * compdemo: a tiny compositor and its clients, as separate processes
 *
 *   compdemo              the server with 3 clients, for 60 seconds
 *   compdemo <n> [<sec>]  n clients (1..6), for <sec> seconds
 *   compdemo client <i>   a client (started by the server)
 *
 * What it shows of the system:
 *  - the server gets the screen and the input channels from seatd as the
 *    desktop (VT 7, like the compositor: one of the two at a time; without
 *    seatd it takes them itself) and waits for them, its listening socket and
 *    its clients in one libsys wait set
 *  - clients connect to a local socket (/tmp/compdemo.sock); each puts its
 *    window in a memfd (memfd_create + ftruncate + mmap MAP_SHARED) and sends
 *    the descriptor to the server with the first message (send_fds). The
 *    server maps the same pages: the pixels are never copied between them
 *  - a client says "damage" after drawing a frame and waits for the server's
 *    "frame" before the next one, so a slow server is never flooded
 *
 * The mouse drags windows by their title bar, a click inside a window raises it
 * and pauses or resumes its animation (the client gets the click). Esc or q
 * ends everything: the clients see their socket close and exit.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <math.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <fb.h>
#include <input.h>
#include <seat.h>
#include <libsys.h>

#define SOCK_PATH   "/tmp/compdemo.sock"
#define MAX_CLIENTS 6
#define TITLE_H     22
#define BORDER      2

// Messages: the same small struct both ways
enum {
    MSG_CREATE = 1,     // client: a window of w x h pixels (XRGB8888) in the attached memfd, x: its number
    MSG_DAMAGE,         // client: a new frame is in the buffer
    MSG_FRAME,          // server: the frame is on the screen, draw the next one
    MSG_CLICK,          // server: a click at x, y inside the window (arg: button)
};

typedef struct {
    uint32_t type;
    int32_t w, h, x, y;
    uint32_t arg;
} msg_t;

static long read_full(int fd, void *buf, long n) {
    long done = 0;
    while(done < n) {
        long r = read(fd, (char *) buf + done, n - done);
        if(r <= 0)
            return r;
        done += r;
    }
    return done;
}

/* ------------------------------------------------------------------------- */
/* Client                                                                    */
/* ------------------------------------------------------------------------- */

static const uint32_t client_colors[MAX_CLIENTS] = {
    0xE05050, 0x50C060, 0x5080E0, 0xE0B040, 0xB060D0, 0x40C0C0,
};

static void client_draw(uint32_t *px, int w, int h, int idx, int t) {
    uint32_t base = client_colors[idx % MAX_CLIENTS];
    int br = (base >> 16) & 0xFF, bg = (base >> 8) & 0xFF, bb = base & 0xFF;
    for(int y = 0; y < h; y++) {
        uint32_t *line = px + y * w;
        for(int x = 0; x < w; x++) {
            // Moving diagonal stripes in the client's color, plus a soft vertical shade
            int s = ((x + y + t * 3) / 12) & 1;
            int k = s ? 255 : 150;
            int shade = 160 + 95 * y / h;
            int r = br * k / 255 * shade / 255;
            int g = bg * k / 255 * shade / 255;
            int b = bb * k / 255 * shade / 255;
            line[x] = (uint32_t) (r << 16 | g << 8 | b);
        }
    }
    // A white ball that bounces inside (shows the frames are live)
    int period = 2 * (w - 30);
    int bx = 15 + abs(((t * 4) % period) - (w - 30));
    int by = h / 2 + (int) ((h / 2 - 20) * sin(t * 0.07));
    for(int y = -10; y <= 10; y++)
        for(int x = -10; x <= 10; x++)
            if(x * x + y * y <= 100 && by + y >= 0 && by + y < h && bx + x >= 0 && bx + x < w)
                px[(by + y) * w + bx + x] = 0xFFFFFF;
    // The client number as dots in the corner
    for(int i = 0; i <= idx; i++)
        for(int y = 0; y < 6; y++)
            for(int x = 0; x < 6; x++)
                px[(8 + y) * w + 8 + i * 10 + x] = 0x000000;
}

static int client_main(int idx) {
    int w = 360 + 40 * (idx % 3), h = 240 + 30 * (idx % 2);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, SOCK_PATH);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if(s < 0 || connect(s, (struct sockaddr *) &addr, sizeof(addr)) < 0)
        return 1;
    // The window buffer: memory that only has a descriptor
    int mfd = memfd_create("compdemo-window", MFD_CLOEXEC);
    if(mfd < 0 || ftruncate(mfd, (long) w * h * 4) < 0)
        return 2;
    uint32_t *px = mmap(NULL, (size_t) w * h * 4, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    if(px == MAP_FAILED)
        return 3;
    int t = idx * 40, paused = 0;
    client_draw(px, w, h, idx, t);
    msg_t m = { MSG_CREATE, w, h, idx, 0, 0 };
    if(send_fds(s, &m, sizeof(m), &mfd, 1) != sizeof(m))
        return 4;
    close(mfd);     // the server has its own reference now (and the mapping keeps ours)
    int can_draw = 0;
    while(1) {
        struct pollfd p = { s, POLLIN, 0 };
        int r = poll(&p, 1, 30);
        if(r < 0)
            return 5;
        if(r == 1) {
            if(read_full(s, &m, sizeof(m)) != sizeof(m))
                break;      // the server is gone
            if(m.type == MSG_FRAME)
                can_draw = 1;
            else if(m.type == MSG_CLICK)
                paused = !paused;
        }
        if(can_draw && !paused) {
            client_draw(px, w, h, idx, ++t);
            msg_t d = { MSG_DAMAGE, 0, 0, 0, 0, 0 };
            if(write(s, &d, sizeof(d)) != sizeof(d))
                break;
            can_draw = 0;
        }
    }
    munmap(px, (size_t) w * h * 4);
    close(s);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Server                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct {
    int fd;                 // socket of the client (-1: free slot)
    mx_handle_t hd;         // fd as a handle, to wait on
    int pid;
    uint32_t *px;           // its window buffer (NULL until MSG_CREATE)
    int w, h, x, y;
    int idx;
    int damaged;            // a new frame to show
    int waiting;            // it waits for MSG_FRAME
} window_t;

static fb_info_t fb;
static uint8_t *screen, *back, *wallpaper;
static window_t win[MAX_CLIENTS];
static int order[MAX_CLIENTS], nwin = 0;   // stacking order, bottom first
static int fast32;                         // the screen is XRGB8888: rows are copied
static int nclients;

static uint32_t pack(uint32_t rgb) {
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return ((r >> (8 - fb.red_size)) << fb.red_pos) |
           ((g >> (8 - fb.green_size)) << fb.green_pos) |
           ((b >> (8 - fb.blue_size)) << fb.blue_pos);
}

static void put(uint8_t *p, uint32_t v) {
    switch(fb.bytes_per_pixel) {
        case 4: *(uint32_t *) p = v; break;
        case 3: p[0] = v; p[1] = v >> 8; p[2] = v >> 16; break;
        default: *(uint16_t *) p = (uint16_t) v; break;
    }
}

static void rect(int x, int y, int w, int h, uint32_t rgb) {
    if(x < 0) { w += x; x = 0; }
    if(y < 0) { h += y; y = 0; }
    if(x + w > (int) fb.width) w = fb.width - x;
    if(y + h > (int) fb.height) h = fb.height - y;
    if(w <= 0 || h <= 0)
        return;
    uint32_t v = pack(rgb);
    for(int j = 0; j < h; j++) {
        uint8_t *line = back + (uint64_t) (y + j) * fb.pitch + (uint64_t) x * fb.bytes_per_pixel;
        for(int i = 0; i < w; i++)
            put(line + i * fb.bytes_per_pixel, v);
    }
}

// Copies a client buffer (XRGB8888) to the back buffer at x, y (clipped)
static void blit(uint32_t *src, int sw, int sh, int x, int y) {
    int x0 = x < 0 ? -x : 0, y0 = y < 0 ? -y : 0;
    int x1 = sw, y1 = sh;
    if(x + x1 > (int) fb.width) x1 = fb.width - x;
    if(y + y1 > (int) fb.height) y1 = fb.height - y;
    if(x0 >= x1 || y0 >= y1)
        return;
    for(int j = y0; j < y1; j++) {
        uint8_t *dst = back + (uint64_t) (y + j) * fb.pitch + (uint64_t) (x + x0) * fb.bytes_per_pixel;
        uint32_t *s = src + j * sw + x0;
        if(fast32) {
            memcpy(dst, s, (x1 - x0) * 4);
        } else {
            for(int i = 0; i < x1 - x0; i++)
                put(dst + i * fb.bytes_per_pixel, pack(s[i]));
        }
    }
}

static void make_wallpaper() {
    uint8_t *save = back;
    back = wallpaper;
    for(uint32_t y = 0; y < fb.height; y++) {
        uint32_t g = 40 + y * 60 / fb.height;
        uint32_t v = pack((g / 3) << 16 | g << 8 | (g + 30));
        uint8_t *line = back + (uint64_t) y * fb.pitch;
        for(uint32_t x = 0; x < fb.width; x++)
            put(line + x * fb.bytes_per_pixel, v);
    }
    back = save;
}

static void compose(int cx, int cy) {
    memcpy(back, wallpaper, (uint64_t) fb.pitch * fb.height);
    for(int k = 0; k < nwin; k++) {
        window_t *w = &win[order[k]];
        if(w->px == NULL)
            continue;
        int top = k == nwin - 1;
        uint32_t color = client_colors[w->idx % MAX_CLIENTS];
        // Shadow, frame, title bar (brighter for the top window), then the pixels
        rect(w->x - BORDER + 6, w->y - TITLE_H - BORDER + 6, w->w + 2 * BORDER, w->h + TITLE_H + 2 * BORDER,
             0x101418);
        rect(w->x - BORDER, w->y - TITLE_H - BORDER, w->w + 2 * BORDER, w->h + TITLE_H + 2 * BORDER,
             top ? 0xF0F0F0 : 0x808080);
        rect(w->x, w->y - TITLE_H, w->w, TITLE_H, top ? color : 0x505050);
        blit(w->px, w->w, w->h, w->x, w->y);
    }
    // The cursor: an arrow-ish cross with an outline
    rect(cx - 1, cy - 1, 4, 18, 0x000000);
    rect(cx - 1, cy - 1, 14, 4, 0x000000);
    rect(cx, cy, 2, 16, 0xFFFFFF);
    rect(cx, cy, 12, 2, 0xFFFFFF);
    memcpy(screen, back, (uint64_t) fb.pitch * fb.height);
}

static int window_at(int x, int y, int *title) {
    for(int k = nwin - 1; k >= 0; k--) {
        window_t *w = &win[order[k]];
        if(w->px == NULL)
            continue;
        if(x >= w->x - BORDER && x < w->x + w->w + BORDER && y >= w->y - TITLE_H - BORDER &&
           y < w->y + w->h + BORDER) {
            *title = y < w->y;
            return order[k];
        }
    }
    return -1;
}

static void raise_window(int i) {
    int k = 0;
    while(k < nwin && order[k] != i)
        k++;
    for(; k < nwin - 1; k++)
        order[k] = order[k + 1];
    order[nwin - 1] = i;
}

static void drop_window(int i) {
    window_t *w = &win[i];
    if(w->px)
        munmap(w->px, (size_t) w->w * w->h * 4);
    if(w->fd >= 0)
        close(w->fd);
    mx_handle_close(w->hd);
    int k = 0;
    while(k < nwin && order[k] != i)
        k++;
    if(k < nwin) {
        for(; k < nwin - 1; k++)
            order[k] = order[k + 1];
        nwin--;
    }
    memset(w, 0, sizeof(*w));
    w->fd = -1;
}

static void send_msg(window_t *w, uint32_t type, int x, int y, uint32_t arg) {
    msg_t m = { type, 0, 0, x, y, arg };
    if(send(w->fd, &m, sizeof(m), MSG_NOSIGNAL) != sizeof(m))
        w->damaged = 0;     // gone: its socket reports the end next
}

/**
 * A message from client i: 0, or -1 if the client is gone
 */
static int client_message(int i) {
    window_t *w = &win[i];
    msg_t m;
    int fds[2], nfds = 2;
    long n = recv_fds(w->fd, &m, sizeof(m), fds, &nfds);
    if(n <= 0)
        return -1;
    if(n < (long) sizeof(m) && read_full(w->fd, (char *) &m + n, sizeof(m) - n) <= 0)
        return -1;
    if(m.type == MSG_CREATE && w->px == NULL && nfds == 1 && m.w > 0 && m.h > 0 && m.w <= 1024 && m.h <= 768) {
        w->px = mmap(NULL, (size_t) m.w * m.h * 4, PROT_READ, MAP_SHARED, fds[0], 0);
        close(fds[0]);
        if(w->px == MAP_FAILED) {
            w->px = NULL;
            return -1;
        }
        w->w = m.w;
        w->h = m.h;
        w->idx = m.x >= 0 ? m.x % MAX_CLIENTS : 0;
        // Spread over the screen, the first top left, the last bottom right
        int span = nclients > 1 ? nclients - 1 : 1;
        w->x = 40 + (int) (fb.width - m.w - 80) * w->idx / span;
        w->y = TITLE_H + 40 + (int) (fb.height - m.h - TITLE_H - 80) * w->idx / span;
        w->damaged = 1;
        order[nwin++] = i;
        return 0;
    }
    for(int k = 0; k < nfds; k++)
        close(fds[k]);
    if(m.type == MSG_DAMAGE) {
        w->damaged = 1;
        w->waiting = 1;
    }
    return 0;
}

static seat_t seat;

// The screen from seatd (VT 7) or, without seatd, directly: 0, -1
static int take_screen() {
    if(seat_open(&seat, SEAT_DESKTOP_VT, 1) < 0) {
        printf("compdemo: no seat (the compositor runs?): %s\n", strerror(errno));
        return -1;
    }
    seat_event_t se;
    while(1) {
        int r = seat_dispatch(&seat, &se);
        if(r < 0)
            return -1;
        if(r == 1 && se.type == SEAT_EV_ENABLE)
            return 0;
        if(r == 1 && se.type == SEAT_EV_DISABLE)
            seat_ack_disable(&seat);
        if(r == 0 && seat_poll(&seat, -1) < 0)
            return -1;
    }
}

enum { W_LISTEN = -1, W_KBD = -2, W_MOUSE = -3, W_SEAT = -4 };

static int server_main(char *self, int seconds) {
    if(take_screen() < 0)
        return 1;
    if(ioctl(seat.fb, FBIOGET_INFO, &fb) < 0) {
        printf("compdemo: FBIOGET_INFO: %s\n", strerror(errno));
        return 1;
    }
    fast32 = fb.bytes_per_pixel == 4 && fb.red_pos == 16 && fb.green_pos == 8 && fb.blue_pos == 0 &&
             fb.red_size == 8 && fb.green_size == 8 && fb.blue_size == 8;
    screen = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_SHARED, seat.fb, 0);
    back = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    wallpaper = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if(screen == MAP_FAILED || back == MAP_FAILED || wallpaper == MAP_FAILED) {
        printf("compdemo: mmap: %s\n", strerror(errno));
        return 1;
    }
    make_wallpaper();

    // The socket clients connect to (a leftover name of a crashed server is
    // not a problem: names live in the kernel and go with their socket)
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, SOCK_PATH);
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    mx_handle_t ls_h = MX_HANDLE_INVALID;
    if(ls < 0 || bind(ls, (struct sockaddr *) &addr, sizeof(addr)) < 0 || listen(ls, MAX_CLIENTS) < 0 ||
       mx_handle_from_fd(ls, MX_RIGHT_WAIT, &ls_h) != MX_OK) {
        printf("compdemo: %s: %s\n", SOCK_PATH, strerror(errno));
        return 1;
    }
    // The mouse's INFO (with the first events) puts the pointer where the kernel's is
    int cx = fb.width / 2, cy = fb.height / 2;

    for(int i = 0; i < MAX_CLIENTS; i++) {
        win[i].fd = -1;
        win[i].hd = MX_HANDLE_INVALID;
    }
    int pids[MAX_CLIENTS], npids = 0;
    for(int i = 0; i < nclients; i++) {
        int pid = fork();
        if(pid == 0) {
            char num[12];
            itoa(i, num, 10);
            char *a[] = {self, "client", num, NULL};
            execve(self, a, environ);
            exit(99);
        }
        if(pid > 0)
            pids[npids++] = pid;
    }

    unsigned long end = ticks() + seconds * 1000UL, last = 0;
    int quit = 0, drag = -1, dragx = 0, dragy = 0, frames = 0, dirty = 1, enabled = 1;
    static input_msg_t m;
    while(!quit && ticks() < end) {
        // seatd: shown again (new input channels) or left (stop drawing)
        seat_event_t se;
        int sr;
        while((sr = seat_dispatch(&seat, &se)) == 1) {
            if(se.type == SEAT_EV_ENABLE) {
                enabled = 1;
                dirty = 1;
            } else {
                enabled = 0;
                drag = -1;
                seat_ack_disable(&seat);
            }
        }
        if(sr < 0)
            break;
        mx_waitset_t ws;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, ls_h, MX_SIGNAL_READABLE, (uint64_t) (int64_t) W_LISTEN);
        if(enabled && seat.kbd != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat.kbd, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) (int64_t) W_KBD);
        if(enabled && seat.mouse != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat.mouse, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,
                           (uint64_t) (int64_t) W_MOUSE);
        if(seat_handle(&seat) != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat_handle(&seat), MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,
                           (uint64_t) (int64_t) W_SEAT);
        for(int i = 0; i < MAX_CLIENTS; i++)
            if(win[i].fd >= 0)
                mx_waitset_add(&ws, win[i].hd, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) i);
        // A new frame at most every 16 ms
        unsigned long now = ticks();
        int timeout = (dirty && enabled) ? (now - last >= 16 ? 0 : (int) (16 - (now - last))) : 500;
        if(seat.pending)
            timeout = 0;
        mx_wait_result_t res[4 + MAX_CLIENTS];
        uint32_t nres = 0;
        mx_status_t st = mx_waitset_wait(&ws, MX_MSEC(timeout), res, 4 + MAX_CLIENTS, &nres);
        if(st != MX_OK && st != MX_ERR_TIMED_OUT && st != MX_ERR_INTERRUPTED)
            break;
        for(uint32_t k = 0; k < nres; k++) {
            int who = (int) (int64_t) res[k].cookie;
            if(who == W_SEAT) {
                continue;       // read at the top of the loop
            } else if(who == W_LISTEN) {
                int c;
                while((c = accept(ls, NULL, NULL)) >= 0) {
                    int slot = -1;
                    for(int i = 0; i < MAX_CLIENTS && slot < 0; i++)
                        if(win[i].fd < 0)
                            slot = i;
                    mx_handle_t h = MX_HANDLE_INVALID;
                    if(slot < 0 || mx_handle_from_fd(c, MX_RIGHT_WAIT, &h) != MX_OK) {
                        close(c);
                        continue;
                    }
                    fcntl(c, F_SETFD, FD_CLOEXEC);
                    win[slot].fd = c;
                    win[slot].hd = h;
                }
            } else if(who == W_KBD) {
                int r;
                while(seat.kbd != MX_HANDLE_INVALID && (r = input_read(seat.kbd, &m)) != 0) {
                    if(r < 0) {
                        seat_input_gone(&seat.kbd);
                        break;
                    }
                    for(uint32_t i = 0; i < m.count; i++)
                        if(m.ev[i].type == EV_KEY && m.ev[i].value == 1 &&
                           (m.ev[i].code == KC_ESC || m.ev[i].code == KC_Q))
                            quit = 1;
                }
            } else if(who == W_MOUSE) {
                int r;
                while(seat.mouse != MX_HANDLE_INVALID && (r = input_read(seat.mouse, &m)) != 0) {
                    if(r < 0) {
                        seat_input_gone(&seat.mouse);
                        break;
                    }
                    if(m.type == INPUT_MSG_INFO && m.info.type == INPUT_TYPE_MOUSE) {
                        cx = m.info.x;
                        cy = m.info.y;
                    }
                    for(uint32_t i = 0; i < m.count; i++) {
                        input_event_t *e = &m.ev[i];
                        if(e->type == EV_REL && (e->code == REL_X || e->code == REL_Y)) {
                            if(e->code == REL_X)
                                cx += e->value;
                            else
                                cy += e->value;
                        } else if(e->type == EV_KEY && e->code == BTN_LEFT) {
                            if(e->value == 1) {
                                int title;
                                int i = window_at(cx, cy, &title);
                                if(i >= 0) {
                                    raise_window(i);
                                    if(title) {
                                        drag = i;
                                        dragx = cx - win[i].x;
                                        dragy = cy - win[i].y;
                                    } else {
                                        send_msg(&win[i], MSG_CLICK, cx - win[i].x, cy - win[i].y, 1);
                                    }
                                    dirty = 1;
                                }
                            } else if(e->value == 0) {
                                drag = -1;
                            }
                        }
                        if(cx < 0) cx = 0;
                        if(cy < 0) cy = 0;
                        if(cx >= (int) fb.width) cx = fb.width - 1;
                        if(cy >= (int) fb.height) cy = fb.height - 1;
                        if(drag >= 0) {
                            win[drag].x = cx - dragx;
                            win[drag].y = cy - dragy;
                        }
                        dirty = 1;
                    }
                }
            } else if(win[who].fd >= 0) {
                if(client_message(who) < 0) {
                    if(drag == who)
                        drag = -1;
                    drop_window(who);
                }
                dirty = 1;
            }
        }
        now = ticks();
        if(dirty && enabled && now - last >= 16) {
            compose(cx, cy);
            frames++;
            last = now;
            dirty = 0;
            // Clients whose frame is now on the screen may draw the next one
            for(int i = 0; i < MAX_CLIENTS; i++) {
                if(win[i].fd >= 0 && win[i].px && (win[i].damaged || win[i].waiting)) {
                    win[i].damaged = 0;
                    win[i].waiting = 0;
                    send_msg(&win[i], MSG_FRAME, 0, 0, 0);
                }
            }
        }
    }

    // The clients see their sockets close and end
    for(int i = 0; i < MAX_CLIENTS; i++)
        if(win[i].fd >= 0)
            drop_window(i);
    mx_handle_close(ls_h);
    close(ls);
    for(int i = 0; i < npids; i++) {
        int status;
        waitpid(pids[i], &status, 0);
    }
    munmap(back, fb.size);
    munmap(wallpaper, fb.size);
    munmap(screen, fb.size);
    seat_close(&seat);
    printf("compdemo: %d frames, %d clients\n", frames, npids);
    return 0;
}

int main(int argc, char **argv) {
    if(argc > 2 && strcmp(argv[1], "client") == 0)
        return client_main(atoi(argv[2]));
    int n = argc > 1 ? atoi(argv[1]) : 3;
    int seconds = argc > 2 ? atoi(argv[2]) : 60;
    if(n < 1 || n > MAX_CLIENTS)
        n = 3;
    if(seconds <= 0)
        seconds = 60;
    nclients = n;
    return server_main(argv[0], seconds);
}
