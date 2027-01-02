/* What a page asks for: messages, files, lists, menus, the clipboard.
 * Questions to the user come one at a time; those of a page wait inside
 * libweb meanwhile. Interface: browser.h. */
#include "browser.h"
#include <gui_edit.h>
#include <gui_file_dialog.h>
#include <gui_menu.h>
#include <gui_prompt.h>
#include <gui_text.h>
#include <gui_theme.h>
#include <input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static struct { browser_tab_t *tab; web_request_t r; int open; } question;

static void finish(int ok, const char *text) {
    browser_tab_t *t = question.tab;
    int id = question.r.id;
    if(!question.open)
        return;
    question.open = 0;
    question.tab = NULL;
    web_request_free(&question.r);
    if(browser_has(t))
        web_view_answer(t->page, id, ok, text);
    browser_poll();
}

/* ---- alert, confirm, prompt ---- */
static const char *prompt_done(int button, const char *text, void *data) {
    (void)data;
    finish(button == GUI_PROMPT_ACCEPT, text);
    return NULL;
}

/* Breaks lines the way the prompt needs them: at most GUI_PROMPT_LINES of 60 characters */
static void wrap(const char *s, char *out, size_t size) {
    size_t n = 0, line = 0, space = 0;
    int lines = 1;
    while(*s && n + 5 < size) {
        if(*s == '\n' || (line >= 60 && !((unsigned char)*s >> 6 == 2))) {
            if(lines == GUI_PROMPT_LINES)
                break;
            lines++;
            if(*s != '\n' && space) {
                out[space] = '\n';
                line = n - space - 1;
            } else {
                out[n++] = '\n';
                line = 0;
                if(*s == '\n') s++;
            }
            space = 0;
            continue;
        }
        if(*s == ' ')
            space = n;
        line += (unsigned char)*s >> 6 != 2;
        out[n++] = *s++;
    }
    out[n] = 0;
}

static int ask_text(const web_request_t *r, const browser_tab_t *t) {
    static char message[2048];
    char title[96], host[72] = "This page";
    const char *h = strstr(t->state.url, "://");
    if(h && h[3] && h[3] != '/')
        snprintf(host, sizeof(host), "%.*s", (int)strcspn(h + 3, "/?#"), h + 3);
    snprintf(title, sizeof(title), "%s says", host);
    wrap(r->text ? r->text : "", message, sizeof(message));
    gui_prompt_t p = {
        .title = title, .message = message, .accept = r->kind == WEB_ASK_ALERT ? NULL : "OK",
        .text = r->kind == WEB_ASK_PROMPT ? (r->value ? r->value : "") : NULL,
    };
    return gui_prompt_open(browser_window, &p, prompt_done, NULL);
}

/* ---- files ---- */
static void saved(const char *path, void *data) {
    (void)data;
    char note[200];
    if(path) {
        FILE *f = fopen(path, "wb");
        int bad = !f || fwrite(question.r.data, 1, question.r.size, f) != question.r.size;
        if(f && fclose(f))
            bad = 1;
        snprintf(note, sizeof(note), bad ? "Cannot write %.150s" : "Saved %.150s", path);
        browser_say(note);
    }
    finish(path != NULL, NULL);
}

static int ask_save(web_request_t *r) {
    char name[128];
    size_t n = 0;
    for(const char *c = r->text ? r->text : ""; *c && n + 1 < sizeof(name); c++)
        if((unsigned char)*c >= 0x20 && *c != '/' && *c != 0x7f)
            name[n++] = *c;
    while(n && (unsigned char)name[n - 1] >= 0x80 && n + 1 == sizeof(name))
        n--;    /* no half of a character at the end */
    name[n] = 0;
    return gui_save_file(browser_window, getenv("HOME"), name[0] && name[0] != '.' ? name : "download", NULL, 0, saved, NULL);
}

static void chosen(const char *path, void *data) {
    (void)data;
    finish(path != NULL, path);
}

/* The accept attribute (file name endings, MIME types) as a filter of the file dialog */
static int ask_file(const web_request_t *r) {
    static const struct { const char *type, *patterns; } types[] = {
        {"image/*", "*.png;*.jpg;*.jpeg;*.gif;*.webp;*.svg;*.bmp"}, {"audio/*", "*.mp3;*.wav;*.flac;*.ogg"},
        {"video/*", "*.mp4;*.mkv;*.webm;*.avi"}, {"text/*", "*.txt;*.md;*.html;*.css;*.csv"},
        {"image/jpeg", "*.jpg;*.jpeg"}, {"text/plain", "*.txt"}, {"image/svg+xml", "*.svg"}, {"application/json", "*.json"},
        {"application/pdf", "*.pdf"}, {"application/zip", "*.zip"},
    };
    char patterns[400] = "";
    size_t n = 0;
    for(const char *c = r->value ? r->value : ""; *c;) {
        size_t k = strcspn(c, ",");
        const char *s = c;
        size_t len = k;
        c += k + (c[k] != 0);
        while(len && *s == ' ') { s++; len--; }
        while(len && s[len - 1] == ' ') len--;
        const char *found = NULL;
        for(size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++)
            if(strlen(types[i].type) == len && !strncasecmp(types[i].type, s, len))
                found = types[i].patterns;
        const char *slash = memchr(s, '/', len);
        if(found)
            n += (size_t)snprintf(patterns + n, sizeof(patterns) - n, "%s%s", n ? ";" : "", found);
        else if(len > 1 && (*s == '.' || slash)) {
            const char *e = *s == '.' ? s + 1 : slash + 1;
            n += (size_t)snprintf(patterns + n, sizeof(patterns) - n, "%s*.%.*s", n ? ";" : "", (int)(s + len - e), e);
        }
        if(n >= sizeof(patterns))
            n = sizeof(patterns) - 1;
    }
    gui_file_filter_t filters[] = {{"Files for this page", patterns}, {"All files", "*"}};
    return gui_open_file(browser_window, NULL, n ? filters : filters + 1, n ? 2 : 1, chosen, NULL);
}

/* ---- the list of a <select>, over the page ---- */
#define ROW 24
#define LIST_MIN 120
static struct {
    gui_widget_t widget;
    char **lines;
    int count, hot, first, rows;
} list;

static void list_close(int answer) {
    char number[16];
    gui_widget_t *page = list.widget.parent;
    for(int i = 0; i < list.count; i++)
        free(list.lines[i]);
    free(list.lines);
    list.lines = NULL;
    list.count = 0;
    gui_widget_detach(&list.widget);
    if(page)
        gui_widget_focus(&browser_widgets, page);
    snprintf(number, sizeof(number), "%d", answer);
    finish(answer >= 0, number);
}

static int can_choose(int i) { return i >= 0 && i < list.count && list.lines[i][0] != '-' && list.lines[i][0] != '!'; }

static void list_move(int step) {
    int i = list.hot, to = list.hot;
    for(int left = step < 0 ? -step : step; left; i += step < 0 ? -1 : 1) {
        if(i + (step < 0 ? -1 : 1) < 0 || i + (step < 0 ? -1 : 1) >= list.count)
            break;
        if(can_choose(i + (step < 0 ? -1 : 1))) {
            to = i + (step < 0 ? -1 : 1);
            left--;
        }
    }
    list.hot = to;
    if(to < list.first) list.first = to;
    if(to >= list.first + list.rows) list.first = to - list.rows + 1;
    gui_widget_invalidate(&list.widget);
}

static void list_paint(gui_widget_t *w, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    const uint32_t *c = gui_theme_default()->colors;
    (void)w;
    if(!(state & GUI_WIDGET_FOCUSED) && !list.count)
        return;
    gui_render_fill(r, b, c[GUI_COLOR_BORDER]);
    gui_render_fill(r, (gui_rect_t){b.x + 1, b.y + 1, b.w - 2, b.h - 2}, c[GUI_COLOR_SURFACE]);
    for(int i = 0; i < list.rows && list.first + i < list.count; i++) {
        const char *s = list.lines[list.first + i];
        gui_rect_t row = {b.x + 1, b.y + 1 + i * ROW, b.w - 2, ROW};
        int hot = list.first + i == list.hot;
        if(hot)
            gui_render_fill(r, row, c[GUI_COLOR_ACCENT]);
        gui_render_text(r, row.x + (s[0] == '-' ? 8 : 16), row.y + (ROW - 16) / 2, row.w - 24, s + 1,
                        hot ? c[GUI_COLOR_ACCENT_TEXT] : c[can_choose(list.first + i) ? GUI_COLOR_TEXT : GUI_COLOR_MUTED], 1);
    }
    if(list.rows < list.count) {
        int room = b.h - 4, size = room * list.rows / list.count;
        if(size < 16) size = 16;
        gui_render_fill(r, (gui_rect_t){b.x + b.w - 6, b.y + 2 + (room - size) * list.first / (list.count - list.rows), 4, size}, c[GUI_COLOR_MUTED]);
    }
}

static int list_event(gui_widget_t *w, const gui_event_t *e) {
    gui_rect_t b = gui_widget_window_bounds(w);
    int inside = e->x >= b.x && e->x < b.x + b.w && e->y >= b.y && e->y < b.y + b.h, at = list.first + (e->y - b.y - 1) / ROW;
    switch(e->type) {
    case GUI_MOTION:
        if(inside && can_choose(at) && at != list.hot) {
            list.hot = at;
            gui_widget_invalidate(w);
        }
        return 1;
    case GUI_BUTTON:
        if(e->code == BTN_LEFT && !e->value && inside && can_choose(at))
            list_close(at);
        return 1;
    case GUI_WHEEL:
        list.first -= e->value * 3;
        if(list.first > list.count - list.rows) list.first = list.count - list.rows;
        if(list.first < 0) list.first = 0;
        gui_widget_invalidate(w);
        return 1;
    case GUI_KEY:
        if(!e->value)
            return 1;
        switch(e->code) {
        case KC_ESC: case KC_TAB: list_close(-1); break;
        case KC_ENTER: case KC_KPENTER: case KC_SPACE: list_close(can_choose(list.hot) ? list.hot : -1); break;
        case KC_UP: list_move(-1); break;
        case KC_DOWN: list_move(1); break;
        case KC_PAGEUP: list_move(-list.rows); break;
        case KC_PAGEDOWN: list_move(list.rows); break;
        case KC_HOME: list_move(-list.count); break;
        case KC_END: list_move(list.count); break;
        default:    /* the next line that starts with this letter */
            if(e->ch >= 0x80 || e->ch <= 0x20)
                break;
            for(int k = 1; k <= list.count; k++) {
                int i = (list.hot + k + list.count) % list.count;
                if(can_choose(i) && strncasecmp(list.lines[i] + 1, (char[]){(char)e->ch, 0}, 1) == 0) {
                    list.hot = i;
                    list_move(0);
                    break;
                }
            }
        }
        return 1;
    }
    return 0;
}

static int ask_select(const web_request_t *r, browser_view_t *v) {
    static const gui_widget_ops_t ops = {.paint = list_paint, .event = list_event, .focusable = 1, .wants_tab = 1, .drags = 1};
    gui_rect_t page = v->widget.bounds;
    int count = 1, width = r->w;
    for(const char *c = r->text; *c; c++)
        count += *c == '\n';
    list.lines = calloc((size_t)count, sizeof(*list.lines));
    if(!list.lines)
        return -1;
    list.count = 0;
    list.hot = -1;
    for(const char *c = r->text; *c;) {
        size_t n = strcspn(c, "\n");
        char *s = strndup(c, n);
        if(!s)
            break;
        if(n && *s == '*')
            list.hot = list.count;
        int w = n ? gui_text_width(s + 1, 1) + 34 : 0;
        if(w > width)
            width = w;
        if(n)
            list.lines[list.count++] = s;
        else
            free(s);
        c += n + (c[n] != 0);
    }
    if(!list.count)
        return free(list.lines), -1;
    if(width < LIST_MIN) width = LIST_MIN;
    if(width > page.w) width = page.w;
    int below = page.h - r->y - r->h, above = r->y, room = below >= list.count * ROW + 2 || below >= above ? below : above;
    list.rows = (room - 2) / ROW;
    if(list.rows > 16) list.rows = 16;
    if(list.rows > list.count) list.rows = list.count;
    if(list.rows < 1) list.rows = 1;
    int height = list.rows * ROW + 2, x = r->x, y = room == below ? r->y + r->h : r->y - height;
    if(x + width > page.w) x = page.w - width;
    if(x < 0) x = 0;
    list.first = list.hot - list.rows / 2;
    if(list.first > list.count - list.rows) list.first = list.count - list.rows;
    if(list.first < 0) list.first = 0;
    gui_widget_init(&list.widget, &ops, (gui_rect_t){x, y, width, height});
    gui_widget_attach(&v->widget, &list.widget);
    gui_widget_focus(&browser_widgets, &list.widget);
    return 0;
}

/* ---- the context menu ---- */
enum { MENU_LINK_OPEN = 1, MENU_LINK_COPY, MENU_LINK_SAVE, MENU_IMAGE_OPEN, MENU_IMAGE_COPY, MENU_IMAGE_SAVE,
       MENU_BACK, MENU_FORWARD, MENU_RELOAD, MENU_CUT, MENU_COPY, MENU_PASTE, MENU_ALL, MENU_PRINT };

static struct { browser_tab_t *tab; char *link, *image; } menu_for;

static void paste(browser_tab_t *t) {
    size_t n;
    char *text = gui_clipboard_get(&n);
    if(text)
        web_view_paste(t->page, text);
    free(text);
}

static void menu_command(int id, void *data) {
    browser_tab_t *t = menu_for.tab;
    (void)data;
    if(!browser_has(t))
        return;
    switch(id) {
    case MENU_LINK_OPEN: browser_open(menu_for.link, 0); break;
    case MENU_LINK_COPY: gui_clipboard_set(menu_for.link, strlen(menu_for.link)); break;
    case MENU_LINK_SAVE: web_view_save(t->page, menu_for.link, NULL); break;
    case MENU_IMAGE_OPEN: browser_open(menu_for.image, 1); break;
    case MENU_IMAGE_COPY: gui_clipboard_set(menu_for.image, strlen(menu_for.image)); break;
    case MENU_IMAGE_SAVE: web_view_save(t->page, menu_for.image, NULL); break;
    case MENU_BACK: web_view_history(t->page, -1); break;
    case MENU_FORWARD: web_view_history(t->page, 1); break;
    case MENU_RELOAD: web_view_reload(t->page, 0); break;
    case MENU_CUT: web_view_do(t->page, WEB_DO_CUT); break;
    case MENU_COPY: web_view_do(t->page, WEB_DO_COPY); break;
    case MENU_PASTE: paste(t); break;
    case MENU_PRINT: web_view_do(t->page, WEB_DO_PRINT); break;
    case MENU_ALL: web_view_do(t->page, WEB_DO_SELECT_ALL); break;
    }
}

static void open_menu(browser_tab_t *t, web_request_t *r, browser_view_t *v) {
    gui_menu_item_t items[16];
    int n = 0, text = r->text && *r->text;
    gui_rect_t b = gui_widget_window_bounds(&v->widget);
    free(menu_for.link);
    free(menu_for.image);
    menu_for.tab = t;
    menu_for.link = r->url;
    menu_for.image = r->value;
    r->url = r->value = NULL;
    if(menu_for.link) {
        items[n++] = (gui_menu_item_t){"Open link in new tab", NULL, MENU_LINK_OPEN, 0};
        items[n++] = (gui_menu_item_t){"Copy link address", NULL, MENU_LINK_COPY, 0};
        items[n++] = (gui_menu_item_t){"Save link as...", NULL, MENU_LINK_SAVE, 0};
        items[n++] = (gui_menu_item_t)GUI_MENU_SEP;
    }
    if(menu_for.image) {
        items[n++] = (gui_menu_item_t){"Open image in new tab", NULL, MENU_IMAGE_OPEN, 0};
        items[n++] = (gui_menu_item_t){"Copy image address", NULL, MENU_IMAGE_COPY, 0};
        items[n++] = (gui_menu_item_t){"Save image as...", NULL, MENU_IMAGE_SAVE, 0};
        items[n++] = (gui_menu_item_t)GUI_MENU_SEP;
    }
    if(r->flag) {
        items[n++] = (gui_menu_item_t){"Cut", "Ctrl+X", MENU_CUT, text ? 0 : GUI_MENU_DISABLED};
        items[n++] = (gui_menu_item_t){"Copy", "Ctrl+C", MENU_COPY, text ? 0 : GUI_MENU_DISABLED};
        items[n++] = (gui_menu_item_t){"Paste", "Ctrl+V", MENU_PASTE, gui_clipboard_has_text() ? 0 : GUI_MENU_DISABLED};
    } else {
        if(!n) {
            items[n++] = (gui_menu_item_t){"Back", "Alt+Left", MENU_BACK, t->state.can_back ? 0 : GUI_MENU_DISABLED};
            items[n++] = (gui_menu_item_t){"Forward", "Alt+Right", MENU_FORWARD, t->state.can_forward ? 0 : GUI_MENU_DISABLED};
            items[n++] = (gui_menu_item_t){"Reload", "Ctrl+R", MENU_RELOAD, 0};
            items[n++] = (gui_menu_item_t){"Print to PDF...", "Ctrl+P", MENU_PRINT, 0};
            items[n++] = (gui_menu_item_t)GUI_MENU_SEP;
        }
        items[n++] = (gui_menu_item_t){"Copy", "Ctrl+C", MENU_COPY, text ? 0 : GUI_MENU_DISABLED};
    }
    items[n++] = (gui_menu_item_t){"Select all", "Ctrl+A", MENU_ALL, 0};
    gui_menu_open(browser_window, b.x + r->x, b.y + r->y, items, n, menu_command, NULL);
}

/* ---- */
void browser_ask(browser_tab_t *t, browser_view_t *v) {
    web_request_t r;
    while(!question.open && browser_has(t) && web_view_request(t->page, &r)) {
        int failed = 0;
        switch(r.kind) {
        case WEB_ASK_OPEN: {
            browser_tab_t *n = browser_open(r.url, t == browser_tab());
            if(n)
                n->opened = 1;
            break;
        }
        case WEB_ASK_COPY:
            if(r.text && *r.text && gui_clipboard_set(r.text, strlen(r.text)))
                browser_say("Cannot copy the text");
            break;
        case WEB_ASK_PASTE: {
            size_t n;
            char *text = gui_clipboard_get(&n);
            web_view_answer(t->page, r.id, text != NULL, text);
            free(text);
            break;
        }
        case WEB_ASK_MENU:
            if(t == browser_tab())
                open_menu(t, &r, v);
            break;
        case WEB_ASK_CLOSE:
            if(t->opened) {
                web_request_free(&r);
                browser_close(t);
                return;
            }
            break;
        default:
            browser_show(t);
            question.open = 1;
            question.tab = t;
            question.r = r;
            failed = r.kind == WEB_ASK_DOWNLOAD ? ask_save(&question.r) : r.kind == WEB_ASK_FILES ? ask_file(&question.r) :
                     r.kind == WEB_ASK_SELECT ? ask_select(&question.r, v) :
                     r.kind == WEB_ASK_DATE ? browser_calendar(&question.r, v, finish) : ask_text(&question.r, t);
            if(failed)
                finish(0, NULL);
            continue;
        }
        web_request_free(&r);
    }
}

int browser_asking(void) { return question.open; }
int browser_ask_event(const gui_event_t *e) {
    /* A press anywhere else closes the list or the calendar */
    gui_widget_t *over = list.count ? &list.widget : browser_calendar_widget();
    if(over && e->win == browser_window->id) {
        gui_rect_t b = gui_widget_window_bounds(over);
        if((e->type == GUI_BUTTON && e->value && (e->x < b.x || e->x >= b.x + b.w || e->y < b.y || e->y >= b.y + b.h)) ||
           e->type == GUI_RESIZE || (e->type == GUI_FOCUS && !e->value)) {
            if(list.count)
                list_close(-1);
            else
                browser_calendar_close();
            return e->type == GUI_BUTTON;
        }
    }
    return gui_prompt_event(e);
}

void browser_ask_cancel(const browser_tab_t *t) {
    if(menu_for.tab == t || !t) {
        gui_menu_cancel(menu_command, NULL);
        menu_for.tab = NULL;
    }
    if(!question.open || (t && question.tab != t))
        return;
    if(list.count) {
        list_close(-1);
        return;
    }
    if(browser_calendar_widget()) {
        browser_calendar_close();
        return;
    }
    gui_prompt_close();
    gui_file_dialog_close();
    finish(0, NULL);
}
