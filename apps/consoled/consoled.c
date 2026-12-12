/*
 * consoled: the text consoles on the screen, VT 1..6 (Alt+F1..F6). Started by init.
 *
 * Each console is a pty with a shell on its slave side (a new session, the pty
 * its controlling terminal), started when the console is first shown and again
 * when it ends. What the programs write goes through lib/vtscreen.c (VT100,
 * UTF-8, scrollback) and is drawn with the 8x8 font (ASCII only for now: other
 * characters show as '?'). Keys come from /dev/input/keyboard through the keymap
 * (lib/keymap.c) and go to the master side, so the kernel's line discipline
 * (fs/tty.c) does the echo, line editing and Ctrl+C.
 *
 * The screen and the input devices come from seatd (include/lib/seat.h); without
 * seatd consoled opens them itself. /dev/console (what the kernel's programs
 * write there) is redirected to console 1 (TIOCCONS).
 *
 *   Alt+F1..F6           another console (Ctrl+Alt+Fn too, F7: the compositor)
 *   Shift+PageUp/Down    scroll back, the wheel too
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <sys/mman.h>
#include <input.h>
#include <fb.h>
#include <font8x8.h>
#include <vtscreen.h>
#include <keymap.h>
#include <seat.h>

#define NCONS       6
#define HISTORY     1000        // lines of scrollback per console
#define RESTART_MS  1000        // a shell that ended is started again after this

typedef struct console {
    vtscreen_t vt;
    int master;                 // -1: no shell
    int pid;
    int started;                // shown once: has a shell
    unsigned long restart_at;   // ticks() when to start the shell again (0: now)
} console_t;

static const uint32_t palette_rgb[16] = {
    0x000000, 0xCC4444, 0x44AA44, 0xCCAA33, 0x4477CC, 0xAA55AA, 0x33AAAA, 0xC0C0C0,
    0x606870, 0xFF6666, 0x66DD66, 0xFFDD55, 0x77AAFF, 0xDD88DD, 0x66DDDD, 0xFFFFFF,
};

static console_t cons[NCONS];
static seat_t seat;
static fb_info_t fb;
static uint8_t *screen;         // the framebuffer, mapped once
static uint32_t palette[16];    // in the pixel format of the screen
static int scale = 1, cw, ch, cols, rows;
static int active = 0;          // the console shown
static int enabled = 0;         // we have the screen
static keymap_t km;
static int ready = 0;           // the screens exist (after the first enable)

/* ------------------------------------------------------------------------- */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------- */

static uint32_t pack(uint32_t rgb) {
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return ((r >> (8 - fb.red_size)) << fb.red_pos) |
           ((g >> (8 - fb.green_size)) << fb.green_pos) |
           ((b >> (8 - fb.blue_size)) << fb.blue_pos);
}

static void put_pixel(uint8_t *p, uint32_t v) {
    switch(fb.bytes_per_pixel) {
        case 4: *(uint32_t *) p = v; break;
        case 3: p[0] = v; p[1] = v >> 8; p[2] = v >> 16; break;
        default: *(uint16_t *) p = (uint16_t) v; break;
    }
}

static void fill(int x, int y, int w, int h, uint32_t v) {
    for(int j = 0; j < h; j++) {
        uint8_t *line = screen + (uint64_t) (y + j) * fb.pitch + (uint64_t) x * fb.bytes_per_pixel;
        for(int i = 0; i < w; i++)
            put_pixel(line + i * fb.bytes_per_pixel, v);
    }
}

static void draw_cell(int x, int y, vt_cell_t c, int cursor) {
    uint32_t fg = palette[c.fg & 15], bg = palette[c.bg & 15];
    if(c.attr & VT_REVERSE) {
        uint32_t t = fg; fg = bg; bg = t;
    }
    if(cursor) {
        uint32_t t = fg; fg = bg; bg = t;
    }
    // The font has ASCII only for now
    const unsigned char *g = font8x8[c.ch < 128 ? c.ch : '?'];
    int px = x * cw, py = y * ch;
    for(int r = 0; r < ch; r++) {
        uint8_t *line = screen + (uint64_t) (py + r) * fb.pitch + (uint64_t) px * fb.bytes_per_pixel;
        int gy = r - scale;     // a line of space above and below the glyph
        unsigned char bits = (gy >= 0 && gy < 8 * scale) ? g[gy / scale] : 0;
        if((c.attr & VT_UNDERLINE) && r >= ch - scale)
            bits = 0xFF;
        for(int k = 0; k < cw; k++)
            put_pixel(line + k * fb.bytes_per_pixel, (bits & (0x80 >> (k / scale))) ? fg : bg);
    }
}

static void render() {
    if(!enabled || !ready)
        return;
    vtscreen_t *vt = &cons[active].vt;
    for(int y = 0; y < rows; y++) {
        if(!vt_row_dirty(vt, y))
            continue;
        for(int x = 0; x < cols; x++)
            draw_cell(x, y, vt_cell(vt, x, y), vt_is_cursor(vt, x, y));
    }
}

// The whole screen again: the margins too
static void redraw_all() {
    if(!enabled || !ready)
        return;
    fill(0, 0, fb.width, fb.height, palette[VT_DEF_BG]);
    vt_mark_all(&cons[active].vt);
    render();
}

/* ------------------------------------------------------------------------- */
/* Shells                                                                    */
/* ------------------------------------------------------------------------- */

static void reply(void *ctx, const char *s, int n) {
    console_t *c = ctx;
    if(c->master >= 0)
        write(c->master, (char *) s, n);
}

static void start_shell(int i) {
    console_t *c = &cons[i];
    char name[32];
    struct winsize ws = {rows, cols, cols * cw, rows * ch};
    int slave;
    if(openpty(&c->master, &slave, name, NULL, &ws) < 0) {
        c->master = -1;
        c->restart_at = ticks() + RESTART_MS;
        return;
    }
    fcntl(c->master, F_SETFD, FD_CLOEXEC);
    fcntl(c->master, F_SETFL, O_NONBLOCK);
    // What the kernel's programs write to /dev/console shows on console 1
    if(i == 0)
        ioctl(slave, TIOCCONS, 0);
    int pid = fork();
    if(pid == 0) {
        close(slave);
        setsid();
        int s = open(name, O_RDWR);      // a session leader: it becomes our terminal
        if(s < 0)
            exit(126);
        ioctl(s, TIOCSCTTY, 0);
        for(int k = 0; k < 3; k++)
            dup2(s, k);
        for(int k = 3; k < 64; k++)
            close(k);
        setenv("TERM", "ansi", 1);
        signal(SIGINT, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        char *argv[] = {"sh", NULL};
        execvp(argv[0], argv);
        printf("consoled: sh: %s\n", strerror(errno));
        exit(127);
    }
    // Only now: until the child has the slave, a master read would see a hangup
    close(slave);
    if(pid < 0) {
        close(c->master);
        c->master = -1;
        c->restart_at = ticks() + RESTART_MS;
        return;
    }
    c->pid = pid;
    c->started = 1;
    c->restart_at = 0;
}

// The shell of console i and everything on its terminal ended
static void shell_ended(int i) {
    console_t *c = &cons[i];
    close(c->master);          // hangs the terminal up: SIGHUP to what is left
    c->master = -1;
    c->pid = 0;
    vt_feed(&c->vt, "\r\n[the shell ended]\r\n", 21);
    c->restart_at = ticks() + RESTART_MS;
}

/* ------------------------------------------------------------------------- */
/* Seat                                                                      */
/* ------------------------------------------------------------------------- */

static int setup_screen() {
    if(seat.fb < 0 || ioctl(seat.fb, FBIOGET_INFO, &fb) < 0)
        return -1;
    screen = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_SHARED, seat.fb, 0);
    if(screen == MAP_FAILED) {
        screen = NULL;
        return -1;
    }
    for(int i = 0; i < 16; i++)
        palette[i] = pack(palette_rgb[i]);
    // Text size: 1 up to about 1280x720, 2 for Full HD, 4 for 4K (as the kernel's)
    int sx = fb.width / 960, sy = fb.height / 540;
    scale = sx < sy ? sx : sy;
    if(scale < 1) scale = 1;
    if(scale > 4) scale = 4;
    cw = 8 * scale;
    ch = 10 * scale;
    cols = fb.width / cw;
    rows = fb.height / ch;
    for(int i = 0; i < NCONS; i++) {
        if(vt_init(&cons[i].vt, cols, rows, HISTORY) < 0)
            return -1;
        cons[i].vt.reply = reply;
        cons[i].vt.ctx = &cons[i];
    }
    ready = 1;
    return 0;
}

static void nonblock(int fd) {
    if(fd >= 0)
        fcntl(fd, F_SETFL, O_NONBLOCK);
}

static void seat_events() {
    seat_event_t e;
    int r;
    while((r = seat_dispatch(&seat, &e)) == 1) {
        if(e.type == SEAT_EV_ENABLE) {
            if(!ready && setup_screen() < 0) {
                fprintf(stderr, "consoled: no screen: %s\n", strerror(errno));
                exit(1);
            }
            nonblock(seat.kbd);
            nonblock(seat.mouse);
            int n = e.vt - seat.first;
            if(n >= 0 && n < NCONS)
                active = n;
            enabled = 1;
            if(!cons[active].started)
                start_shell(active);
            redraw_all();
        } else if(e.type == SEAT_EV_DISABLE) {
            enabled = 0;
            seat_ack_disable(&seat);
        }
    }
    if(r < 0) {
        fprintf(stderr, "consoled: seatd went away\n");
        exit(1);        // init starts us again
    }
}

/* ------------------------------------------------------------------------- */
/* Input                                                                     */
/* ------------------------------------------------------------------------- */

static int fkey(uint16_t code) {
    if(code >= KC_F1 && code <= KC_F10)
        return code - KC_F1 + 1;
    if(code == KC_F11)
        return 11;
    if(code == KC_F12)
        return 12;
    return 0;
}

static void key(input_event_t *e) {
    uint32_t mods = keymap_update(&km, e->code, e->value);
    if(e->value == 0)
        return;
    vtscreen_t *vt = &cons[active].vt;
    int f = fkey(e->code);
    if(f && (mods & INPUT_MOD_ALT)) {
        // Ctrl+Alt+Fn is seatd's (it reads the keyboard too)
        if(!(mods & INPUT_MOD_CTRL) || seat_fd(&seat) < 0)
            seat_switch(&seat, f);
        return;
    }
    if((mods & INPUT_MOD_SHIFT) && (e->code == KC_PAGEUP || e->code == KC_PAGEDOWN)) {
        vt_scroll_view(vt, (e->code == KC_PAGEUP ? 1 : -1) * (rows / 2 > 0 ? rows / 2 : 1));
        return;
    }
    char b[8];
    int n = keymap_bytes(&km, e->code, e->value, b);
    if(n > 0 && cons[active].master >= 0) {
        vt_set_view(vt, 0);
        write(cons[active].master, b, n);
    }
}

// Reads an input device; a revoked one (ENODEV) is closed
static void read_input(int *fd, int keyboard) {
    input_event_t ev[32];
    long got;
    while((got = read(*fd, ev, sizeof(ev))) > 0) {
        for(int i = 0; i < (int) (got / sizeof(input_event_t)); i++) {
            if(keyboard && ev[i].type == EV_KEY)
                key(&ev[i]);
            else if(!keyboard && ev[i].type == EV_REL && ev[i].code == REL_WHEEL)
                vt_scroll_view(&cons[active].vt, ev[i].value * 3);
        }
    }
    if(got < 0 && errno == ENODEV) {
        close(*fd);
        *fd = -1;
    }
}

int main() {
    signal(SIGPIPE, SIG_IGN);
    for(int i = 0; i < NCONS; i++)
        cons[i].master = -1;
    if(seat_open(&seat, 1, NCONS) < 0) {
        fprintf(stderr, "consoled: no seat: %s\n", strerror(errno));
        return 1;
    }
    static unsigned char buf[4096];
    while(1) {
        seat_events();
        struct pollfd pf[3 + NCONS];
        int who[3 + NCONS];
        int n = 0;
        if(seat_fd(&seat) >= 0) {
            pf[n].fd = seat_fd(&seat); pf[n].events = POLLIN; who[n++] = -1;
        }
        if(enabled && seat.kbd >= 0) {
            pf[n].fd = seat.kbd; pf[n].events = POLLIN; who[n++] = -2;
        }
        if(enabled && seat.mouse >= 0) {
            pf[n].fd = seat.mouse; pf[n].events = POLLIN; who[n++] = -3;
        }
        int timeout = -1;
        unsigned long now = ticks();
        for(int i = 0; i < NCONS; i++) {
            if(cons[i].master >= 0) {
                pf[n].fd = cons[i].master; pf[n].events = POLLIN; who[n++] = i;
            } else if(cons[i].started && cons[i].restart_at) {
                int left = cons[i].restart_at > now ? (int) (cons[i].restart_at - now) : 0;
                if(timeout < 0 || left < timeout)
                    timeout = left;
            }
        }
        if(seat.pending)
            timeout = 0;
        if(poll(pf, n, timeout) < 0)
            continue;
        for(int k = 0; k < n; k++) {
            if(pf[k].revents == 0 || who[k] == -1)
                continue;
            if(who[k] == -2) {
                read_input(&seat.kbd, 1);
            } else if(who[k] == -3) {
                read_input(&seat.mouse, 0);
            } else {
                int i = who[k];
                long got = read(cons[i].master, buf, sizeof(buf));
                if(got > 0) {
                    vt_feed(&cons[i].vt, buf, (int) got);
                    if(i == active)
                        vt_set_view(&cons[i].vt, 0);
                } else if(got == 0 || (errno != EAGAIN && errno != EINTR)) {
                    shell_ended(i);
                }
            }
        }
        // The shells that ended (their terminal tells; here only the zombies go)
        int status;
        while(waitpid(-1, &status, WNOHANG) > 0)
            ;
        now = ticks();
        for(int i = 0; i < NCONS; i++)
            if(cons[i].started && cons[i].master < 0 && now >= cons[i].restart_at)
                start_shell(i);
        render();
    }
    return 0;
}
