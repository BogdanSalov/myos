/*
 * term: a terminal emulator, a window of the compositor (include/lib/gui.h)
 *
 *   term [-s scale] [-g COLSxROWS] [program [arguments]]
 *
 * Opens a pty, runs the program (sh by default) on its slave side as a new
 * session with the pty as its controlling terminal, and shows what the program
 * writes. Keys typed in the window go to the master side, so the line
 * discipline of the kernel (fs/tty.c) does the echo, line editing and Ctrl+C.
 *
 * The screen (VT100 / ANSI sequences, UTF-8, scrollback) is lib/vtscreen.c,
 * shared with consoled; the font has ASCII only, other characters show as '?'.
 * Shift+PageUp / PageDown and the wheel scroll back. A resize of the window
 * changes the size of the pty (SIGWINCH).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <gui.h>
#include <input.h>
#include <font8x8.h>
#include <vtscreen.h>
#include <keymap.h>
#include <libsys.h>

#define PAD         4           // pixels around the text
#define HISTORY     1000        // lines kept for the scroll back

typedef vt_cell_t cell_t;

static const uint32_t palette[16] = {
    0x181C22, 0xCC4444, 0x44AA44, 0xCCAA33, 0x4477CC, 0xAA55AA, 0x33AAAA, 0xD0D0D0,
    0x606870, 0xFF6666, 0x66DD66, 0xFFDD55, 0x77AAFF, 0xDD88DD, 0x66DDDD, 0xFFFFFF,
};

static gui_window_t *win;
static int scale = 2, cw, ch;   // cell size in pixels
static int cols = 80, rows = 25;
static vtscreen_t vt;
static int focused = 1;
static int master = -1, child = -1;
static mx_handle_t child_handle = MX_HANDLE_INVALID;
extern char **environ;

static void reply(void *ctx, const char *s, int n) {
    (void) ctx;
    write(master, (char *) s, n);
}

/* ------------------------------------------------------------------------- */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------- */

static void draw_cell(int x, int y, cell_t c, int cursor) {
    uint32_t fg = palette[c.fg & 15], bg = palette[c.bg & 15];
    if(c.attr & VT_REVERSE) {
        uint32_t t = fg; fg = bg; bg = t;
    }
    if(cursor && focused) {
        uint32_t t = fg; fg = bg; bg = t;
    }
    const unsigned char *g = font8x8[c.ch < 128 ? c.ch : '?'];
    int px = PAD + x * cw, py = PAD + y * ch;
    for(int r = 0; r < ch; r++) {
        uint32_t *row = win->canvas.pixels + (py + r) * win->canvas.stride + px;
        int gy = r - scale;     // a line of space above and below the glyph
        unsigned char bits = (gy >= 0 && gy < 8 * scale) ? g[gy / scale] : 0;
        if((c.attr & VT_UNDERLINE) && r >= ch - scale)
            bits = 0xFF;
        for(int k = 0; k < cw; k++)
            row[k] = (bits & (0x80 >> (k / scale))) ? fg : bg;
    }
    if(cursor && !focused) {       // a hollow box
        uint32_t col = palette[VT_DEF_FG];
        for(int k = 0; k < cw; k++) {
            win->canvas.pixels[py * win->canvas.stride + px + k] = col;
            win->canvas.pixels[(py + ch - 1) * win->canvas.stride + px + k] = col;
        }
        for(int r = 0; r < ch; r++) {
            win->canvas.pixels[(py + r) * win->canvas.stride + px] = col;
            win->canvas.pixels[(py + r) * win->canvas.stride + px + cw - 1] = col;
        }
    }
}

static void render() {
    int all = vt.all_dirty;
    if(all)
        gui_fill(win, 0, 0, win->canvas.width, win->canvas.height, palette[VT_DEF_BG]);
    int y0 = rows, y1 = -1;
    for(int y = 0; y < rows; y++) {
        if(!vt_row_dirty(&vt, y))
            continue;
        if(y < y0) y0 = y;
        y1 = y;
        for(int x = 0; x < cols; x++)
            draw_cell(x, y, vt_cell(&vt, x, y), vt_is_cursor(&vt, x, y));
    }
    if(all)
        gui_damage(win, 0, 0, win->canvas.width, win->canvas.height);
    else if(y1 >= 0)
        gui_damage(win, 0, PAD + y0 * ch, win->canvas.width, (y1 - y0 + 1) * ch);
}

static int set_size(int c, int r) {
    if(vt_resize(&vt, c, r) < 0)
        return -1;
    cols = vt.cols;
    rows = vt.rows;
    if(master >= 0) {
        struct winsize ws = {rows, cols, cols * cw, rows * ch};
        ioctl(master, TIOCSWINSZ, &ws);
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Keys                                                                      */
/* ------------------------------------------------------------------------- */

static void key(gui_event_t *ev) {
    if(ev->value == 0)
        return;
    int shift = ev->mods & INPUT_MOD_SHIFT;
    if(shift && (ev->code == KC_PAGEUP || ev->code == KC_PAGEDOWN)) {
        vt_scroll_view(&vt, (ev->code == KC_PAGEUP ? 1 : -1) * (rows / 2 > 0 ? rows / 2 : 1));
        return;
    }
    // The compositor's keymap gave the character (with Caps Lock): only the keys
    // without one come from the key code
    char b[8];
    int n = 0;
    if(ev->ch > 0 && ev->ch < 128 && ev->ch != '\n' && ev->ch != '\b') {
        if(ev->mods & INPUT_MOD_ALT)
            b[n++] = 27;
        b[n++] = (char) ev->ch;
    } else {
        n = keymap_bytes_mods(ev->code, ev->mods, 0, b);
    }
    if(n > 0) {
        vt_set_view(&vt, 0);
        write(master, b, n);
    }
}

/* ------------------------------------------------------------------------- */

static const char *resolve_program(const char *name, char *out, size_t capacity) {
    if(strchr(name, '/')) return name;
    const char *path = getenv("PATH");
    while(path && *path) {
        const char *end = strchr(path, ':');
        size_t len = end ? (size_t)(end - path) : strlen(path);
        int n = snprintf(out, capacity, "%.*s/%s", (int)len, path, name);
        if(n > 0 && (size_t)n < capacity && access(out, 0) == 0)
            return out;
        if(!end) break;
        path = end + 1;
    }
    return name;
}

/* Spawn the terminal program with a registry handle so its shell can launch
 * GUI applications through the compositor service. fd 0 becomes its pty and
 * MX_SPAWN_NEW_SESSION makes that terminal its controlling terminal. */
static int start_child(char **argv, int slave) {
    int saved[3];
    for(int k = 0; k < 3; k++) {
        saved[k] = dup(k);
        if(dup2(slave, k) < 0) {
            for(int j = 0; j <= k; j++) {
                if(saved[j] >= 0) { dup2(saved[j], j); close(saved[j]); }
            }
            close(slave);
            return -1;
        }
    }

    mx_handle_t root = MX_HANDLE_INVALID, registry = MX_HANDLE_INVALID;
    mx_status_t st = mx_svc_root(&root);
    if(st == MX_OK)
        st = mx_svc_clone(root, &registry);
    if(st == MX_OK) {
        char resolved[256];
        const char *exec_path = resolve_program(argv[0], resolved, sizeof(resolved));
        setenv("TERM", "ansi", 1);
        mx_spawn_t spawn = { exec_path, argv, environ, &registry, 1, MX_SPAWN_NEW_SESSION, NULL };
        signal(SIGPIPE, SIG_DFL);
        st = mx_spawn(&spawn, &child_handle);
        signal(SIGPIPE, SIG_IGN);
    }
    if(st != MX_OK)
        mx_handle_close(registry);

    for(int k = 0; k < 3; k++) {
        if(saved[k] >= 0) {
            dup2(saved[k], k);
            close(saved[k]);
        } else {
            close(k);
        }
    }
    close(slave);
    if(st != MX_OK) {
        errno = EIO;
        return -1;
    }
    mx_process_info_t info;
    if(mx_process_get_info(child_handle, &info) != MX_OK) {
        mx_process_kill(child_handle);
        mx_handle_close(child_handle);
        child_handle = MX_HANDLE_INVALID;
        return -1;
    }
    return info.pid;
}

int main(int argc, char **argv) {
    int i = 1;
    for(; i < argc && argv[i][0] == '-'; i++) {
        if(strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            scale = atoi(argv[++i]);
            if(scale < 1 || scale > 4)
                scale = 2;
        } else if(strcmp(argv[i], "-g") == 0 && i + 1 < argc) {
            int c = 0, r = 0;
            char *p = argv[++i];
            c = atoi(p);
            while(*p && *p != 'x') p++;
            if(*p) r = atoi(p + 1);
            if(c >= 2 && r >= 1 && c <= 400 && r <= 200) {
                cols = c;
                rows = r;
            }
        } else {
            printf("usage: term [-s scale] [-g COLSxROWS] [program [arguments]]\n");
            return 1;
        }
    }
    char *def[] = {"sh", NULL};
    char **prog = i < argc ? &argv[i] : def;
    cw = 8 * scale;
    ch = 10 * scale;

    char name[32];
    struct winsize ws = {rows, cols, cols * cw, rows * ch};
    int slave;
    if(openpty(&master, &slave, name, NULL, &ws) < 0) {
        printf("term: openpty: %s\n", strerror(errno));
        return 1;
    }
    fcntl(master, F_SETFD, FD_CLOEXEC);
    char title[GUI_TITLE_LEN];
    snprintf(title, sizeof(title), "%s - %s", prog[0], name + 5);
    win = gui_create(title, cols * cw + 2 * PAD, rows * ch + 2 * PAD, 0);
    if(win == NULL) {
        printf("term: no compositor (%s)\n", strerror(errno));
        return 1;
    }
    if(vt_init(&vt, cols, rows, HISTORY) < 0)
        return 1;
    vt.reply = reply;
    signal(SIGPIPE, SIG_IGN);
    child = start_child(prog, slave);
    if(child < 0) {
        printf("term: fork: %s\n", strerror(errno));
        return 1;
    }

    static unsigned char buf[4096];
    int done = 0;
    while(!done) {
        if(!win->frame_pending && vt_any_dirty(&vt))
            render();
        struct pollfd pf = { master, POLLIN, 0 };
        if(!gui_pending() && poll(&pf, 1, 10) < 0)
            continue;
        if(pf.revents) {
            long n = read(master, buf, sizeof(buf));
            if(n > 0) {
                vt_feed(&vt, buf, (int) n);
                vt_set_view(&vt, 0);
            } else if(n < 0 && errno != EAGAIN && errno != EINTR) {
                done = 1;       // the program and everything it started ended
            }
        }
        gui_event_t ev;
        int r;
        while((r = gui_event(&ev, 0)) == 1) {
            switch(ev.type) {
                case GUI_KEY:
                    key(&ev);
                    break;
                case GUI_WHEEL:
                    vt_scroll_view(&vt, ev.value * 3);
                    break;
                case GUI_FOCUS:
                    focused = ev.value;
                    vt_mark_row(&vt, vt.cy);
                    break;
                case GUI_RESIZE: {
                    int c = (ev.w - 2 * PAD) / cw, rr = (ev.h - 2 * PAD) / ch;
                    if(c < 2) c = 2;
                    if(rr < 1) rr = 1;
                    if(gui_resize(win, c * cw + 2 * PAD, rr * ch + 2 * PAD) == 0)
                        set_size(c, rr);
                    break;
                }
                case GUI_CLOSE:
                    done = 1;
                    break;
            }
        }
        if(r < 0)
            done = 1;   // the compositor ended
    }
    // Closing the master hangs up the terminal: SIGHUP to its programs
    close(master);
    int status;
    int waited = 0;
    for(int k = 0; k < 100; k++) {
        if(waitpid(child, &status, WNOHANG) == child) { waited = 1; break; }
        msleep(10);
    }
    if(!waited) {
        kill(child, SIGKILL);
        waitpid(child, &status, 0);
    }
    if(child_handle != MX_HANDLE_INVALID) {
        mx_handle_close(child_handle);
        child_handle = MX_HANDLE_INVALID;
    }
    gui_destroy(win);
    gui_disconnect();
    return 0;
}
