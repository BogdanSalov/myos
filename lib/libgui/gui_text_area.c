#include <gui_theme.h>
#include "gui_appearance.h"
#include <gui_text_area.h>
#include <gui_text.h>
#include <input.h>
#include <keymap.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <myos.h>

#define TEXT_SCALE   1
#define TEXT_PX      (12 * TEXT_SCALE)
#define TAB_STOP     4
#define SCROLLBAR_W  8
#define DOUBLE_CLICK_MS 400

static int is_cont(unsigned char c) {
    return (c & 0xc0) == 0x80;
}

static size_t next_char(const gui_text_area_t *e, size_t pos) {
    if(pos >= e->length) return e->length;
    pos++;
    while(pos < e->length && is_cont((unsigned char)e->text[pos])) pos++;
    return pos;
}

static size_t prev_char(const gui_text_area_t *e, size_t pos) {
    if(pos == 0) return 0;
    pos--;
    while(pos > 0 && is_cont((unsigned char)e->text[pos])) pos--;
    return pos;
}

static int reserve_text(gui_text_area_t *e, size_t need) {
    if(need + 1 <= e->capacity) return 0;
    size_t cap = e->capacity ? e->capacity : 256;
    while(cap < need + 1) {
        if(cap > (size_t)-1 / 2) return -1;
        cap *= 2;
    }
    char *text = realloc(e->text, cap);
    if(!text) return -1;
    e->text = text;
    e->capacity = cap;
    return 0;
}

static int rebuild_lines(gui_text_area_t *e) {
    int count = 1;
    for(size_t i = 0; i < e->length; i++)
        if(e->text[i] == '\n') count++;
    if(count > e->line_capacity) {
        int cap = e->line_capacity ? e->line_capacity : 64;
        while(cap < count) cap *= 2;
        size_t *lines = realloc(e->lines, (size_t)cap * sizeof(*lines));
        if(!lines) return -1;
        e->lines = lines;
        e->line_capacity = cap;
    }
    int n = 0;
    e->lines[n++] = 0;
    for(size_t i = 0; i < e->length; i++)
        if(e->text[i] == '\n') e->lines[n++] = i + 1;
    e->line_count = n;
    return 0;
}

static int line_of(const gui_text_area_t *e, size_t pos) {
    int lo = 0, hi = e->line_count - 1;
    while(lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if(e->lines[mid] <= pos) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

static size_t line_end(const gui_text_area_t *e, int line) {
    return line + 1 < e->line_count ? e->lines[line + 1] - 1 : e->length;
}

/* What is drawn for text[start, start+n): tabs to the next stop, control
 * characters as spaces. Returns a malloc'd string or NULL. */
static char *expand(const char *s, size_t n) {
    size_t tabs = 0;
    for(size_t i = 0; i < n; i++)
        if(s[i] == '\t') tabs++;
    char *out = malloc(n + tabs * (TAB_STOP - 1) + 1);
    if(!out) return NULL;
    size_t o = 0, col = 0;
    for(size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if(c == '\t') {
            do out[o++] = ' '; while(++col % TAB_STOP);
            continue;
        }
        out[o++] = c < 0x20 || c == 0x7f ? ' ' : (char)c;
        if(!is_cont(c)) col++;
    }
    out[o] = 0;
    return out;
}

static int span_width(const gui_text_area_t *e, size_t start, size_t n) {
    if(!n) return 0;
    char *s = expand(e->text + start, n);
    if(!s) return 0;
    int w = gui_text_width_px(s, TEXT_PX);
    free(s);
    return w;
}

/* Pixel x of pos inside its line. */
static int x_of(const gui_text_area_t *e, size_t pos) {
    size_t start = e->lines[line_of(e, pos)];
    return span_width(e, start, pos - start);
}

/* The character boundary of a line nearest to pixel x. */
static size_t pos_at_x(const gui_text_area_t *e, int line, int x) {
    size_t start = e->lines[line], end = line_end(e, line), pos = start;
    if(x <= 0) return start;
    int prev_w = 0;
    while(pos < end) {
        size_t next = next_char(e, pos);
        /* Measure whole prefixes: kerning makes widths non-additive. */
        int w = span_width(e, start, next - start);
        if(w >= x) return x - prev_w < w - x ? pos : next;
        prev_w = w;
        pos = next;
    }
    return end;
}

typedef struct {
    int gutter_w, text_x, text_y, text_w, rows;
} layout_t;

static int digits(int n) {
    int d = 1;
    while(n >= 10) { n /= 10; d++; }
    return d;
}

/* Layout relative to the widget's top left. */
static layout_t layout(const gui_text_area_t *e) {
    layout_t l = {0};
    int w = e->widget.bounds.w, h = e->widget.bounds.h;
    if(e->flags & GUI_TEXT_AREA_LINE_NUMBERS) {
        char sample[16];
        int d = digits(e->line_count);
        if(d < 3) d = 3;
        memset(sample, '0', d);
        sample[d] = 0;
        l.gutter_w = gui_text_width_px(sample, TEXT_PX) + 16;
    }
    l.text_x = l.gutter_w + e->padding;
    l.text_w = w - l.text_x - e->padding - SCROLLBAR_W;
    if(l.text_w < 1) l.text_w = 1;
    l.text_y = e->padding;
    l.rows = (h - 2 * e->padding) / e->line_height;
    if(l.rows < 1) l.rows = 1;
    return l;
}

static int max_top(const gui_text_area_t *e, const layout_t *l) {
    return e->line_count > l->rows ? e->line_count - l->rows : 0;
}

static void clamp_top(gui_text_area_t *e, const layout_t *l) {
    int max = max_top(e, l);
    if(e->top > max) e->top = max;
    if(e->top < 0) e->top = 0;
}

/* Scroll so that the cursor is visible. */
static void reveal(gui_text_area_t *e) {
    layout_t l = layout(e);
    int line = line_of(e, e->cursor);
    if(line < e->top) e->top = line;
    else if(line >= e->top + l.rows) e->top = line - l.rows + 1;
    clamp_top(e, &l);
    int x = x_of(e, e->cursor);
    if(x < e->scroll_x) {
        e->scroll_x = x - l.text_w / 4;
        if(e->scroll_x < 0) e->scroll_x = 0;
    } else if(x > e->scroll_x + l.text_w - 2) {
        e->scroll_x = x - l.text_w + l.text_w / 4;
    }
}

static void selection(const gui_text_area_t *e, size_t *lo, size_t *hi) {
    *lo = e->cursor < e->anchor ? e->cursor : e->anchor;
    *hi = e->cursor < e->anchor ? e->anchor : e->cursor;
}

static void paint(gui_widget_t *widget, gui_renderer_t *renderer, gui_rect_t r, unsigned state) {
    gui_text_area_t *e = (gui_text_area_t *)widget;
    layout_t l = layout(e);
    int focused = state & GUI_WIDGET_FOCUSED;
    gui_render_fill(renderer, r, e->background);
    if(l.gutter_w)
        gui_render_fill(renderer, (gui_rect_t){r.x, r.y, l.gutter_w, r.h}, e->gutter);

    gui_rect_t saved = renderer->clip;
    gui_rect_t text_area = {r.x + l.text_x - 2, r.y, l.text_w + 4, r.h};
    size_t lo, hi;
    selection(e, &lo, &hi);
    int base_x = r.x + l.text_x - e->scroll_x;
    for(int row = 0; row < l.rows; row++) {
        int line = e->top + row;
        if(line >= e->line_count) break;
        int y = r.y + l.text_y + row * e->line_height;
        gui_rect_t row_rect = {r.x, y, r.w, e->line_height};
        if(!gui_render_intersect(saved, row_rect).w) continue;
        int text_y = y + (e->line_height - TEXT_PX) / 2;

        if(l.gutter_w) {
            char num[16];
            snprintf(num, sizeof(num), "%d", line + 1);
            int nw = gui_text_width_px(num, TEXT_PX);
            renderer->clip = gui_render_intersect(saved, row_rect);
            gui_render_text_clipped(renderer, r.x + l.gutter_w - 8 - nw, text_y, nw + 1,
                                    num, e->muted, TEXT_SCALE);
        }

        renderer->clip = gui_render_intersect(saved, gui_render_intersect(text_area, row_rect));
        size_t start = e->lines[line], end = line_end(e, line);
        if(lo != hi && lo <= end && hi >= start && !(hi == start && lo < start)) {
            size_t a = lo > start ? lo : start, b = hi < end ? hi : end;
            int x0 = span_width(e, start, a - start);
            int x1 = span_width(e, start, b - start);
            if(hi > end) x1 += 6; /* The line break is selected too. */
            if(x1 > x0)
                gui_render_fill(renderer, (gui_rect_t){base_x + x0, y, x1 - x0, e->line_height},
                                e->selection);
        }
        if(end > start) {
            char *s = expand(e->text + start, end - start);
            if(s) {
                gui_render_text_clipped(renderer, base_x, text_y, e->scroll_x + l.text_w + 4,
                                        s, e->foreground, TEXT_SCALE);
                free(s);
            }
        }
        size_t caret = e->drop_pos <= e->length ? e->drop_pos : e->cursor;
        if((focused || caret == e->drop_pos) && line_of(e, caret) == line) {
            int cx = span_width(e, start, caret - start);
            gui_render_fill(renderer, (gui_rect_t){base_x + cx, y + 1, 2, e->line_height - 2},
                            e->caret);
        }
    }
    renderer->clip = saved;

    if(e->line_count > l.rows) {
        int track_h = r.h - 4;
        int thumb_h = (int)((int64_t)track_h * l.rows / e->line_count);
        if(thumb_h < 16) thumb_h = track_h < 16 ? track_h : 16;
        int max = max_top(e, &l);
        int off = max ? (int)((int64_t)(track_h - thumb_h) * e->top / max) : 0;
        gui_render_fill(renderer, (gui_rect_t){r.x + r.w - SCROLLBAR_W + 3, r.y + 2, 2, track_h},
                        e->gutter);
        gui_render_fill(renderer, (gui_rect_t){r.x + r.w - SCROLLBAR_W + 2, r.y + 2 + off, 4, thumb_h},
                        e->muted);
    }
    if(focused)
        gui_render_outline(renderer, r, e->focus_border);
}

static void notify(gui_text_area_t *e, int changed) {
    if(changed) {
        e->modified = 1;
        if(e->changed) e->changed(e, e->data);
    }
    if(e->moved) e->moved(e, e->data);
}

/* Replace [lo, hi) with text; the cursor ends after it. */
static int replace(gui_text_area_t *e, size_t lo, size_t hi, const char *text, size_t n) {
    size_t len = e->length - (hi - lo) + n;
    e->dragged = 0;     /* The selection isn't what it was. */
    if(reserve_text(e, len) < 0) return -1;
    memmove(e->text + lo + n, e->text + hi, e->length - hi + 1);
    memcpy(e->text + lo, text, n);
    e->length = len;
    e->cursor = e->anchor = lo + n;
    e->goal_x = -1;
    return rebuild_lines(e);
}

int gui_text_area_insert(gui_text_area_t *e, const char *text, size_t n) {
    size_t lo, hi;
    selection(e, &lo, &hi);
    if(replace(e, lo, hi, text, n) < 0) return -1;
    reveal(e);
    gui_widget_invalidate(&e->widget);
    notify(e, 1);
    return 0;
}

static int delete_selection(gui_text_area_t *e) {
    size_t lo, hi;
    selection(e, &lo, &hi);
    if(lo == hi) return 0;
    return replace(e, lo, hi, "", 0) < 0 ? -1 : 1;
}

static int copy_selection(const gui_text_area_t *e) {
    size_t lo, hi;
    selection(e, &lo, &hi);
    return gui_clipboard_set(e->text + lo, hi - lo);
}

void gui_text_area_select_all(gui_text_area_t *e) {
    e->anchor = 0;
    e->cursor = e->length;
    reveal(e);
    gui_widget_invalidate(&e->widget);
    notify(e, 0);
}

int gui_text_area_can(const gui_text_area_t *e, int command) {
    size_t lo, hi;
    selection(e, &lo, &hi);
    switch(command) {
    case GUI_EDIT_CUT:
    case GUI_EDIT_COPY:
    case GUI_EDIT_DELETE:
        return lo != hi;
    case GUI_EDIT_PASTE:
        return gui_clipboard_has_text();
    case GUI_EDIT_SELECT_ALL:
        return e->length != 0;
    }
    return 0;
}

int gui_text_area_command(gui_text_area_t *e, int command) {
    size_t lo, hi;
    selection(e, &lo, &hi);
    int changed;
    switch(command) {
    case GUI_EDIT_SELECT_ALL:
        gui_text_area_select_all(e);
        return 0;
    case GUI_EDIT_COPY:
        return copy_selection(e);
    case GUI_EDIT_CUT:
        /* Not stored: keep the text. */
        if(copy_selection(e) < 0) return -1;
        /* fall through */
    case GUI_EDIT_DELETE:
        changed = delete_selection(e);
        if(changed <= 0) return changed;
        break;
    case GUI_EDIT_PASTE: {
        size_t n;
        char *text = gui_clipboard_get(&n);
        if(!text) return 0;
        changed = replace(e, lo, hi, text, n);
        free(text);
        if(changed < 0) return -1;
        break;
    }
    default:
        return -1;
    }
    reveal(e);
    gui_widget_invalidate(&e->widget);
    notify(e, 1);
    return 0;
}

unsigned gui_text_area_item_state(const gui_text_area_t *e, int id) {
    if(id < GUI_EDIT_CUT || id > GUI_EDIT_SELECT_ALL) return 0;
    return gui_text_area_can(e, id) ? 0 : GUI_MENU_DISABLED;
}

int gui_text_area_menu_items(const gui_text_area_t *e, gui_menu_item_t *out, int max) {
    const gui_menu_item_t *items = gui_edit_menu;
    int n = 0;
    for(int i = 0; i < GUI_EDIT_ITEMS && n < max; i++) {
        out[n] = items[i];
        if(!(out[n].flags & GUI_MENU_SEPARATOR))
            out[n].flags |= gui_text_area_item_state(e, out[n].id);
        n++;
    }
    return n;
}

static int menu_can(const gui_widget_t *widget, int command) {
    return gui_text_area_can((const gui_text_area_t *)widget, command);
}

static int menu_run(gui_widget_t *widget, int command) {
    return gui_text_area_command((gui_text_area_t *)widget, command);
}

int gui_text_area_context_menu(gui_widget_t *widget, int x, int y) {
    return gui_edit_open_menu(widget, x, y, 0, menu_can, menu_run);
}

static size_t pos_at_point(gui_text_area_t *e, int wx, int wy) {
    gui_rect_t origin = gui_widget_window_bounds(&e->widget);
    layout_t l = layout(e);
    int y = wy - origin.y - l.text_y;
    int row = y < 0 ? -1 : y / e->line_height;
    int line = e->top + row;
    if(line < 0) line = 0;
    if(line >= e->line_count) line = e->line_count - 1;
    return pos_at_x(e, line, wx - origin.x - l.text_x + e->scroll_x);
}

/* A click inside the selection, which stayed for a drag. */
static void place_cursor(gui_text_area_t *e, size_t pos) {
    e->cursor = e->anchor = pos;
    e->goal_x = -1;
    reveal(e);
    gui_widget_invalidate(&e->widget);
    notify(e, 0);
}

static void drag_selection(gui_text_area_t *e) {
    size_t lo, hi;
    gui_buffer_t label = {.surface = MX_HANDLE_INVALID};
    selection(e, &lo, &hi);
    gui_drag_data_t data = {GUI_KIND_TEXT, e->text + lo, hi - lo};
    gui_drag_label(&label, e->text + lo, hi - lo);
    e->dragged = gui_widget_drag(&e->widget, &data, 1, GUI_DRAG_COPY | GUI_DRAG_MOVE, &label,
                                 GUI_DRAG_LABEL_X, GUI_DRAG_LABEL_Y) == 0;
    gui_buffer_free(&label);
}

static void show_drop(gui_text_area_t *e, size_t pos) {
    if(e->drop_pos == pos) return;
    e->drop_pos = pos;
    gui_widget_invalidate(&e->widget);
}

static void drop_text(gui_text_area_t *e, size_t pos, unsigned action) {
    size_t n, lo, hi;
    char *text = gui_drop_read(&n);
    if(!text) return;
    n = gui_edit_clean(text, n);
    selection(e, &lo, &hi);
    /* Its own text to another place: there and away in one step. */
    int inside = e->dragged && action == GUI_DRAG_MOVE;
    if(inside && pos >= lo && pos <= hi) {
        free(text);
        return;
    }
    if(replace(e, pos, pos, text, n) == 0) {
        if(inside) {
            replace(e, pos <= lo ? lo + n : lo, pos <= lo ? hi + n : hi, "", 0);
            if(pos > hi) pos -= hi - lo;
        }
        e->anchor = pos;
        e->cursor = pos + n;
        gui_drop_finish(action);
        if(e->widget.tree) gui_widget_focus(e->widget.tree, &e->widget);
        reveal(e);
        gui_widget_invalidate(&e->widget);
        notify(e, 1);
    }
    free(text);
}

int gui_text_area_drag(gui_widget_t *widget, const gui_event_t *ev) {
    gui_text_area_t *e = (gui_text_area_t *)widget;
    size_t pos, lo, hi;
    switch(ev->type) {
    case GUI_DRAG_OVER: {
        unsigned action = gui_drag_take(ev, GUI_KIND_TEXT, e->dragged ? GUI_DRAG_MOVE : GUI_DRAG_COPY);
        pos = pos_at_point(e, ev->x, ev->y);
        selection(e, &lo, &hi);
        if(e->dragged && action == GUI_DRAG_MOVE && pos >= lo && pos <= hi) pos = (size_t)-1;
        show_drop(e, action ? pos : (size_t)-1);
        return action != 0;
    }
    case GUI_DRAG_LEAVE:
        show_drop(e, (size_t)-1);
        return 1;
    case GUI_DROP:
        show_drop(e, (size_t)-1);
        drop_text(e, pos_at_point(e, ev->x, ev->y), ev->code);
        return 1;
    case GUI_DRAG_END:
        /* Another window has the text now. */
        if(e->dragged && ev->code == GUI_DRAG_MOVE && delete_selection(e) > 0) {
            reveal(e);
            gui_widget_invalidate(widget);
            notify(e, 1);
        }
        e->dragged = 0;
        return 1;
    }
    return 0;
}

/* Vertical move by delta lines, keeping the pixel column. */
static void move_lines(gui_text_area_t *e, int delta) {
    int line = line_of(e, e->cursor);
    if(e->goal_x < 0) e->goal_x = x_of(e, e->cursor);
    int target = line + delta;
    if(target < 0) {
        e->cursor = 0;
        return;
    }
    if(target >= e->line_count) {
        e->cursor = e->length;
        return;
    }
    e->cursor = pos_at_x(e, target, e->goal_x);
}

static int insert_newline(gui_text_area_t *e) {
    size_t lo, hi;
    selection(e, &lo, &hi);
    size_t start = e->lines[line_of(e, lo)], indent = start;
    while(indent < lo && (e->text[indent] == ' ' || e->text[indent] == '\t')) indent++;
    size_t n = indent - start;
    char *s = malloc(n + 1);
    if(!s) return -1;
    s[0] = '\n';
    memcpy(s + 1, e->text + start, n);
    int r = replace(e, lo, hi, s, n + 1);
    free(s);
    return r;
}

static int key_event(gui_text_area_t *e, const gui_event_t *ev) {
    int shift = ev->mods & INPUT_MOD_SHIFT, ctrl = ev->mods & INPUT_MOD_CTRL;
    int changed = 0, moved = 1, keep_goal = 0;
    size_t lo, hi;
    selection(e, &lo, &hi);
    uint32_t ch = ev->ch;

    int command = gui_edit_key(ev);
    if((command == GUI_EDIT_COPY || command == GUI_EDIT_CUT) && lo == hi)
        command = 0;    /* Shift+Delete deletes; Ctrl+C may be for a label's selection. */
    if(command) {
        gui_text_area_command(e, command);
        return 1;
    }
    if(ctrl && !(ev->mods & INPUT_MOD_ALT)) {
        if(ch == KEY_HOME || ch == KEY_END) {
            e->cursor = ch == KEY_HOME ? 0 : e->length;
            goto moved;
        }
        if(ch != KEY_LEFT && ch != KEY_RIGHT && ch != KEY_UP && ch != KEY_DOWN)
            return 0;
    }

    switch(ch) {
    case KEY_LEFT:
        if(lo != hi && !shift) e->cursor = lo;
        else e->cursor = prev_char(e, e->cursor);
        break;
    case KEY_RIGHT:
        if(lo != hi && !shift) e->cursor = hi;
        else e->cursor = next_char(e, e->cursor);
        break;
    case KEY_UP:
    case KEY_DOWN:
    case KEY_PGUP:
    case KEY_PGDN: {
        layout_t l = layout(e);
        int step = ch == KEY_UP || ch == KEY_DOWN ? 1 : l.rows - 1;
        if(step < 1) step = 1;
        if(ch == KEY_UP || ch == KEY_PGUP) step = -step;
        move_lines(e, step);
        if(ch == KEY_PGUP || ch == KEY_PGDN) {
            e->top += step;
            clamp_top(e, &l);
        }
        keep_goal = 1;
        break;
    }
    case KEY_HOME: {
        /* First non-blank character, then the line start. */
        size_t start = e->lines[line_of(e, e->cursor)], p = start, end = line_end(e, line_of(e, e->cursor));
        while(p < end && (e->text[p] == ' ' || e->text[p] == '\t')) p++;
        e->cursor = e->cursor == p ? start : p;
        break;
    }
    case KEY_END:
        e->cursor = line_end(e, line_of(e, e->cursor));
        break;
    case '\b':
        if(lo == hi) {
            if(!lo) return 1;
            e->anchor = prev_char(e, lo);
            e->cursor = lo;
        }
        changed = delete_selection(e) > 0;
        goto done;
    case KEY_DELETE:
        if(lo == hi) {
            if(hi >= e->length) return 1;
            e->anchor = lo;
            e->cursor = next_char(e, lo);
        }
        changed = delete_selection(e) > 0;
        goto done;
    case '\n':
        changed = insert_newline(e) == 0;
        goto done;
    case '\t':
        changed = replace(e, lo, hi, "\t", 1) == 0;
        goto done;
    default: {
        if(!keymap_is_text(ch))
            return 0;
        char utf8[4];
        size_t n = (size_t)keymap_utf8(ch, utf8);
        changed = replace(e, lo, hi, utf8, n) == 0;
        goto done;
    }
    }

moved:
    if(!shift) e->anchor = e->cursor;
    if(!keep_goal) e->goal_x = -1;
done:
    if(changed || moved) {
        if(ch != KEY_PGUP && ch != KEY_PGDN) reveal(e);
        else {
            /* Keep the cursor inside the moved view. */
            layout_t l = layout(e);
            int line = line_of(e, e->cursor);
            if(line < e->top || line >= e->top + l.rows) reveal(e);
        }
        gui_widget_invalidate(&e->widget);
        notify(e, changed);
    }
    return 1;
}

static int edit_event(gui_widget_t *widget, const gui_event_t *ev) {
    gui_text_area_t *e = (gui_text_area_t *)widget;
    int clicked = e->press.armed && ev->type == GUI_BUTTON;
    if(gui_drag_began(&e->press, ev)) {
        drag_selection(e);
        return 1;
    }
    switch(ev->type) {
    case GUI_BUTTON:
        if(ev->code != BTN_LEFT) return 0;
        if(!ev->value && clicked) place_cursor(e, e->last_click_pos);
        if(ev->value) {
            size_t pos = pos_at_point(e, ev->x, ev->y), lo, hi;
            unsigned long now = ticks();
            selection(e, &lo, &hi);
            if(pos == e->last_click_pos && now - e->last_click <= DOUBLE_CLICK_MS) {
                gui_edit_word(e->text, e->length, pos, &e->anchor, &e->cursor);
                e->last_click = 0;
            } else if(pos >= lo && pos < hi && !(ev->mods & INPUT_MOD_SHIFT)) {
                e->press.armed = 1;
                e->last_click = now;
                e->last_click_pos = pos;
                return 1;
            } else {
                e->cursor = pos;
                if(!(ev->mods & INPUT_MOD_SHIFT)) e->anchor = pos;
                e->last_click = now;
                e->last_click_pos = pos;
            }
            e->goal_x = -1;
            reveal(e);
            gui_widget_invalidate(widget);
            notify(e, 0);
        }
        return 1;
    case GUI_MOTION:
        if(!widget->tree || widget->tree->capture != widget) return 0;
        if(e->press.armed) return 1;
        {
            size_t pos = pos_at_point(e, ev->x, ev->y);
            if(pos == e->cursor) return 1;
            /* The pointer trembling after a double click keeps the word. */
            if(!e->last_click && pos == e->last_click_pos) return 1;
            e->cursor = pos;
            e->goal_x = -1;
            reveal(e);
            gui_widget_invalidate(widget);
            notify(e, 0);
        }
        return 1;
    case GUI_WHEEL:
        {
            layout_t l = layout(e);
            int old = e->top;
            e->top -= ev->value * 3;
            clamp_top(e, &l);
            if(e->top != old) gui_widget_invalidate(widget);
        }
        return 1;
    case GUI_KEY:
        if(!ev->value) return 0;
        return key_event(e, ev);
    }
    return 0;
}

static const gui_widget_ops_t area_ops = {.paint = paint, .event = edit_event, .focusable = 1,
                                          .wants_tab = 1};

int gui_text_area_init(gui_text_area_t *e, gui_rect_t bounds, unsigned flags) {
    *e = (gui_text_area_t){
        .flags = flags, .goal_x = -1, .line_height = 18, .padding = 6,
        .last_click_pos = (size_t)-1, .drop_pos = (size_t)-1,
        .background = GUI_STYLE_BACKGROUND, .foreground = GUI_STYLE_TEXT, .muted = GUI_STYLE_HINT,
        .gutter = GUI_STYLE_PANEL, .selection = GUI_STYLE_SELECTION, .caret = 0x8CB8FF,
        .focus_border = GUI_STYLE_ACCENT,
    };
    gui_widget_init(&e->widget, &area_ops, bounds);
    gui_theme_apply_default(&e->widget, gui_style_text_area);
    e->widget.context_menu = gui_text_area_context_menu;
    e->widget.drag = gui_text_area_drag;
    if(reserve_text(e, 0) < 0 || rebuild_lines(e) < 0) {
        gui_text_area_destroy(e);
        return -1;
    }
    e->text[0] = 0;
    return 0;
}

void gui_text_area_destroy(gui_text_area_t *e) {
    free(e->text);
    free(e->lines);
    e->text = NULL;
    e->lines = NULL;
    e->length = e->capacity = 0;
    e->line_count = e->line_capacity = 0;
}

int gui_text_area_set_text(gui_text_area_t *e, const char *text, size_t n) {
    if(replace(e, 0, e->length, text, n) < 0) return -1;
    e->cursor = e->anchor = 0;
    e->top = e->scroll_x = 0;
    e->modified = 0;
    gui_widget_invalidate(&e->widget);
    if(e->moved) e->moved(e, e->data);
    return 0;
}

const char *gui_text_area_text(const gui_text_area_t *e, size_t *length) {
    if(length) *length = e->length;
    return e->text;
}

void gui_text_area_position(const gui_text_area_t *e, int *line, int *column) {
    int l = line_of(e, e->cursor);
    int col = 1;
    for(size_t p = e->lines[l]; p < e->cursor; p++)
        if(!is_cont((unsigned char)e->text[p])) col++;
    if(line) *line = l + 1;
    if(column) *column = col;
}
