#include <gui_terminal.h>
#include <gui_pixels.h>
/*
 * consoled: the text consoles on the screen, VT 1..6 (Alt+F1..F6). Started by init.
 *
 * Each console is a pty with a shell on its slave side (a new session, the pty
 * its controlling terminal), started when the console is first shown and again
 * when it ends. The shells are started with mx_spawn (MX_SPAWN_NEW_SESSION) and
 * get a channel to init's registry, which they hand on to the programs they
 * start: the compositor typed in a console finds seatd that way. What the programs write goes through lib/libvtscreen/vtscreen.c (VT100,
 * UTF-8, scrollback) and uses installed TrueType fonts. Keys come from seatd's keyboard channel through the keymap
 * (lib/libinput/keymap.c) and go to the master side, so the kernel's line discipline
 * (kernel/fs/tty.c) does the echo, line editing and Ctrl+C.
 *
 * The screen and the input devices come from seatd (lib/libseat/include/seat.h); without
 * seatd consoled opens them itself. The event loop is a libsys wait set: the
 * seat channel, the input devices and the pty masters as handles. /dev/console (what the kernel's programs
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
#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <myos.h>
#include <input.h>
#include <fb.h>
#include <gui_draw.h>
#include <gui_text.h>
#include <vtscreen.h>
#include <keymap.h>
#include <seat.h>
#include <sys/stat.h>
#include <libsys.h>

#define NCONS       6
#define HISTORY     1000        // lines of scrollback per console
#define RESTART_MS  1000        // a shell that ended is started again after this

typedef struct console {
    vtscreen_t vt;
    int initialized;            // screen and scrollback allocated on first use
    int master;                 // -1: no shell
    mx_handle_t master_h;       // master as a handle, to wait on
    int started;                // shown once: has a shell
    unsigned long restart_at;   // ticks() when to start the shell again (0: now)
} console_t;

static console_t cons[NCONS];
static seat_t seat;
static fb_info_t fb;
static uint8_t *screen;
static int fb_xrgb;
static uint32_t glyph_storage[32 * 56];    // in the pixel format of the screen
static int scale = 1, cw, ch, cols, rows;
static int active = 0;          // the console shown
static int enabled = 0;         // we have the screen
static keymap_t km;
static int ready = 0;           // the screens exist (after the first enable)
static mx_handle_t registry = MX_HANDLE_INVALID;   // init's registry (startup handle 0)
static char login_path[128];
static gui_canvas_t glyph_canvas;

/* ------------------------------------------------------------------------- */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------- */

static void draw_cell(int x, int y, vt_cell_t c, int cursor) {
    gui_terminal_cell(&glyph_canvas, 0, 0, scale, c,
                      cursor ? GUI_CURSOR_BLOCK : GUI_CURSOR_NONE);
    for(int row = 0; row < ch; row++)
        gui_fb_copy(&fb, fb_xrgb, screen + (size_t)(y * ch + row) * fb.pitch +
                    (size_t)(x * cw) * fb.bytes_per_pixel,
                    glyph_storage + row * cw, cw);
}

static void render() {
    if(!enabled || !ready)
        return;
    vtscreen_t *vt = &cons[active].vt;
    for(int y = 0; y < rows; y++) {
        vt_span_t span;
        if(!vt_take_span(vt, y, &span)) continue;
        for(int x = span.first; x < span.end; x++)
            draw_cell(x, y, vt_cell(vt, x, y), vt_is_cursor(vt, x, y));
    }
}

// The whole screen again: the margins too
static void redraw_all() {
    if(!enabled || !ready)
        return;
    uint32_t bg = gui_fb_pack(&fb, gui_terminal_palette[VT_DEF_BG]);
    for(uint32_t y = 0; y < fb.height; y++)
        gui_fb_fill(&fb, screen + (size_t)y * fb.pitch, fb.width, bg);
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

// login in PATH, as execvp would find it
static int find_login() {
    const char *path = getenv("PATH");
    if(path == NULL)
        path = "/apps/core:/apps";
    while(*path) {
        const char *end = strchr(path, ':');
        int len = end ? (int) (end - path) : (int) strlen(path);
        struct stat st;
        if(len > 0 && len + 7 < (int) sizeof(login_path)) {
            memcpy(login_path, path, len);
            strcpy(login_path + len, "/login");
            if(stat(login_path, &st) == 0 && S_ISREG(st.st_mode))
                return 0;
        }
        if(end == NULL)
            break;
        path = end + 1;
    }
    return -1;
}

/*
 * login (which starts the shell of the user) on the slave: spawned with the slave as its descriptors 0-2 (ours for the
 * moment of the call), in a new session with the slave as its terminal, with
 * a registry channel of its own
 */
static mx_status_t spawn_shell(int slave) {
    if(login_path[0] == 0 && find_login() < 0)
        return MX_ERR_NOT_FOUND;
    int saved[3];
    for(int k = 0; k < 3; k++) {
        saved[k] = dup(k);
        dup2(slave, k);
    }
    mx_handle_t reg = MX_HANDLE_INVALID;
    if(registry != MX_HANDLE_INVALID && mx_svc_clone(registry, &reg) != MX_OK)
        reg = MX_HANDLE_INVALID;
    char *argv[] = {"login", NULL};
    mx_spawn_t sp = { login_path, argv, environ, &reg, reg != MX_HANDLE_INVALID, MX_SPAWN_NEW_SESSION, NULL };
    mx_handle_t proc = MX_HANDLE_INVALID;
    mx_status_t st = mx_spawn(&sp, &proc);
    if(st != MX_OK)
        mx_handle_close(reg);
    // Nothing to wait for: the pty tells when it ends, the kernel reaps it
    mx_handle_close(proc);
    for(int k = 0; k < 3; k++) {
        if(saved[k] >= 0) {
            dup2(saved[k], k);
            close(saved[k]);
        } else {
            close(k);
        }
    }
    return st;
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
    mx_status_t st = spawn_shell(slave);
    // Only now: until the child has the slave, a master read would see a hangup
    close(slave);
    if(st != MX_OK || mx_handle_from_fd(c->master, MX_RIGHT_WAIT, &c->master_h) != MX_OK) {
        if(st != MX_OK)
            fprintf(stderr, "consoled: login: %s\n", strerror(-st));
        close(c->master);
        c->master = -1;
        c->master_h = MX_HANDLE_INVALID;
        c->restart_at = ticks() + RESTART_MS;
        return;
    }
    c->started = 1;
    c->restart_at = 0;
}

// The shell of console i and everything on its terminal ended
static void shell_ended(int i) {
    console_t *c = &cons[i];
    close(c->master);          // hangs the terminal up: SIGHUP to what is left
    c->master = -1;
    mx_handle_close(c->master_h);
    c->master_h = MX_HANDLE_INVALID;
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
    fb_xrgb = gui_fb_is_xrgb(&fb);
    // Text size: 1 up to about 1280x720, 2 for Full HD, 4 for 4K (as the kernel's)
    int sx = fb.width / 960, sy = fb.height / 540;
    scale = sx < sy ? sx : sy;
    if(scale < 1) scale = 1;
    if(scale > 4) scale = 4;
    cw = 8 * scale;
    ch = 14 * scale;
    gui_canvas_init(&glyph_canvas, glyph_storage, cw, ch, cw);
    cols = fb.width / cw;
    rows = fb.height / ch;
    // Do not allocate six screen and scrollback buffers here. A console is
    // initialized only when the user first switches to it.
    ready = 1;
    return 0;
}

static int init_console(int i) {
    console_t *c = &cons[i];
    if(c->initialized)
        return 0;
    if(vt_init(&c->vt, cols, rows, HISTORY) < 0)
        return -1;
    c->vt.reply = reply;
    c->vt.ctx = c;
    c->initialized = 1;
    return 0;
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
            // The keys released while another session had the keyboard (Ctrl+Alt
            // of the Ctrl+Alt+Fn that left) never came: start with none held
            if(!enabled)
                keymap_release_all(&km);    // the layout and the locks stay
            int n = e.vt - seat.first;
            if(n >= 0 && n < NCONS)
                active = n;
            if(init_console(active) < 0) {
                fprintf(stderr, "consoled: cannot initialize console %d: %s\n",
                        active + 1, strerror(errno));
                exit(1);
            }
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
        if(!(mods & INPUT_MOD_CTRL) || seat_handle(&seat) == MX_HANDLE_INVALID)
            seat_switch(&seat, f);
        return;
    }
    if((mods & INPUT_MOD_SHIFT) && (e->code == KC_PAGEUP || e->code == KC_PAGEDOWN)) {
        vt_scroll_view(vt, (e->code == KC_PAGEUP ? 1 : -1) * (rows / 2 > 0 ? rows / 2 : 1));
        return;
    }
    char b[KEYMAP_BYTES_MAX];
    int n = keymap_bytes(&km, e->code, e->value, b);
    if(n > 0 && cons[active].master >= 0) {
        vt_set_view(vt, 0);
        write(cons[active].master, b, n);
    }
}

// Reads an input device; a revoked one (ENODEV) is closed
// Everything an input channel has; closed once seatd closed its end
static void read_input(mx_handle_t *h, int keyboard) {
    static input_msg_t m;
    int r;
    while(*h != MX_HANDLE_INVALID && (r = input_read(*h, &m)) == 1) {
        for(uint32_t i = 0; i < m.count; i++) {
            if(keyboard && m.ev[i].type == EV_KEY)
                key(&m.ev[i]);
            else if(!keyboard && m.ev[i].type == EV_REL && m.ev[i].code == REL_WHEEL)
                vt_scroll_view(&cons[active].vt, m.ev[i].value * 3);
        }
    }
    if(*h != MX_HANDLE_INVALID && r < 0)
        seat_input_gone(h);
}

#define W_SEAT  (-1)
#define W_KBD   (-2)
#define W_MOUSE (-3)

int main() {
    signal(SIGPIPE, SIG_IGN);
    keymap_init(&km);       // layouts from /config/keyboard.cfg (Alt+Shift switches)
    for(int i = 0; i < NCONS; i++) {
        cons[i].master = -1;
        cons[i].master_h = MX_HANDLE_INVALID;
    }
    if(mx_svc_root(&registry) != MX_OK)
        registry = MX_HANDLE_INVALID;
    setenv("TERM", "ansi", 1);      // for the shells
    if(seat_open(&seat, 1, NCONS) < 0) {
        fprintf(stderr, "consoled: no seat: %s\n", strerror(errno));
        return 1;
    }
    static unsigned char buf[4096];
    while(1) {
        seat_events();
        mx_waitset_t ws;
        mx_waitset_init(&ws);
        if(seat_handle(&seat) != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat_handle(&seat), MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_SEAT);
        // Input channels: PEER_CLOSED once seatd took them away (closed then)
        if(enabled && seat.kbd != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat.kbd, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_KBD);
        if(enabled && seat.mouse != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat.mouse, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_MOUSE);
        int timeout = -1;
        unsigned long now = ticks();
        for(int i = 0; i < NCONS; i++) {
            if(cons[i].master >= 0) {
                mx_waitset_add(&ws, cons[i].master_h, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) i);
            } else if(cons[i].started && cons[i].restart_at) {
                int left = cons[i].restart_at > now ? (int) (cons[i].restart_at - now) : 0;
                if(timeout < 0 || left < timeout)
                    timeout = left;
            }
        }
        if(seat.pending)
            timeout = 0;
        mx_wait_result_t res[3 + NCONS];
        uint32_t n = 0;
        mx_waitset_wait(&ws, timeout < 0 ? MX_TIME_INFINITE : MX_MSEC(timeout), res, 3 + NCONS, &n);
        for(uint32_t k = 0; k < n; k++) {
            int who = (int) (int64_t) res[k].cookie;
            if(who == W_SEAT) {
                continue;       // read at the top of the loop
            } else if(who == W_KBD) {
                read_input(&seat.kbd, 1);
            } else if(who == W_MOUSE) {
                read_input(&seat.mouse, 0);
            } else if(cons[who].master >= 0) {
                long got = read(cons[who].master, buf, sizeof(buf));
                if(got > 0) {
                    vt_feed(&cons[who].vt, buf, (int) got);
                    if(who == active)
                        vt_set_view(&cons[who].vt, 0);
                } else if(got == 0 || (errno != EAGAIN && errno != EINTR)) {
                    shell_ended(who);
                }
            }
        }
        // Zombies of programs that are not ours to wait for (the shells are reaped by the kernel)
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
