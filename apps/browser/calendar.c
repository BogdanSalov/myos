/* The calendar of a date field, over the page. Weeks start on Monday, as
 * those of the fields do. Interface: browser.h. */
#include "browser.h"
#include <gui_symbols.h>
#include <gui_text.h>
#include <gui_theme.h>
#include <input.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define DAY 86400
#define PAD 8
#define CELL_W 32
#define CELL_H 26
#define HEAD 32
#define NAMES 20
#define FOOT 30
#define WIDTH (7 * CELL_W + 2 * PAD)
enum { KIND_DATE, KIND_WEEK, KIND_MONTH };
enum { HIT_NONE = -1, HIT_BACK = -2, HIT_FORWARD = -3, HIT_CLEAR = -4, HIT_TODAY = -5 }; /* others: a cell */

static struct {
    gui_widget_t widget;
    void (*done)(int ok, const char *day);
    int open, kind;
    time_t day, today, first, last;                /* midnights in UTC */
    int limited;                            /* 1: first counts, 2: last counts */
    int over;
} cal;

static time_t midnight(int y, int m, int d) { /* m: 0.. and may be out of a year */
    struct tm t = {.tm_year = y - 1900, .tm_mon = m, .tm_mday = d};
    return timegm(&t);
}
static struct tm parts(time_t t) {
    struct tm m;
    gmtime_r(&t, &m);
    return m;
}
static int parse(const char *s, time_t *out) {
    int y, m, d;
    if(sscanf(s, "%d-%d-%d", &y, &m, &d) != 3)
        return 0;
    *out = midnight(y, m - 1, d);
    return 1;
}
static time_t cell(int i) { /* what the cell stands for */
    struct tm t = parts(cal.day);
    if(cal.kind == KIND_MONTH)
        return midnight(t.tm_year + 1900, i, 1);
    time_t first = midnight(t.tm_year + 1900, t.tm_mon, 1);
    return first + (i - (parts(first).tm_wday + 6) % 7) * DAY;
}
static int allowed(time_t t) {
    time_t end = t;
    if(cal.kind == KIND_MONTH) {
        struct tm m = parts(t);
        t = midnight(m.tm_year + 1900, m.tm_mon, 1);
        end = midnight(m.tm_year + 1900, m.tm_mon + 1, 0);
    } else if(cal.kind == KIND_WEEK) {
        t -= (parts(t).tm_wday + 6) % 7 * DAY;
        end = t + 6 * DAY;
    }
    return !((cal.limited & 1) && end < cal.first) && !((cal.limited & 2) && t > cal.last);
}
static int same(time_t a, time_t b) { /* chosen together */
    struct tm x = parts(a), y = parts(b);
    if(cal.kind == KIND_MONTH)
        return x.tm_year == y.tm_year && x.tm_mon == y.tm_mon;
    if(cal.kind == KIND_WEEK)
        return a - (x.tm_wday + 6) % 7 * DAY == b - (y.tm_wday + 6) % 7 * DAY;
    return a == b;
}
static void move_months(int n) {
    struct tm t = parts(cal.day);
    int month = t.tm_mon + n, last = parts(midnight(t.tm_year + 1900, month + 1, 0)).tm_mday;
    time_t to = midnight(t.tm_year + 1900, month, t.tm_mday < last ? t.tm_mday : last);
    if(parts(to).tm_year + 1900 >= 1)
        cal.day = to;
    gui_widget_invalidate(&cal.widget);
}
static void close_with(int ok, time_t t, int empty) {
    void (*done)(int, const char *) = cal.done;
    gui_widget_t *page = cal.widget.parent;
    char text[32] = "";
    if(!cal.open)
        return;
    cal.open = 0;
    gui_widget_detach(&cal.widget);
    if(page)
        gui_widget_focus(&browser_widgets, page);
    if(ok && !empty) {
        struct tm m = parts(t);
        snprintf(text, sizeof(text), "%04d-%02d-%02d", m.tm_year + 1900, m.tm_mon + 1, m.tm_mday);
    }
    done(ok, text);
}
static gui_rect_t cell_rect(gui_rect_t b, int i) {
    if(cal.kind == KIND_MONTH) {
        int w = (WIDTH - 2 * PAD) / 3;
        return (gui_rect_t){b.x + PAD + i % 3 * w, b.y + HEAD + i / 3 * 36, w, 36};
    }
    return (gui_rect_t){b.x + PAD + i % 7 * CELL_W, b.y + HEAD + NAMES + i / 7 * CELL_H, CELL_W, CELL_H};
}
static int cells(void) { return cal.kind == KIND_MONTH ? 12 : 42; }
static int height(void) { return HEAD + FOOT + (cal.kind == KIND_MONTH ? 4 * 36 : NAMES + 6 * CELL_H) + 4; }
static int inside(gui_rect_t r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }
static int hit(gui_rect_t b, int x, int y) {
    if(!inside(b, x, y))
        return HIT_NONE;
    if(y < b.y + HEAD)
        return x < b.x + 40 ? HIT_BACK : x >= b.x + b.w - 40 ? HIT_FORWARD : HIT_NONE;
    if(y >= b.y + b.h - FOOT)
        return x < b.x + 72 ? HIT_CLEAR : x >= b.x + b.w - 72 ? HIT_TODAY : HIT_NONE;
    for(int i = 0; i < cells(); i++)
        if(inside(cell_rect(b, i), x, y))
            return i;
    return HIT_NONE;
}
static void centered(gui_renderer_t *r, gui_rect_t a, const char *s, uint32_t color) {
    gui_render_text(r, a.x + (a.w - gui_text_width(s, 1)) / 2, a.y + (a.h - 16) / 2, a.w, s, color, 1);
}
static void paint(gui_widget_t *w, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    static const char *const months[] = {"January", "February", "March", "April", "May", "June", "July",
                                         "August", "September", "October", "November", "December"};
    const uint32_t *c = gui_theme_default()->colors;
    struct tm now = parts(cal.day);
    char text[48];
    (void)w;
    (void)state;
    gui_render_fill(r, b, c[GUI_COLOR_SURFACE]);
    gui_render_outline(r, b, c[GUI_COLOR_BORDER]);
    gui_symbol_draw(r, GUI_SYMBOL_BACK, b.x + 12, b.y + 8, 16, c[GUI_COLOR_TEXT]);
    gui_symbol_draw(r, GUI_SYMBOL_FORWARD, b.x + b.w - 28, b.y + 8, 16, c[GUI_COLOR_TEXT]);
    if(cal.kind == KIND_MONTH)
        snprintf(text, sizeof(text), "%d", now.tm_year + 1900);
    else {
        snprintf(text, sizeof(text), "%s %d", months[now.tm_mon], now.tm_year + 1900);
        for(int i = 0; i < 7; i++)
            centered(r, (gui_rect_t){b.x + PAD + i * CELL_W, b.y + HEAD, CELL_W, NAMES},
                     (const char *[]){"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"}[i], c[GUI_COLOR_MUTED]);
    }
    centered(r, (gui_rect_t){b.x + 40, b.y, b.w - 80, HEAD}, text, c[GUI_COLOR_TEXT]);
    for(int i = 0; i < cells(); i++) {
        time_t t = cell(i);
        gui_rect_t a = cell_rect(b, i);
        int chosen = same(t, cal.day) && allowed(t), other = cal.kind != KIND_MONTH && parts(t).tm_mon != now.tm_mon;
        if(chosen)
            gui_render_fill(r, a, c[GUI_COLOR_ACCENT]);
        else if(cal.over >= 0 && same(t, cell(cal.over)) && allowed(t))
            gui_render_fill(r, a, c[GUI_COLOR_SELECTION]);
        if(same(t, cal.today) && (cal.kind != KIND_WEEK || t == cal.today))
            gui_render_outline(r, a, c[GUI_COLOR_ACCENT]);
        if(cal.kind == KIND_MONTH)
            snprintf(text, sizeof(text), "%.3s", months[i]);
        else
            snprintf(text, sizeof(text), "%d", parts(t).tm_mday);
        centered(r, a, text, c[chosen ? GUI_COLOR_ACCENT_TEXT : other || !allowed(t) ? GUI_COLOR_MUTED : GUI_COLOR_TEXT]);
    }
    int y = b.y + b.h - FOOT + (FOOT - 16) / 2;
    gui_render_text(r, b.x + PAD + 4, y, 64, "Clear", c[GUI_COLOR_ACCENT], 1);
    gui_render_text(r, b.x + b.w - PAD - 4 - gui_text_width("Today", 1), y, 64, "Today", c[allowed(cal.today) ? GUI_COLOR_ACCENT : GUI_COLOR_MUTED], 1);
}
static void go(time_t t) { /* with the keys; stays within what may be chosen */
    if(parts(t).tm_year + 1900 < 1)
        return;
    if(!allowed(t))
        t = (cal.limited & 1) && t < cal.first ? cal.first : cal.last;
    cal.day = t;
    gui_widget_invalidate(&cal.widget);
}
static int event(gui_widget_t *w, const gui_event_t *e) {
    gui_rect_t b = gui_widget_window_bounds(w);
    int at = hit(b, e->x, e->y), months = cal.kind == KIND_MONTH ? 12 : 1;
    switch(e->type) {
    case GUI_MOTION:
        if(at != cal.over) {
            cal.over = at;
            gui_widget_invalidate(w);
        }
        return 1;
    case GUI_BUTTON:
        if(e->code != BTN_LEFT || e->value)
            return 1;
        if(at == HIT_BACK || at == HIT_FORWARD)
            move_months(at == HIT_BACK ? -months : months);
        else if(at == HIT_CLEAR)
            close_with(1, 0, 1);
        else if(at == HIT_TODAY && allowed(cal.today))
            close_with(1, cal.today, 0);
        else if(at >= 0 && allowed(cell(at)))
            close_with(1, cell(at), 0);
        return 1;
    case GUI_WHEEL:
        move_months(e->value > 0 ? -months : months);
        return 1;
    case GUI_KEY:
        if(!e->value)
            return 1;
        switch(e->code) {
        case KC_ESC: case KC_TAB: close_with(0, 0, 0); break;
        case KC_ENTER: case KC_KPENTER: case KC_SPACE: if(allowed(cal.day)) close_with(1, cal.day, 0); break;
        case KC_DELETE: case KC_BACKSPACE: close_with(1, 0, 1); break;
        case KC_LEFT: case KC_RIGHT: case KC_UP: case KC_DOWN: {
            int by = (e->code == KC_LEFT || e->code == KC_UP ? -1 : 1) * (e->code == KC_UP || e->code == KC_DOWN ? (cal.kind == KIND_MONTH ? 3 : 7) : 1);
            if(cal.kind == KIND_MONTH) {
                move_months(by);
                go(cal.day);
            } else
                go(cal.day + (time_t)by * DAY * (cal.kind == KIND_WEEK && by * by == 1 ? 7 : 1));
            break;
        }
        case KC_PAGEUP: case KC_PAGEDOWN:
            move_months(e->code == KC_PAGEUP ? -months : months);
            go(cal.day);
            break;
        }
        return 1;
    }
    return 0;
}
int browser_calendar(const web_request_t *r, browser_view_t *v, void (*done)(int, const char *)) {
    static const gui_widget_ops_t ops = {.paint = paint, .event = event, .focusable = 1, .wants_tab = 1, .drags = 1};
    const char *first = strchr(r->text, '\n'), *last = first ? strchr(first + 1, '\n') : NULL;
    gui_rect_t page = v->widget.bounds;
    time_t now = time(NULL);
    struct tm t;
    if(cal.open || !first || !last)
        return -1;
    localtime_r(&now, &t);
    cal.today = midnight(t.tm_year + 1900, t.tm_mon, t.tm_mday);
    cal.kind = *r->text == 'm' ? KIND_MONTH : *r->text == 'w' ? KIND_WEEK : KIND_DATE;
    cal.limited = parse(first + 1, &cal.first) | parse(last + 1, &cal.last) << 1;
    cal.over = HIT_NONE;
    cal.done = done;
    if(!r->value || !parse(r->value, &cal.day))
        cal.day = cal.today;
    if(!allowed(cal.day))
        cal.day = (cal.limited & 1) && cal.day < cal.first ? cal.first : cal.last;
    int h = height(), x = r->x, y = r->y + r->h;
    if(y + h > page.h && r->y >= h) y = r->y - h;
    if(y + h > page.h) y = page.h - h;
    if(x + WIDTH > page.w) x = page.w - WIDTH;
    if(x < 0) x = 0;
    if(y < 0) y = 0;
    cal.open = 1;
    gui_widget_init(&cal.widget, &ops, (gui_rect_t){x, y, WIDTH, h});
    gui_widget_attach(&v->widget, &cal.widget);
    gui_widget_focus(&browser_widgets, &cal.widget);
    return 0;
}
gui_widget_t *browser_calendar_widget(void) { return cal.open ? &cal.widget : NULL; }
void browser_calendar_close(void) { close_with(0, 0, 0); }
