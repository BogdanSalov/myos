#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <termios.h>
#include <vtscreen.h>
#include <keymap.h>
#include <myos.h>

/*
 * editor <file>: a small full-screen text editor
 *
 * In a terminal window (a pty, see term): the whole file on the screen,
 * arrows, Home/End, PageUp/PageDown, Enter, Backspace, Delete, Tab (4 spaces),
 * Ctrl+S saves, Ctrl+Q quits (twice if there are unsaved changes). Uses raw
 * mode (termios), ANSI sequences and the alternate screen, and follows a resize
 * of the window (SIGWINCH).
 *
 * On the console of the kernel (no cursor positioning there): prints the file,
 * then appends the lines typed until an empty line.
 */

typedef struct {
    char *s;
    int len, cap;
} line_t;

static line_t *lines;
static int nlines, cap_lines;
static int cx, cy;              // cursor in the text (byte offset, line)
static int top, left;           // first line and column shown
static int cols = 80, rows = 24;
static int modified, quit_armed;
static char *path;
static char message[80];
static volatile int resized;

static char *out;               // the screen, built then written at once
static int out_len, out_cap;

static void put(const char *s, int n) {
    if(out_len + n > out_cap) {
        int c = (out_len + n) * 2 + 256;
        char *o = realloc(out, c);
        if(o == NULL)
            return;
        out = o;
        out_cap = c;
    }
    memcpy(out + out_len, s, n);
    out_len += n;
}

static void puts_out(const char *s) {
    put(s, strlen(s));
}

static void line_room(line_t *l, int need) {
    if(need + 1 <= l->cap)
        return;
    int c = need * 2 + 16;
    char *s = realloc(l->s, c);
    if(s == NULL) {
        printf("editor: out of memory\n");
        exit(1);
    }
    l->s = s;
    l->cap = c;
}

static void insert_line(int at, const char *s, int len) {
    if(nlines == cap_lines) {
        int c = cap_lines * 2 + 16;
        line_t *n = realloc(lines, c * sizeof(line_t));
        if(n == NULL) {
            printf("editor: out of memory\n");
            exit(1);
        }
        lines = n;
        cap_lines = c;
    }
    for(int i = nlines; i > at; i--)
        lines[i] = lines[i - 1];
    line_t *l = &lines[at];
    memset(l, 0, sizeof(*l));
    line_room(l, len);
    memcpy(l->s, s, len);
    l->len = len;
    l->s[len] = 0;
    nlines++;
}

static void delete_line(int at) {
    free(lines[at].s);
    for(int i = at; i < nlines - 1; i++)
        lines[i] = lines[i + 1];
    nlines--;
}

static void load() {
    FILE *f = fopen(path, "r");
    if(f) {
        long size = fsize(f);
        char *buf = malloc(size + 1);
        long n = buf ? (long) fread(buf, 1, size, f) : 0;
        fclose(f);
        long start = 0;
        for(long i = 0; i < n; i++) {
            if(buf[i] == '\n') {
                int len = (int) (i - start);
                if(len > 0 && buf[i - 1] == '\r')
                    len--;
                insert_line(nlines, buf + start, len);
                start = i + 1;
            }
        }
        if(start < n)
            insert_line(nlines, buf + start, (int) (n - start));
        free(buf);
        snprintf(message, sizeof(message), "%d lines", nlines);
    } else {
        snprintf(message, sizeof(message), "new file");
    }
    if(nlines == 0)
        insert_line(0, "", 0);
}

static int save() {
    FILE *f = fopen(path, "w");
    if(f == NULL) {
        snprintf(message, sizeof(message), "can't write %s", path);
        return -1;
    }
    long bytes = 0;
    for(int i = 0; i < nlines; i++) {
        fwrite(lines[i].s, 1, lines[i].len, f);
        fwrite("\n", 1, 1, f);
        bytes += lines[i].len + 1;
    }
    fclose(f);
    modified = 0;
    snprintf(message, sizeof(message), "saved: %d lines, %ld bytes", nlines, bytes);
    return 0;
}

/* ------------------------------------------------------------------------- */

/* The VT advances once per code point. Keep file offsets in bytes, but
 * clip lines, move vertically and place the cursor in terminal cells. */
static int advance_cells(const char *s, int bytes, int cells) {
    int offset = 0;
    while(offset < bytes && cells-- > 0) {
        int n;
        utf8_decode(s + offset, bytes - offset, &n);
        offset += n;
    }
    return offset;
}

static int cell_count(const char *s, int bytes) {
    int cells = 0;
    for(int offset = 0; offset < bytes; cells++)
        offset += advance_cells(s + offset, bytes - offset, 1);
    return cells;
}

static int previous_char(const char *s, int end) {
    int start = end - 1;
    while(start > 0 && end - start < 4 && (s[start] & 0xc0) == 0x80)
        start--;
    return advance_cells(s + start, end - start, 1) == end - start ? start : end - 1;
}

static void draw() {
    tty_size(1, &cols, &rows);
    int text_rows = rows - 1;
    if(text_rows < 1)
        text_rows = 1;
    // Keep the cursor on the screen
    if(cy < top)
        top = cy;
    if(cy >= top + text_rows)
        top = cy - text_rows + 1;
    int column = cell_count(lines[cy].s, cx);
    if(column < left)
        left = column;
    if(column >= left + cols)
        left = column - cols + 1;
    out_len = 0;
    puts_out("\x1b[?25l\x1b[H");
    for(int y = 0; y < text_rows; y++) {
        int i = top + y;
        if(i < nlines) {
            line_t *l = &lines[i];
            int start = advance_cells(l->s, l->len, left);
            put(l->s + start, advance_cells(l->s + start, l->len - start, cols));
        } else {
            puts_out("\x1b[34m~\x1b[0m");
        }
        puts_out("\x1b[K\r\n");
    }
    // Status line
    char st[256], pos[64];
    snprintf(st, sizeof(st), " %s%s  %s", path, modified ? " [changed]" : "", message);
    snprintf(pos, sizeof(pos), "Ln %d, Col %d  ^S save ^Q quit ", cy + 1, column + 1);
    int pl = strlen(pos);
    int bytes = advance_cells(st, strlen(st), cols - pl);
    int sl = cell_count(st, bytes);
    puts_out("\x1b[7m");
    put(st, bytes);
    for(int i = sl; i < cols - pl; i++)
        put(" ", 1);
    if(pl <= cols)
        put(pos, pl);
    puts_out("\x1b[0m");
    char c[40];      // two ints of up to 11 characters each
    snprintf(c, sizeof(c), "\x1b[%d;%dH\x1b[?25h", cy - top + 1, column - left + 1);
    puts_out(c);
    write(1, out, out_len);
}

static void move_vertical(int row) {
    int column = cell_count(lines[cy].s, cx);
    cy = row;
    cx = advance_cells(lines[cy].s, lines[cy].len, column);
}

// Inserts a character (a code point, stored as UTF-8)
static void insert_char(uint32_t c) {
    char u[4];
    int n = keymap_utf8(c, u);
    if(n == 0)
        return;
    line_t *l = &lines[cy];
    line_room(l, l->len + n);
    memmove(l->s + cx + n, l->s + cx, l->len - cx + 1);
    memcpy(l->s + cx, u, n);
    cx += n;
    l->len += n;
    modified = 1;
}

static void key(int c) {
    int page = rows - 2 > 1 ? rows - 2 : 1;
    if(c != 17)
        quit_armed = 0;
    switch(c) {
        case KEY_UP: if(cy > 0) move_vertical(cy - 1); break;
        case KEY_DOWN: if(cy < nlines - 1) move_vertical(cy + 1); break;
        case KEY_LEFT:
            if(cx > 0) cx = previous_char(lines[cy].s, cx);
            else if(cy > 0) { cy--; cx = lines[cy].len; }
            break;
        case KEY_RIGHT:
            if(cx < lines[cy].len)
                cx += advance_cells(lines[cy].s + cx, lines[cy].len - cx, 1);
            else if(cy < nlines - 1) { cy++; cx = 0; }
            break;
        case KEY_HOME: case 1: cx = 0; break;
        case KEY_END: case 5: cx = lines[cy].len; break;
        case KEY_PGUP: move_vertical(cy > page ? cy - page : 0); break;
        case KEY_PGDN: move_vertical(cy + page < nlines ? cy + page : nlines - 1); break;
        case '\n': {
            line_t *l = &lines[cy];
            insert_line(cy + 1, lines[cy].s + cx, l->len - cx);
            lines[cy].len = cx;
            lines[cy].s[cx] = 0;
            cy++;
            cx = 0;
            modified = 1;
            break;
        }
        case '\b':
            if(cx > 0) {
                line_t *l = &lines[cy];
                int start = previous_char(l->s, cx);
                memmove(l->s + start, l->s + cx, l->len - cx + 1);
                l->len -= cx - start;
                cx = start;
                modified = 1;
            } else if(cy > 0) {
                line_t *p = &lines[cy - 1], *l = &lines[cy];
                cx = p->len;
                line_room(p, p->len + l->len);
                memcpy(p->s + p->len, l->s, l->len + 1);
                p->len += l->len;
                delete_line(cy);
                cy--;
                modified = 1;
            }
            break;
        case KEY_DELETE:
            if(cx < lines[cy].len) {
                line_t *l = &lines[cy];
                int n = advance_cells(l->s + cx, l->len - cx, 1);
                memmove(l->s + cx, l->s + cx + n, l->len - cx - n + 1);
                l->len -= n;
                modified = 1;
            } else if(cy < nlines - 1) {
                line_t *l = &lines[cy], *n = &lines[cy + 1];
                line_room(l, l->len + n->len);
                memcpy(l->s + l->len, n->s, n->len + 1);
                l->len += n->len;
                delete_line(cy + 1);
                modified = 1;
            }
            break;
        case '\t':
            for(int i = 0; i < 4; i++)
                insert_char(' ');
            break;
        case 19:        // Ctrl+S
            save();
            break;
        default:
            if(keymap_is_text((uint32_t) c))
                insert_char((uint32_t) c);
    }
}

static void on_winch(int sig) {
    (void) sig;
    resized = 1;
}

static int full_screen() {
    struct termios saved;
    if(tty_raw(0, &saved) < 0)
        return -1;
    signal(SIGWINCH, on_winch);
    write(1, "\x1b[?1049h", 8);       // the alternate screen: the shell's text comes back
    load();
    while(1) {
        draw();
        message[0] = 0;
        int c = tty_readkey(0, -1);
        if(c < 0 && (errno == EINTR || errno == EAGAIN))
            continue;           // a resize: drawn again
        if(c < 0)
            break;              // the window closed
        if(c == 17) {           // Ctrl+Q
            if(!modified || quit_armed)
                break;
            quit_armed = 1;
            snprintf(message, sizeof(message), "unsaved changes: Ctrl+Q again to quit, Ctrl+S to save");
            continue;
        }
        key(c);
    }
    write(1, "\x1b[?1049l", 8);
    tcsetattr(0, TCSANOW, &saved);
    return 0;
}

/* ------------------------------------------------------------------------- */

static int line_mode() {
    FILE *f = fopen(path, "a+");     // created if needed, writes go at the end
    if(f == NULL) {
        printf("cannot open %s\n", path);
        return 1;
    }
    printf("--- %s (%d bytes) ---\n", path, (int) fsize(f));
    char *line = (char *) malloc(256);
    if(line == NULL)
        return 1;
    int n = 0;
    while(fgets(line, 256, f)) {
        printf("%s", line);
        n++;
    }
    printf("--- %d lines. Type lines to append, empty line to quit ---\n", n);
    while(1) {
        scanf("%s", line);
        if(line[0] == 0)
            break;
        fputs(line, f);
        fputs("\n", f);
    }
    fclose(f);
    free(line);
    return 0;
}

int main(int argc, char **argv) {
    if(argc < 2) {
        printf("usage: editor <file>\n");
        return 1;
    }
    path = argv[1];
    if(full_screen() == 0)
        return 0;
    return line_mode();
}
