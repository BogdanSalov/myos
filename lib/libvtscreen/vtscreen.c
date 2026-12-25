/*
 * A VT100 / ANSI terminal screen with UTF-8 and scrollback, without the drawing
 * (lib/libvtscreen/include/vtscreen.h). Shared by term (a window) and consoled (the consoles).
 */

#include <types.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <vtscreen.h>

enum { S_NORMAL, S_ESC, S_CSI, S_OSC, S_OSC_ESC, S_CHARSET };

#define REPLACEMENT 0xFFFD

/* ------------------------------------------------------------------------- */
/* UTF-8                                                                     */
/* ------------------------------------------------------------------------- */

uint32_t utf8_decode(const char *s, int n, int *len) {
    const uint8_t *u = (const uint8_t *) s;
    *len = 1;
    if(n <= 0)
        return REPLACEMENT;
    if(u[0] < 0x80)
        return u[0];
    int k;
    uint32_t c, min;
    if(u[0] >= 0xC2 && u[0] <= 0xDF) { k = 1; c = u[0] & 0x1F; min = 0x80; }
    else if(u[0] >= 0xE0 && u[0] <= 0xEF) { k = 2; c = u[0] & 0x0F; min = 0x800; }
    else if(u[0] >= 0xF0 && u[0] <= 0xF4) { k = 3; c = u[0] & 0x07; min = 0x10000; }
    else return REPLACEMENT;
    for(int i = 1; i <= k; i++) {
        if(i >= n || (u[i] & 0xC0) != 0x80)
            return REPLACEMENT;     // only the bad byte is skipped
        c = (c << 6) | (u[i] & 0x3F);
    }
    *len = k + 1;
    if(c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
        return REPLACEMENT;
    return c;
}

int utf8_encode(uint32_t c, char *out) {
    if(c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
        c = REPLACEMENT;
    if(c < 0x80) {
        out[0] = (char) c;
        return 1;
    }
    if(c < 0x800) {
        out[0] = (char) (0xC0 | (c >> 6));
        out[1] = (char) (0x80 | (c & 0x3F));
        return 2;
    }
    if(c < 0x10000) {
        out[0] = (char) (0xE0 | (c >> 12));
        out[1] = (char) (0x80 | ((c >> 6) & 0x3F));
        out[2] = (char) (0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char) (0xF0 | (c >> 18));
    out[1] = (char) (0x80 | ((c >> 12) & 0x3F));
    out[2] = (char) (0x80 | ((c >> 6) & 0x3F));
    out[3] = (char) (0x80 | (c & 0x3F));
    return 4;
}

/* ------------------------------------------------------------------------- */
/* Screen                                                                    */
/* ------------------------------------------------------------------------- */

static const vt_cell_t default_blank = {' ', VT_DEF_FG, VT_DEF_BG, 0, 0};

static vt_cell_t blank(vtscreen_t *vt) {
    vt_cell_t c = {' ', vt->cur_fg, vt->cur_bg, 0, 0};
    if(vt->cur_attr & VT_REVERSE) {
        c.fg = VT_DEF_FG;
        c.bg = VT_DEF_BG;
    }
    return c;
}

static vt_cell_t *at(vtscreen_t *vt, int x, int y) {
    return &vt->screen[y * vt->cols + x];
}

// Row y of the screen changed: row y + view of the view
static void mark_span(vtscreen_t *vt, int y, int first, int end) {
    y += vt->view;
    if(y < 0 || y >= vt->rows || end <= first) return;
    vt_span_t *s = &vt->dirty[y];
    if(!s->end || first < s->first) s->first = first;
    if(end > s->end) s->end = end;
}

void vt_mark_row(vtscreen_t *vt, int y) {
    mark_span(vt, y, 0, vt->cols);
}

void vt_mark_cursor(vtscreen_t *vt) {
    if(!vt->view && vt->cursor_on) mark_span(vt, vt->cy, vt->cx, vt->cx + 1);
}

void vt_mark_all(vtscreen_t *vt) {
    vt->all_dirty = 1;
}

static int pos_cmp(vt_pos_t a, vt_pos_t b) {
    if(a.line != b.line)
        return a.line < b.line ? -1 : 1;
    return a.col < b.col ? -1 : a.col > b.col;
}

// The rows of lines a..b are drawn again
static void mark_lines(vtscreen_t *vt, int64_t a, int64_t b) {
    int64_t top = vt->first_line - vt->view;
    if(a < top) a = top;
    if(b >= top + vt->rows) b = top + vt->rows - 1;
    for(; a <= b; a++)
        vt_mark_row(vt, (int) (a - vt->first_line));
}

void vt_select_clear(vtscreen_t *vt) {
    if(vt->sel_mode == VT_SELECT_NONE)
        return;
    vt->sel_mode = VT_SELECT_NONE;
    mark_lines(vt, vt->sel_start.line, vt->sel_end.line);
}

// Cells [x0, x1) of screen rows y0..y1 get other text: a selection there ends
static void touch(vtscreen_t *vt, int x0, int y0, int x1, int y1) {
    if(vt->sel_mode == VT_SELECT_NONE)
        return;
    vt_pos_t a = {vt->first_line + y0, x0}, b = {vt->first_line + y1, x1};
    if(pos_cmp(a, vt->sel_end) < 0 && pos_cmp(vt->sel_start, b) < 0)
        vt_select_clear(vt);
}

static void clear_cells(vtscreen_t *vt, int x0, int y0, int x1, int y1) {   // [x0, x1) of rows y0..y1
    vt_cell_t b = blank(vt);
    touch(vt, x0, y0, x1, y1);
    for(int y = y0; y <= y1; y++) {
        for(int x = x0; x < x1; x++)
            *at(vt, x, y) = b;
        mark_span(vt, y, x0, x1);
    }
}

static void history_push(vtscreen_t *vt, vt_cell_t *line) {
    vt->first_line++;
    if(vt->sel_mode && vt->sel_start.line < vt->first_line - (vt->hist_len < vt->hist_max ? vt->hist_len + 1 : vt->hist_max))
        vt_select_clear(vt);    // its first line is forgotten
    if(vt->hist == NULL)
        return;
    int i = (vt->hist_start + vt->hist_len) % vt->hist_max;
    if(vt->hist_len == vt->hist_max)
        vt->hist_start = (vt->hist_start + 1) % vt->hist_max;
    else
        vt->hist_len++;
    for(int x = 0; x < vt->hist_cols; x++)
        vt->hist[i * vt->hist_cols + x] = x < vt->cols ? line[x] : default_blank;
    if(vt->view > 0) {
        if(vt->view < vt->hist_len)
            vt->view++;     // keep looking at the same lines
        vt->all_dirty = 1;
    }
}

// Lines top..bottom move up by n, new blank lines at the bottom. Lines leaving
// the whole main screen go to the scrollback (keep: not for deleted lines)
static void scroll_up_keep(vtscreen_t *vt, int n, int keep) {
    if(n > vt->bottom - vt->top + 1)
        n = vt->bottom - vt->top + 1;
    if(keep && vt->top == 0 && vt->bottom == vt->rows - 1 && vt->alt_saved == NULL)
        for(int i = 0; i < n; i++)
            history_push(vt, at(vt, 0, i));
    else
        touch(vt, 0, vt->top, vt->cols, vt->bottom);
    for(int y = vt->top; y <= vt->bottom - n; y++)
        memcpy(at(vt, 0, y), at(vt, 0, y + n), vt->cols * sizeof(vt_cell_t));
    clear_cells(vt, 0, vt->bottom - n + 1, vt->cols, vt->bottom);
    for(int y = vt->top; y <= vt->bottom; y++)
        vt_mark_row(vt, y);
}

static void scroll_up(vtscreen_t *vt, int n) {
    scroll_up_keep(vt, n, 1);
}

static void scroll_down(vtscreen_t *vt, int n) {
    if(n > vt->bottom - vt->top + 1)
        n = vt->bottom - vt->top + 1;
    touch(vt, 0, vt->top, vt->cols, vt->bottom);
    for(int y = vt->bottom; y >= vt->top + n; y--)
        memcpy(at(vt, 0, y), at(vt, 0, y - n), vt->cols * sizeof(vt_cell_t));
    clear_cells(vt, 0, vt->top, vt->cols, vt->top + n - 1);
    for(int y = vt->top; y <= vt->bottom; y++)
        vt_mark_row(vt, y);
}

static void line_feed(vtscreen_t *vt) {
    if(vt->cy == vt->bottom)
        scroll_up(vt, 1);
    else if(vt->cy < vt->rows - 1)
        vt->cy++;
}

static void put_char(vtscreen_t *vt, uint32_t c) {
    if(vt->wrap_pending) {
        at(vt, vt->cols - 1, vt->cy)->attr |= VT_WRAPPED;
        vt->cx = 0;
        line_feed(vt);
        vt->wrap_pending = 0;
    }
    touch(vt, vt->cx, vt->cy, vt->cx + 1, vt->cy);
    vt_cell_t *p = at(vt, vt->cx, vt->cy);
    p->ch = c;
    p->fg = vt->cur_fg;
    p->bg = vt->cur_bg;
    p->attr = vt->cur_attr;
    if((vt->cur_attr & VT_BOLD) && p->fg < 8)
        p->fg += 8;
    mark_span(vt, vt->cy, vt->cx, vt->cx + 1);
    if(vt->cx == vt->cols - 1)
        vt->wrap_pending = 1;
    else
        vt->cx++;
}

static void move_to(vtscreen_t *vt, int x, int y) {
    vt->cx = x < 0 ? 0 : x >= vt->cols ? vt->cols - 1 : x;
    vt->cy = y < 0 ? 0 : y >= vt->rows ? vt->rows - 1 : y;
    vt->wrap_pending = 0;
}

void vt_reset(vtscreen_t *vt) {
    vt->cur_fg = VT_DEF_FG;
    vt->cur_bg = VT_DEF_BG;
    vt->cur_attr = 0;
    vt->top = 0;
    vt->bottom = vt->rows - 1;
    vt->cursor_on = 1;
    vt->state = S_NORMAL;
    vt->utf8_left = 0;
    clear_cells(vt, 0, 0, vt->cols, vt->rows - 1);
    move_to(vt, 0, 0);
}

/* ------------------------------------------------------------------------- */
/* Escape sequences                                                          */
/* ------------------------------------------------------------------------- */

static void reply(vtscreen_t *vt, const char *s) {
    if(vt->reply)
        vt->reply(vt->ctx, s, strlen((char *) s));
}

static void alt_screen(vtscreen_t *vt, int on) {
    if(on != (vt->alt_saved != NULL))
        vt_select_clear(vt);
    int size = vt->rows * vt->cols * sizeof(vt_cell_t);
    if(on && vt->alt_saved == NULL) {
        vt->alt_saved = malloc(size);
        if(vt->alt_saved == NULL)
            return;
        memcpy(vt->alt_saved, vt->screen, size);
        vt->alt_cx = vt->cx;
        vt->alt_cy = vt->cy;
        clear_cells(vt, 0, 0, vt->cols, vt->rows - 1);
    } else if(!on && vt->alt_saved) {
        memcpy(vt->screen, vt->alt_saved, size);
        free(vt->alt_saved);
        vt->alt_saved = NULL;
        move_to(vt, vt->alt_cx, vt->alt_cy);
        vt->all_dirty = 1;
    }
}

static void set_mode(vtscreen_t *vt, int on) {
    for(int i = 0; i < vt->nparams; i++) {
        if(!vt->private_mode)
            continue;
        switch(vt->params[i]) {
            case 25: vt->cursor_on = on; break;
            case 47: case 1047: case 1049: alt_screen(vt, on); break;
        }
    }
}

// The nearest of the 16 colors for an RGB color
static int nearest16(int r, int g, int b) {
    static const uint8_t pal[16][3] = {
        {0, 0, 0}, {205, 0, 0}, {0, 205, 0}, {205, 205, 0}, {0, 0, 238}, {205, 0, 205}, {0, 205, 205}, {229, 229, 229},
        {127, 127, 127}, {255, 0, 0}, {0, 255, 0}, {255, 255, 0}, {92, 92, 255}, {255, 0, 255}, {0, 255, 255}, {255, 255, 255},
    };
    int best = 0, bd = 1 << 30;
    for(int i = 0; i < 16; i++) {
        int dr = r - pal[i][0], dg = g - pal[i][1], db = b - pal[i][2];
        int d = dr * dr + dg * dg + db * db;
        if(d < bd) {
            bd = d;
            best = i;
        }
    }
    return best;
}

// A color of the 256 palette to one of the 16
static int color256(int n) {
    if(n < 16)
        return n;
    if(n >= 232) {
        int v = 8 + (n - 232) * 10;
        return nearest16(v, v, v);
    }
    n -= 16;
    static const int lv[6] = {0, 95, 135, 175, 215, 255};
    return nearest16(lv[n / 36], lv[(n / 6) % 6], lv[n % 6]);
}

static void sgr(vtscreen_t *vt) {
    if(vt->nparams == 0) {
        vt->nparams = 1;
        vt->params[0] = 0;
    }
    int *params = vt->params, nparams = vt->nparams;
    for(int i = 0; i < nparams; i++) {
        int p = params[i];
        if(p == 0) {
            vt->cur_fg = VT_DEF_FG;
            vt->cur_bg = VT_DEF_BG;
            vt->cur_attr = 0;
        } else if(p == 1) {
            vt->cur_attr |= VT_BOLD;
        } else if(p == 4) {
            vt->cur_attr |= VT_UNDERLINE;
        } else if(p == 7) {
            vt->cur_attr |= VT_REVERSE;
        } else if(p == 22) {
            vt->cur_attr &= ~VT_BOLD;
        } else if(p == 24) {
            vt->cur_attr &= ~VT_UNDERLINE;
        } else if(p == 27) {
            vt->cur_attr &= ~VT_REVERSE;
        } else if(p >= 30 && p <= 37) {
            vt->cur_fg = p - 30;
        } else if(p == 39) {
            vt->cur_fg = VT_DEF_FG;
        } else if(p >= 40 && p <= 47) {
            vt->cur_bg = p - 40;
        } else if(p == 49) {
            vt->cur_bg = VT_DEF_BG;
        } else if(p >= 90 && p <= 97) {
            vt->cur_fg = p - 90 + 8;
        } else if(p >= 100 && p <= 107) {
            vt->cur_bg = p - 100 + 8;
        } else if((p == 38 || p == 48) && i + 1 < nparams) {
            // 256 colors and RGB: to the nearest of the 16
            int c = -1;
            if(params[i + 1] == 5 && i + 2 < nparams) {
                c = color256(params[i + 2]);
                i += 2;
            } else if(params[i + 1] == 2 && i + 4 < nparams) {
                c = nearest16(params[i + 2], params[i + 3], params[i + 4]);
                i += 4;
            }
            if(c >= 0) {
                if(p == 38) vt->cur_fg = c;
                else vt->cur_bg = c;
            }
        }
    }
}

static int arg(vtscreen_t *vt, int i, int def) {
    return (i < vt->nparams && vt->params[i] > 0) ? vt->params[i] : def;
}

static void csi(vtscreen_t *vt, char c) {
    int n = arg(vt, 0, 1);
    int cx = vt->cx, cy = vt->cy, cols = vt->cols, rows = vt->rows;
    switch(c) {
        case 'A': move_to(vt, cx, cy - n < vt->top && cy >= vt->top ? vt->top : cy - n); break;
        case 'B': case 'e': move_to(vt, cx, cy + n > vt->bottom && cy <= vt->bottom ? vt->bottom : cy + n); break;
        case 'C': case 'a': move_to(vt, cx + n, cy); break;
        case 'D': move_to(vt, cx - n, cy); break;
        case 'E': move_to(vt, 0, cy + n); break;
        case 'F': move_to(vt, 0, cy - n); break;
        case 'G': case '`': move_to(vt, n - 1, cy); break;
        case 'd': move_to(vt, cx, n - 1); break;
        case 'H': case 'f': move_to(vt, arg(vt, 1, 1) - 1, arg(vt, 0, 1) - 1); break;
        case 'J': {
            int m = vt->nparams ? vt->params[0] : 0;
            if(m == 0) {
                clear_cells(vt, cx, cy, cols, cy);
                if(cy + 1 < rows)
                    clear_cells(vt, 0, cy + 1, cols, rows - 1);
            } else if(m == 1) {
                if(cy > 0)
                    clear_cells(vt, 0, 0, cols, cy - 1);
                clear_cells(vt, 0, cy, cx + 1, cy);
            } else {
                clear_cells(vt, 0, 0, cols, rows - 1);
            }
            break;
        }
        case 'K': {
            int m = vt->nparams ? vt->params[0] : 0;
            if(m == 0)
                clear_cells(vt, cx, cy, cols, cy);
            else if(m == 1)
                clear_cells(vt, 0, cy, cx + 1, cy);
            else
                clear_cells(vt, 0, cy, cols, cy);
            break;
        }
        case 'X': clear_cells(vt, cx, cy, cx + n > cols ? cols : cx + n, cy); break;
        case 'P': {         // delete characters
            if(n > cols - cx) n = cols - cx;
            mark_span(vt, cy, cx, cols);
            touch(vt, cx, cy, cols, cy);
            memmove(at(vt, cx, cy), at(vt, cx + n, cy), (cols - cx - n) * sizeof(vt_cell_t));
            clear_cells(vt, cols - n, cy, cols, cy);
            break;
        }
        case '@': {         // insert blanks
            if(n > cols - cx) n = cols - cx;
            mark_span(vt, cy, cx, cols);
            touch(vt, cx, cy, cols, cy);
            memmove(at(vt, cx + n, cy), at(vt, cx, cy), (cols - cx - n) * sizeof(vt_cell_t));
            clear_cells(vt, cx, cy, cx + n, cy);
            break;
        }
        case 'L': case 'M': {   // insert / delete lines (inside the scroll region)
            if(cy < vt->top || cy > vt->bottom)
                break;
            int t = vt->top;
            vt->top = cy;
            if(c == 'L')
                scroll_down(vt, n);
            else
                scroll_up_keep(vt, n, 0);  // lines deleted inside the screen are not history
            vt->top = t;
            move_to(vt, 0, cy);
            break;
        }
        case 'S': scroll_up(vt, n); break;
        case 'T': scroll_down(vt, n); break;
        case 'r': {
            int t = arg(vt, 0, 1) - 1, b = arg(vt, 1, rows) - 1;
            if(t < b && b < rows) {
                vt->top = t;
                vt->bottom = b;
                move_to(vt, 0, 0);
            }
            break;
        }
        case 's': vt->saved_cx = cx; vt->saved_cy = cy; break;
        case 'u': move_to(vt, vt->saved_cx, vt->saved_cy); break;
        case 'm': sgr(vt); break;
        case 'h': set_mode(vt, 1); break;
        case 'l': set_mode(vt, 0); break;
        case 'n':
            if(vt->params[0] == 6) {
                char b[32];
                snprintf(b, sizeof(b), "\x1b[%d;%dR", cy + 1, cx + 1);
                reply(vt, b);
            } else if(vt->params[0] == 5) {
                reply(vt, "\x1b[0n");
            }
            break;
        case 'c':
            if(!vt->private_mode)
                reply(vt, "\x1b[?1;2c");    // a VT100 with advanced video
            break;
    }
}

static void control(vtscreen_t *vt, uint8_t c) {
    switch(c) {
        case 27: vt->state = S_ESC; return;
        case '\r': vt->cx = 0; vt->wrap_pending = 0; return;
        case '\n': case 11: case 12: line_feed(vt); vt->wrap_pending = 0; return;
        case '\b':
            if(vt->wrap_pending) vt->wrap_pending = 0;
            else if(vt->cx > 0) vt->cx--;
            return;
        case '\t': {
            int x = (vt->cx / 8 + 1) * 8;
            move_to(vt, x >= vt->cols ? vt->cols - 1 : x, vt->cy);
            return;
        }
    }
}

static void feed_byte(vtscreen_t *vt, uint8_t c) {
    switch(vt->state) {
        case S_ESC:
            vt->state = S_NORMAL;
            switch(c) {
                case '[':
                    vt->state = S_CSI;
                    vt->nparams = 0;
                    vt->private_mode = 0;
                    memset(vt->params, 0, sizeof(vt->params));
                    return;
                case ']': vt->state = S_OSC; return;
                case '(': case ')': vt->state = S_CHARSET; return;
                case '7': vt->saved_cx = vt->cx; vt->saved_cy = vt->cy; return;
                case '8': move_to(vt, vt->saved_cx, vt->saved_cy); return;
                case 'D': line_feed(vt); return;
                case 'E': vt->cx = 0; line_feed(vt); return;
                case 'M':
                    if(vt->cy == vt->top) scroll_down(vt, 1);
                    else if(vt->cy > 0) vt->cy--;
                    return;
                case 'c': vt_reset(vt); return;
            }
            return;
        case S_CHARSET:
            vt->state = S_NORMAL;
            return;
        case S_OSC:         // a title or similar: ignored up to BEL or ESC backslash
            if(c == 7)
                vt->state = S_NORMAL;
            else if(c == 27)
                vt->state = S_OSC_ESC;
            return;
        case S_OSC_ESC:
            vt->state = c == '\\' ? S_NORMAL : S_OSC;
            return;
        case S_CSI:
            if(c >= '0' && c <= '9') {
                if(vt->nparams == 0)
                    vt->nparams = 1;
                int *p = &vt->params[vt->nparams - 1];
                if(*p < 10000)
                    *p = *p * 10 + (c - '0');
            } else if(c == ';' || c == ':') {
                if(vt->nparams == 0)
                    vt->nparams = 1;
                if(vt->nparams < VT_MAX_PARAMS)
                    vt->nparams++;
            } else if(c == '?' || c == '>' || c == '=') {
                vt->private_mode = 1;
            } else if(c >= 0x40 && c <= 0x7E) {
                vt->state = S_NORMAL;
                csi(vt, (char) c);
            } else if(c == 27) {
                vt->state = S_ESC;
            } else if(c < 32) {
                control(vt, c);     // controls work inside a sequence too
            }
            return;
    }
    // UTF-8: a sequence cut by another byte shows as U+FFFD
    if(vt->utf8_left > 0) {
        if((c & 0xC0) == 0x80) {
            vt->utf8_cp = (vt->utf8_cp << 6) | (c & 0x3F);
            if(--vt->utf8_left == 0) {
                uint32_t cp = vt->utf8_cp;
                if(cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                    cp = REPLACEMENT;
                put_char(vt, cp);
            }
            return;
        }
        vt->utf8_left = 0;
        put_char(vt, REPLACEMENT);
    }
    if(c < 32) {
        control(vt, c);
        return;
    }
    if(c == 127)
        return;
    if(c < 0x80) {
        put_char(vt, c);
    } else if(c >= 0xC2 && c <= 0xDF) {
        vt->utf8_cp = c & 0x1F;
        vt->utf8_left = 1;
    } else if(c >= 0xE0 && c <= 0xEF) {
        vt->utf8_cp = c & 0x0F;
        vt->utf8_left = 2;
    } else if(c >= 0xF0 && c <= 0xF4) {
        vt->utf8_cp = c & 0x07;
        vt->utf8_left = 3;
    } else {
        put_char(vt, REPLACEMENT);
    }
}

void vt_feed(vtscreen_t *vt, const void *buf, int n) {
    const uint8_t *b = buf;
    vt_mark_cursor(vt);
    for(int i = 0; i < n; i++)
        feed_byte(vt, b[i]);
    vt_mark_cursor(vt);
}

/* ------------------------------------------------------------------------- */
/* Size, view                                                                */
/* ------------------------------------------------------------------------- */

int vt_init(vtscreen_t *vt, int cols, int rows, int history) {
    memset(vt, 0, sizeof(*vt));
    vt->cur_fg = VT_DEF_FG;
    vt->cur_bg = VT_DEF_BG;
    vt->cursor_on = 1;
    if(history > 0) {
        vt->hist_cols = cols > 160 ? cols : 160;
        vt->hist_max = history;
        vt->hist = malloc(history * vt->hist_cols * sizeof(vt_cell_t));
        if(vt->hist == NULL)
            vt->hist_max = 0;
    }
    if(vt_resize(vt, cols, rows) < 0) {
        vt_free(vt);
        return -1;
    }
    vt_reset(vt);
    return 0;
}

void vt_free(vtscreen_t *vt) {
    free(vt->screen);
    free(vt->alt_saved);
    free(vt->hist);
    free(vt->dirty);
    vt->screen = vt->alt_saved = vt->hist = NULL;
    vt->dirty = NULL;
}

int vt_resize(vtscreen_t *vt, int c, int r) {
    if(c < 2) c = 2;
    if(r < 1) r = 1;
    if(c == vt->cols && r == vt->rows && vt->screen)
        return 0;
    vt_cell_t *s = malloc(c * r * sizeof(vt_cell_t));
    vt_span_t *d = calloc(r, sizeof(*d));
    if(s == NULL || d == NULL) {
        free(s);
        free(d);
        return -1;
    }
    vt_select_clear(vt);
    if(vt->alt_saved)
        alt_screen(vt, 0);
    for(int i = 0; i < c * r; i++)
        s[i] = default_blank;
    if(vt->screen) {
        // Keep the bottom of the old screen (where the cursor is)
        int skip = vt->cy + 1 > r ? vt->cy + 1 - r : 0;
        for(int y = 0; y + skip < vt->rows && y < r; y++)
            for(int x = 0; x < vt->cols && x < c; x++)
                s[y * c + x] = vt->screen[(y + skip) * vt->cols + x];
        for(int i = 0; i < skip; i++)
            history_push(vt, at(vt, 0, i));
        vt->cy -= skip;
        free(vt->screen);
    }
    free(vt->dirty);
    vt->screen = s;
    vt->dirty = d;
    vt->cols = c;
    vt->rows = r;
    vt->top = 0;
    vt->bottom = r - 1;
    vt->view = 0;
    move_to(vt, vt->cx, vt->cy);
    vt->all_dirty = 1;
    return 0;
}

// The cell at x of a line; blank where there is none
static vt_cell_t line_cell(const vtscreen_t *vt, int64_t line, int x) {
    int64_t y = line - vt->first_line;      // < 0: a scrollback line
    if(x < 0 || x >= vt->cols || y >= vt->rows)
        return default_blank;
    if(y < 0) {
        if(-y > vt->hist_len || x >= vt->hist_cols)
            return default_blank;
        int i = (vt->hist_start + vt->hist_len + (int) y) % vt->hist_max;
        return vt->hist[i * vt->hist_cols + x];
    }
    return vt->screen[y * vt->cols + x];
}

vt_cell_t vt_cell(vtscreen_t *vt, int x, int y) {
    if(y < 0 || y >= vt->rows)
        return default_blank;
    return line_cell(vt, vt->first_line - vt->view + y, x);
}

int vt_is_cursor(vtscreen_t *vt, int x, int y) {
    return vt->view == 0 && vt->cursor_on && y == vt->cy && x == vt->cx;
}

int vt_take_span(vtscreen_t *vt, int y, vt_span_t *span) {
    if(y < 0 || y >= vt->rows) return 0;
    *span = vt->all_dirty ? (vt_span_t){0, vt->cols} : vt->dirty[y];
    vt->dirty[y] = (vt_span_t){0};
    if(y == vt->rows - 1) vt->all_dirty = 0;
    return span->end > span->first;
}

int vt_row_dirty(vtscreen_t *vt, int y) {
    vt_span_t span;
    return vt_take_span(vt, y, &span);
}

int vt_any_dirty(vtscreen_t *vt) {
    if(vt->all_dirty)
        return 1;
    for(int y = 0; y < vt->rows; y++)
        if(vt->dirty[y].end)
            return 1;
    return 0;
}

void vt_set_view(vtscreen_t *vt, int v) {
    if(v < 0) v = 0;
    if(v > vt->hist_len) v = vt->hist_len;
    if(v != vt->view) {
        vt->view = v;
        vt->all_dirty = 1;
    }
}

void vt_scroll_view(vtscreen_t *vt, int delta) {
    vt_set_view(vt, vt->view + delta);
}

/* ------------------------------------------------------------------------- */
/* Selection                                                                 */
/* ------------------------------------------------------------------------- */

static int line_wraps(const vtscreen_t *vt, int64_t line) {
    return line_cell(vt, line, vt->cols - 1).attr & VT_WRAPPED;
}

// What a double click takes together: letters and what paths, addresses and
// options are made of
static int word_char(uint32_t c) {
    return c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c && strchr("_-./~:@%+=?&#", (int) c));
}

// The piece of text at a place that sel_mode selects at once
static void unit_at(vtscreen_t *vt, int x, int y, int right, vt_pos_t *from, vt_pos_t *to) {
    int64_t line = vt->first_line - vt->view + y;
    int64_t oldest = vt->first_line - vt->hist_len, newest = vt->first_line + vt->rows - 1;
    if(line < oldest) { line = oldest; x = right = 0; }
    if(line > newest) { line = newest; x = vt->cols; }
    if(x < 0) x = right = 0;
    if(x >= vt->cols) { x = vt->cols - 1; right = 1; }
    *from = *to = (vt_pos_t) {line, x + (right != 0)};
    if(vt->sel_mode == VT_SELECT_LINES) {
        while(from->line > oldest && line_wraps(vt, from->line - 1)) from->line--;
        while(to->line < newest && line_wraps(vt, to->line)) to->line++;
        from->col = 0;
        to->col = vt->cols;
    } else if(vt->sel_mode == VT_SELECT_WORDS) {
        from->col = x;
        to->col = x + 1;
        if(!word_char(line_cell(vt, line, x).ch))
            return;
        while(1) {
            if(from->col > 0) {
                if(!word_char(line_cell(vt, from->line, from->col - 1).ch)) break;
                from->col--;
            } else {
                if(from->line <= oldest || !line_wraps(vt, from->line - 1) ||
                   !word_char(line_cell(vt, from->line - 1, vt->cols - 1).ch)) break;
                *from = (vt_pos_t) {from->line - 1, vt->cols - 1};
            }
        }
        while(1) {
            if(to->col < vt->cols) {
                if(!word_char(line_cell(vt, to->line, to->col).ch)) break;
                to->col++;
            } else {
                if(to->line >= newest || !line_wraps(vt, to->line) ||
                   !word_char(line_cell(vt, to->line + 1, 0).ch)) break;
                *to = (vt_pos_t) {to->line + 1, 1};
            }
        }
    }
}

void vt_select_start(vtscreen_t *vt, int x, int y, int right, int mode) {
    vt_select_clear(vt);
    vt->sel_mode = mode;
    unit_at(vt, x, y, right, &vt->sel_from, &vt->sel_to);
    vt->sel_start = vt->sel_from;
    vt->sel_end = vt->sel_to;
    mark_lines(vt, vt->sel_start.line, vt->sel_end.line);
}

void vt_select_extend(vtscreen_t *vt, int x, int y, int right) {
    if(vt->sel_mode == VT_SELECT_NONE)
        return;
    vt_pos_t from, to, start = vt->sel_from, end = vt->sel_to;
    unit_at(vt, x, y, right, &from, &to);
    if(pos_cmp(from, start) < 0) start = from;
    if(pos_cmp(to, end) > 0) end = to;
    if(pos_cmp(start, vt->sel_start) == 0 && pos_cmp(end, vt->sel_end) == 0)
        return;
    mark_lines(vt, vt->sel_start.line, vt->sel_end.line);
    vt->sel_start = start;
    vt->sel_end = end;
    mark_lines(vt, start.line, end.line);
}

void vt_select_all(vtscreen_t *vt) {
    int64_t last = vt->first_line + vt->rows - 1;
    vt->sel_mode = VT_SELECT_CHARS;
    vt->sel_start = vt->sel_from = (vt_pos_t) {vt->first_line - vt->hist_len, 0};
    vt->sel_end = vt->sel_to = (vt_pos_t) {last, vt->cols};
    vt->all_dirty = 1;
}

int vt_has_selection(const vtscreen_t *vt) {
    return vt->sel_mode != VT_SELECT_NONE && pos_cmp(vt->sel_start, vt->sel_end) < 0;
}

int vt_is_selected(const vtscreen_t *vt, int x, int y) {
    vt_pos_t p = {vt->first_line - vt->view + y, x};
    return vt->sel_mode != VT_SELECT_NONE && pos_cmp(vt->sel_start, p) <= 0 && pos_cmp(p, vt->sel_end) < 0;
}

char *vt_selection_text(vtscreen_t *vt, size_t *length) {
    *length = 0;
    if(!vt_has_selection(vt))
        return NULL;
    size_t rows = (size_t) (vt->sel_end.line - vt->sel_start.line + 1);
    char *out = malloc(rows * ((size_t) vt->cols * 4 + 1) + 1);
    if(out == NULL)
        return NULL;
    size_t n = 0, blank_lines = 0;
    for(int64_t line = vt->sel_start.line; line <= vt->sel_end.line; line++) {
        int x = line == vt->sel_start.line ? vt->sel_start.col : 0;
        int end = line == vt->sel_end.line ? vt->sel_end.col : vt->cols;
        int wraps = line_wraps(vt, line);
        if(!wraps || end < vt->cols) {
            // Blanks up to the edge are where nothing was written
            int last = vt->cols;
            while(last > 0 && (line_cell(vt, line, last - 1).ch == ' ' || !line_cell(vt, line, last - 1).ch)) last--;
            if(end > last) end = last;
        }
        for(; x < end; x++) {
            uint32_t c = line_cell(vt, line, x).ch;
            while(blank_lines) { out[n++] = '\n'; blank_lines--; }
            n += utf8_encode(c ? c : ' ', out + n);
        }
        // Empty lines at the end (below the prompt) are left out
        if(!wraps && line < vt->sel_end.line)
            blank_lines++;
    }
    out[n] = 0;
    *length = n;
    if(n == 0) {
        free(out);
        return NULL;
    }
    return out;
}
