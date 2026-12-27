#include <gui_terminal.h>
#include <gui_redraw.h>
/*
 * term: a terminal emulator, a window of the compositor (lib/libgui/include/gui.h)
 *
 *   term [-s scale] [-g COLSxROWS] [program [arguments]]
 *
 * Opens a pty, runs the program (sh by default) on its slave side as a new
 * session with the pty as its controlling terminal, and shows what the program
 * writes. Keys typed in the window go to the master side, so the line
 * discipline of the kernel (kernel/fs/tty.c) does the echo, line editing and Ctrl+C.
 *
 * The screen (VT100 / ANSI sequences, UTF-8, scrollback) is lib/libvtscreen/vtscreen.c,
 * shared with consoled. Both use the installed fonts.
 * Shift+PageUp / PageDown and the wheel scroll back. A resize of the window
 * changes the size of the pty (SIGWINCH).
 *
 * The mouse selects text: drag, double click for words, triple for lines,
 * Shift+click extends; past the edge the view scrolls. Ctrl+Shift+C copies,
 * Ctrl+Shift+V (Shift+Insert) pastes, a right click opens the menu. The clipboard
 * is the one of all programs (lib/libgui/include/gui_edit.h). Programs with
 * full screens work the same: there is no mouse reporting to them. Selected text
 * can be dragged out; text dropped here is pasted, files as their paths.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <errno.h>
#include <pty.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <myos.h>
#include <gui.h>
#include <gui_drag.h>
#include <gui_edit.h>
#include <gui_menu.h>
#include <input.h>
#include <gui_text.h>
#include <vtscreen.h>
#include <keymap.h>
#include <libsys.h>

#define PAD         4           // pixels around the text
#define HISTORY     1000        // lines kept for the scroll back
#define SCROLL_MS   40          // a line per this time while selecting past the edge

typedef vt_cell_t cell_t;



static gui_window_t *win;
static int scale = 2, cw, ch;   // cell size in pixels
static int cols = 80, rows = 25;
static vtscreen_t vt;
static int focused = 1;
static int master = -1, child = -1;
static mx_handle_t child_handle = MX_HANDLE_INVALID;
extern char **environ;

// What was typed and pasted and the terminal has no room for yet: a program
// reads a long paste piece by piece
static char *input;
static size_t input_off, input_len, input_size;     // [off, len) is left to write

static void flush_input(void) {
    while(input_off < input_len) {
        ssize_t n = write(master, input + input_off, input_len - input_off);
        if(n <= 0)
            return;
        input_off += (size_t) n;
    }
    input_off = input_len = 0;
}

static void send_input(const char *s, size_t n) {
    if(input_len + n > input_size) {
        size_t size = (input_len + n) * 2;
        char *p = realloc(input, size);
        if(p == NULL)
            return;
        input = p;
        input_size = size;
    }
    memcpy(input + input_len, s, n);
    input_len += n;
    flush_input();
}

static void reply(void *ctx, const char *s, int n) {
    (void) ctx;
    write(master, (char *) s, n);
}

/* ------------------------------------------------------------------------- */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------- */

static void render() {
    int all = vt.all_dirty;
    if(all)
        gui_fill(win, 0, 0, win->canvas.width, win->canvas.height, gui_terminal_palette[VT_DEF_BG]);
    gui_redraw_t damage = {.full = all};
    for(int y = 0; y < rows; y++) {
        vt_span_t span;
        if(!vt_take_span(&vt, y, &span)) continue;
        gui_redraw_add(&damage, win, (gui_rect_t){PAD + span.first * cw, PAD + y * ch,
                                                 (span.end - span.first) * cw, ch});
        for(int x = span.first; x < span.end; x++) {
            cell_t cell = vt_cell(&vt, x, y);
            if(vt_is_selected(&vt, x, y))
                cell.attr ^= VT_REVERSE;
            gui_terminal_cell(&win->canvas, PAD + x * cw, PAD + y * ch, scale,
                              cell, !vt_is_cursor(&vt, x, y) ?
                              GUI_CURSOR_NONE : focused ? GUI_CURSOR_BLOCK : GUI_CURSOR_OUTLINE);
        }
    }
    int result = 0;
    if(all) result = gui_damage(win, 0, 0, win->canvas.width, win->canvas.height);
    else if(damage.count) result = gui_damage_regions(win, damage.areas, damage.count);
    if(result < 0) vt_mark_all(&vt);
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
/* Selection, clipboard                                                      */
/* ------------------------------------------------------------------------- */

static int selecting;                   // the left button is held
static int mouse_x, mouse_y;            // where, in the window
static unsigned long last_scroll;

static void copy(void) {
    size_t n;
    char *text = vt_selection_text(&vt, &n);
    if(text)
        gui_clipboard_set(text, n);
    free(text);
}

static void type_text(char *text, size_t n) {
    size_t out = 0;
    // As if typed: Enter is CR. No control characters, which could be commands
    // to the program (Ctrl+C, escape sequences)
    for(size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char) text[i];
        if(c == '\n')
            text[out++] = '\r';
        else if((c >= 32 && c != 127) || c == '\t' || c == '\r')
            text[out++] = (char) c;
    }
    vt_set_view(&vt, 0);
    send_input(text, out);
}

static void paste(void) {
    size_t n;
    char *text = gui_clipboard_get(&n);
    if(text)
        type_text(text, n);
    free(text);
}

// The paths of dropped files, as words of a command: each in quotes when it needs them
static void type_paths(const char *paths) {
    for(const char *p = paths; *p; p += strlen(p) + 1) {
        char *word = malloc(strlen(p) * 5 + 3);     // (a ' takes five)
        size_t n = 0;
        if(word == NULL)
            return;
        int plain = p[strspn(p, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/._-+,:@%")] == 0;
        if(!plain)
            word[n++] = '\'';
        for(const char *s = p; *s; s++) {
            if(*s == '\'') {
                memcpy(word + n, "'\"'\"'", 5);
                n += 5;
            } else {
                // A line feed in a name would be Enter
                word[n++] = (unsigned char) *s < 32 || *s == 127 ? '?' : *s;
            }
        }
        if(!plain)
            word[n++] = '\'';
        word[n++] = ' ';
        type_text(word, n);
        free(word);
    }
}

static gui_drag_press_t press;          // on the selection: a click or a drag

static void drag_selection(void) {
    size_t n;
    char *text = vt_selection_text(&vt, &n);
    gui_buffer_t label = {.surface = MX_HANDLE_INVALID};
    if(text) {
        gui_drag_data_t data = {GUI_KIND_TEXT, text, n};
        gui_drag_label(&label, text, n);
        gui_drag_start(win, &data, 1, GUI_DRAG_COPY, &label, GUI_DRAG_LABEL_X, GUI_DRAG_LABEL_Y);
        gui_buffer_free(&label);
    }
    free(text);
}

static void drag_over(const gui_event_t *ev) {
    if(!gui_drag_take(ev, GUI_KIND_FILES, GUI_DRAG_COPY))
        gui_drag_take(ev, GUI_KIND_TEXT, GUI_DRAG_COPY);
}

static void dropped(const gui_event_t *ev) {
    size_t n;
    if(strcmp(ev->text, GUI_KIND_FILES) == 0) {
        char *paths = gui_drop_files();
        if(paths) {
            type_paths(paths);
            gui_drop_finish(GUI_DRAG_COPY);
        }
        free(paths);
        return;
    }
    char *text = gui_drop_read(&n);
    if(text) {
        type_text(text, n);
        // Typed is not kept: the source stays as it is
        gui_drop_finish(GUI_DRAG_COPY);
    }
    free(text);
}

static void edit_command(int id, void *data) {
    (void) data;
    switch(id) {
        case GUI_EDIT_COPY: copy(); break;
        case GUI_EDIT_PASTE: paste(); break;
        case GUI_EDIT_SELECT_ALL: vt_select_all(&vt); break;
    }
}

static void edit_menu(int x, int y) {
    const gui_menu_item_t items[] = {
        {"&Copy", "Ctrl+Shift+C", GUI_EDIT_COPY, vt_has_selection(&vt) ? 0 : GUI_MENU_DISABLED},
        {"&Paste", "Ctrl+Shift+V", GUI_EDIT_PASTE, gui_clipboard_has_text() ? 0 : GUI_MENU_DISABLED},
        GUI_MENU_SEP,
        {"Select &all", NULL, GUI_EDIT_SELECT_ALL, 0},
    };
    gui_menu_open(win, x, y, items, sizeof(items) / sizeof(items[0]), edit_command, NULL);
}

// The cell under the pointer (outside the grid: < 0 or past the end), and
// whether it is over its right half
static void mouse_cell(int *x, int *y, int *right) {
    int px = mouse_x - PAD, py = mouse_y - PAD;
    *x = px < 0 ? -1 : px / cw;
    *y = py < 0 ? -1 : py / ch;
    *right = px >= 0 && px % cw >= cw / 2;
}

static void extend_selection(void) {
    int x, y, right;
    mouse_cell(&x, &y, &right);
    vt_select_extend(&vt, x, y, right);
}

static void mouse_button(gui_event_t *ev) {
    static unsigned long last_click;
    static int clicks, last_x, last_y;
    if(ev->code == BTN_RIGHT && ev->value)
        edit_menu(ev->x, ev->y);
    int clicked = press.armed;
    gui_drag_began(&press, ev);
    if(ev->code != BTN_LEFT)
        return;
    mouse_x = ev->x;
    mouse_y = ev->y;
    selecting = ev->value;
    if(!ev->value) {
        if(clicked)
            vt_select_clear(&vt);       // a click in it, not a drag
        return;
    }
    int x, y, right;
    mouse_cell(&x, &y, &right);
    if((ev->mods & INPUT_MOD_SHIFT) && vt_has_selection(&vt)) {
        vt_select_extend(&vt, x, y, right);
        return;
    }
    unsigned long now = ticks();
    clicks = now - last_click <= GUI_EDIT_DOUBLE_CLICK_MS && x == last_x && y == last_y ? clicks % 3 + 1 : 1;
    last_click = now;
    last_x = x;
    last_y = y;
    if(clicks == 1 && x >= 0 && x < cols && y >= 0 && y < rows && vt_is_selected(&vt, x, y)) {
        press.armed = 1;
        selecting = 0;
        return;
    }
    vt_select_start(&vt, x, y, right, clicks == 3 ? VT_SELECT_LINES :
                    clicks == 2 ? VT_SELECT_WORDS : VT_SELECT_CHARS);
}

// The pointer is held above or below the text: the view follows
static void scroll_selection(void) {
    int up = mouse_y < PAD, down = mouse_y >= PAD + rows * ch;
    if(!selecting || (!up && !down) || ticks() - last_scroll < SCROLL_MS)
        return;
    last_scroll = ticks();
    vt_scroll_view(&vt, up ? 1 : -1);
    extend_selection();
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
    int mods = ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_SHIFT | INPUT_MOD_ALT);
    if((mods == (INPUT_MOD_CTRL | INPUT_MOD_SHIFT) && ev->code == KC_C) ||
       (mods == INPUT_MOD_CTRL && ev->code == KC_INSERT)) {
        copy();
        return;
    }
    if((mods == (INPUT_MOD_CTRL | INPUT_MOD_SHIFT) && ev->code == KC_V) ||
       (mods == INPUT_MOD_SHIFT && ev->code == KC_INSERT)) {
        paste();
        return;
    }
    // The compositor's keymap gave the character (layout, Caps Lock, AltGr): only
    // the keys without one (KEY_*, Enter, Backspace, F1..F12) come from the key code
    char b[8];
    int n = 0;
    if(ev->ch > 0 && ev->ch <= 0x10FFFF && ev->ch != '\n' && ev->ch != '\b') {
        if(ev->mods & INPUT_MOD_ALT)
            b[n++] = 27;
        n += utf8_encode(ev->ch, b + n);
    } else {
        n = keymap_bytes_mods(ev->code, ev->mods, 0, b);
    }
    if(n > 0) {
        vt_set_view(&vt, 0);
        if(b[0] == 3)
            input_off = input_len = 0;  // Ctrl+C also stops a paste under way
        send_input(b, (size_t) n);
    }
}

/* ------------------------------------------------------------------------- */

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
        const char *exec_path = find_program(argv[0], resolved, sizeof(resolved)) ? resolved : argv[0];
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
    ch = 14 * scale;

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
        flush_input();
        scroll_selection();
        if(!win->frame_pending && vt_any_dirty(&vt))
            render();
        struct pollfd pf = { master, POLLIN, 0 };
        if(!gui_pending() && poll(&pf, 1, 10) < 0)
            continue;
        if(pf.revents) {
            long n = read(master, buf, sizeof(buf));
            if(n > 0) {
                vt_feed(&vt, buf, (int) n);
                if(!selecting)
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
                case GUI_BUTTON:
                    mouse_button(&ev);
                    break;
                case GUI_MOTION:
                    if(gui_drag_began(&press, &ev))
                        drag_selection();
                    if(selecting) {
                        mouse_x = ev.x;
                        mouse_y = ev.y;
                        extend_selection();
                    }
                    break;
                case GUI_DRAG_OVER:
                    drag_over(&ev);
                    break;
                case GUI_DROP:
                    dropped(&ev);
                    break;
                case GUI_FOCUS:
                    focused = ev.value;
                    vt_mark_cursor(&vt);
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
