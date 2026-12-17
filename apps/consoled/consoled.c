/*
 * consoled: the text consoles on the screen, VT 1..6 (Alt+F1..F6). Started by init.
 *
 * Each console is a pty with a shell on its slave side (a new session, the pty
 * its controlling terminal), started when the console is first shown and again
 * when it ends. The shells are started with mx_spawn (MX_SPAWN_NEW_SESSION) and
 * get a channel to init's registry, which they hand on to the programs they
 * start: the compositor typed in a console finds seatd that way. What the programs write goes through lib/libvtscreen/vtscreen.c (VT100,
 * UTF-8, scrollback) and is drawn with the 8x8 font (ASCII only for now: other
 * characters show as '?'). Keys come from seatd's keyboard channel through the keymap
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
#include <fcntl.h>
#include <termios.h>
#include <sys/mman.h>
#include <input.h>
#include <fb.h>
#include <font8x8.h>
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
static mx_handle_t registry = MX_HANDLE_INVALID;   // init's registry (startup handle 0)
static char sh_path[128];
static uint32_t *glyph_pixels;
static gui_canvas_t glyph_canvas;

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
    int px = x * cw, py = y * ch;
    uint32_t fg_rgb = palette_rgb[c.fg & 15], bg_rgb = palette_rgb[c.bg & 15];
    if(c.attr & VT_REVERSE) {
        uint32_t t = fg_rgb; fg_rgb = bg_rgb; bg_rgb = t;
    }
    if(cursor) {
        uint32_t t = fg_rgb; fg_rgb = bg_rgb; bg_rgb = t;
    }

    char utf8[5];
    int utf8_len = utf8_encode(c.ch ? c.ch : ' ', utf8);
    if(glyph_pixels && utf8_len > 0 && utf8_len < (int)sizeof(utf8) &&
       gui_system_font_available()) {
        static int ttf_draw_logged;
        static int ttf_fallback_logged;
        utf8[utf8_len] = 0;
        gui_canvas_fill(&glyph_canvas, 0, 0, cw, ch, bg_rgb);
        int pen = gui_system_font_draw(&glyph_canvas, 0, ch - 2 * scale,
                                       utf8, fg_rgb, (uint32_t)(12 * scale));
        if(pen >= 0) {
            if(!ttf_draw_logged && c.ch != ' ') {
                fprintf(stderr, "consoled: TTF rendering active (first glyph U+%04X, pen=%d, cell=%dx%d, size=%d)\n",
                        (unsigned)c.ch, pen, cw, ch, 12 * scale);
                ttf_draw_logged = 1;
            }
            if(c.attr & VT_UNDERLINE)
                gui_canvas_fill(&glyph_canvas, 0, ch - scale, cw, scale, fg_rgb);
            for(int r = 0; r < ch; r++) {
                uint8_t *line = screen + (uint64_t)(py + r) * fb.pitch +
                                (uint64_t)px * fb.bytes_per_pixel;
                for(int k = 0; k < cw; k++)
                    put_pixel(line + k * fb.bytes_per_pixel,
                              pack(glyph_pixels[(size_t)r * cw + k]));
            }
            return;
        }
        if(!ttf_fallback_logged && c.ch != ' ') {
            fprintf(stderr, "consoled: TTF draw failed (first glyph U+%04X, rc=%d); using 8x8 fallback\n",
                    (unsigned)c.ch, pen);
            ttf_fallback_logged = 1;
        }
    }

    const unsigned char *g = font8x8[c.ch < 128 ? c.ch : '?'];
    for(int r = 0; r < ch; r++) {
        uint8_t *line = screen + (uint64_t)(py + r) * fb.pitch +
                        (uint64_t)px * fb.bytes_per_pixel;
        int gy = r - scale;
        unsigned char bits = (gy >= 0 && gy < 8 * scale) ? g[gy / scale] : 0;
        if(c.attr & VT_UNDERLINE && r >= ch - scale)
            bits = 0xFF;
        for(int k = 0; k < cw; k++)
            put_pixel(line + k * fb.bytes_per_pixel,
                      (bits & (0x80 >> (k / scale))) ? fg : bg);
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

// sh in PATH, as execvp would find it
static int find_sh() {
    const char *path = getenv("PATH");
    if(path == NULL)
        path = "/apps/core:/apps";
    while(*path) {
        const char *end = strchr(path, ':');
        int len = end ? (int) (end - path) : (int) strlen(path);
        struct stat st;
        if(len > 0 && len + 4 < (int) sizeof(sh_path)) {
            memcpy(sh_path, path, len);
            strcpy(sh_path + len, "/sh");
            if(stat(sh_path, &st) == 0 && S_ISREG(st.st_mode))
                return 0;
        }
        if(end == NULL)
            break;
        path = end + 1;
    }
    return -1;
}

/*
 * sh on the slave: spawned with the slave as its descriptors 0-2 (ours for the
 * moment of the call), in a new session with the slave as its terminal, with
 * a registry channel of its own
 */
static mx_status_t spawn_shell(int slave) {
    if(sh_path[0] == 0 && find_sh() < 0)
        return MX_ERR_NOT_FOUND;
    int saved[3];
    for(int k = 0; k < 3; k++) {
        saved[k] = dup(k);
        dup2(slave, k);
    }
    mx_handle_t reg = MX_HANDLE_INVALID;
    if(registry != MX_HANDLE_INVALID && mx_svc_clone(registry, &reg) != MX_OK)
        reg = MX_HANDLE_INVALID;
    char *argv[] = {"sh", NULL};
    mx_spawn_t sp = { sh_path, argv, environ, &reg, reg != MX_HANDLE_INVALID, MX_SPAWN_NEW_SESSION, NULL };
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
            fprintf(stderr, "consoled: sh: %s\n", strerror(-st));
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
    for(int i = 0; i < 16; i++)
        palette[i] = pack(palette_rgb[i]);
    // Text size: 1 up to about 1280x720, 2 for Full HD, 4 for 4K (as the kernel's)
    int sx = fb.width / 960, sy = fb.height / 540;
    scale = sx < sy ? sx : sy;
    if(scale < 1) scale = 1;
    if(scale > 4) scale = 4;
    cw = 8 * scale;
    ch = 14 * scale;
    glyph_pixels = malloc((size_t)cw * ch * sizeof(uint32_t));
    if(glyph_pixels)
        gui_canvas_init(&glyph_canvas, glyph_pixels, cw, ch, cw);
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
                memset(&km, 0, sizeof(km));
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
    char b[8];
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
