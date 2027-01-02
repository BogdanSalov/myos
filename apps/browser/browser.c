/* The window of the Web Browser: tabs, the address field, commands, settings
 * and the loop. What the other files do: browser.h. */
#include "browser.h"
#include <gui_event_route.h>
#include <gui_file_dialog.h>
#include <gui_menu.h>
#include <gui_status_bar.h>
#include <gui_theme.h>
#include <input.h>
#include <libsys.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define TAB_MAX GUI_TABS_MAX
#define TOOL    34              /* the tool bar starts here, under the tabs */
#define CONTENT (TOOL + 42)
#define STATUS  24
#define FIND_W  300

gui_window_t *browser_window;
gui_widgets_t browser_widgets;
static web_engine_t *engine;
static mx_handle_t wake;
static gui_redraw_t redraw;
static browser_view_t view;
static browser_tab_t *pages[TAB_MAX];
static int active, count, done, again, scripts = 1, focused = -1;
static int pending_command;
static gui_event_listener_t shortcuts;
static gui_panel_t top_panel;
static gui_status_bar_t status_bar;
static gui_tabs_t tabs;
static gui_text_field_t address, find;
static gui_button_t back_button, forward_button, reload_button, menu_button;
static char address_text[2048], find_text[128], status_text[256], said[256], detail_text[32];

enum { CMD_NEW = 100, CMD_CLOSE, CMD_OPEN, CMD_QUIT, CMD_BACK, CMD_FORWARD, CMD_RELOAD, CMD_RELOAD_ALL, CMD_STOP,
       CMD_ADDRESS, CMD_ZOOM_IN, CMD_ZOOM_OUT, CMD_ZOOM_OFF, CMD_SCRIPTS, CMD_PRINT, CMD_FIND, CMD_FIND_NEXT, CMD_FIND_BACK,
       CMD_FIND_CLOSE, CMD_NEXT_TAB, CMD_LAST_TAB };

browser_tab_t *browser_tab(void) { return count ? pages[active] : NULL; }
void browser_poll(void) { again = 1; }
int browser_has(const browser_tab_t *t) {
    for(int i = 0; i < count; i++)
        if(pages[i] == t)
            return 1;
    return 0;
}

/* ---- settings: ~/.browser, beside what sites keep there ---- */
static const char *folder(void) {
    static char path[256];
    const char *home = getenv("HOME");
    if(!home || home[0] != '/' || snprintf(path, sizeof(path), "%s/.browser", home) >= (int)sizeof(path))
        return NULL;
    return path;
}
static FILE *settings(const char *mode) {
    char name[300];
    if(!folder())
        return NULL;
    snprintf(name, sizeof(name), "%s/settings", folder());
    return fopen(name, mode);
}
static char languages[128] = "en-US,en";
static void load_settings(void) {
    char line[200];
    FILE *f = fopen("/config/input/keyboard.cfg", "r");
    /* Who types in a language reads it: sites get it first */
    while(f && fgets(line, sizeof(line), f))
        if(!strncmp(line, "layouts", 7) && strstr(line, "ua"))
            strcpy(languages, "uk,en-US,en");
    if(f)
        fclose(f);
    f = settings("r");
    while(f && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = 0;
        if(!strncmp(line, "scripts=", 8))
            scripts = atoi(line + 8);
        else if(!strncmp(line, "languages=", 10))
            snprintf(languages, sizeof(languages), "%.120s", line + 10);
    }
    if(f)
        fclose(f);
}
static void save_settings(void) {
    FILE *f = settings("w");
    if(!f)
        return;
    fprintf(f, "scripts=%d\nlanguages=%s\n", scripts, languages);
    fclose(f);
}

/* ---- what the window shows about the page ---- */
static void show_status(void) {
    browser_tab_t *t = browser_tab();
    const char *s = t->state.status[0] ? t->state.status : t->state.loading ? "Loading..." : said;
    if(strcmp(s, status_text)) {
        snprintf(status_text, sizeof(status_text), "%s", s);
        gui_status_bar_set_text(&status_bar, status_text);
    }
    char detail[32];
    int percent = (int)(t->zoom * 100 + 0.5f);
    snprintf(detail, sizeof(detail), percent == 100 ? "%s" : "%s  %d%%", t->state.http_status >= 400 ? "error" : t->state.secure ? "https" : "", percent);
    if(strcmp(detail, detail_text)) {
        strcpy(detail_text, detail);
        gui_status_bar_set_detail(&status_bar, detail_text);
    }
}
void browser_say(const char *text) {
    snprintf(said, sizeof(said), "%s", text);
    if(count)
        show_status();
}
static void show_buttons(void) {
    browser_tab_t *t = browser_tab();
    gui_button_set_disabled(&back_button, !t->state.can_back);
    gui_button_set_disabled(&forward_button, !t->state.can_forward);
    gui_button_set_icon(&reload_button, t->state.loading ? "x" : "refresh");
}
static void show_address(void) {
    const char *url = browser_tab()->state.url;
    gui_text_field_set_text(&address, strcmp(url, "about:blank") ? url : "");
}

/* The size and place of the window, when a page doesn't know them yet */
static int full; /* the page has the whole screen */
static void fit(browser_tab_t *t) {
    gui_rect_t b = view.widget.bounds;
    gui_window_metrics_t m = {.width = browser_window->canvas.width, .height = browser_window->canvas.height};
    gui_get_window_metrics(browser_window, &m);
    if(!m.screen_width)
        gui_screen_size(&m.screen_width, &m.screen_height);
    if(m.x != t->x || m.y != t->y || b.w != t->width || b.h != t->height) {
        web_screen_t s = {m.x, m.y, m.width, m.height, m.screen_width, m.screen_height,
                          m.avail_width ? m.avail_width : m.screen_width, m.avail_height ? m.avail_height : m.screen_height};
        web_view_screen(t->page, &s);
        t->x = m.x;
        t->y = m.y;
    }
    if(b.w != t->width || b.h != t->height || t->scale != t->zoom) {
        t->width = b.w;
        t->height = b.h;
        t->scale = t->zoom;
        web_view_resize(t->page, b.w, b.h, t->zoom);
        gui_widget_invalidate(&view.widget);
    }
}

/* A film or a game wants the whole screen: nothing but the page is shown then */
static void show_full(void) {
    int on = browser_tab()->state.fullscreen;
    if(on == full)
        return;
    full = on;
    gui_set_fullscreen(browser_window, on);
    gui_widget_t *around[] = {&top_panel.widget, &status_bar.widget, &tabs.widget, &back_button.widget, &forward_button.widget,
                              &reload_button.widget, &address.widget, &menu_button.widget};
    for(size_t i = 0; i < sizeof(around) / sizeof(around[0]); i++)
        gui_widget_set_hidden(around[i], on);
    gui_widget_place(&view.widget, (gui_place_t){GUI_START(0), GUI_START(on ? 0 : CONTENT), GUI_END(0), GUI_END(on ? 0 : -STATUS)});
    gui_widgets_layout(&browser_widgets);
    if(on)
        gui_widget_focus(&browser_widgets, &view.widget);
    gui_widget_invalidate(&browser_widgets.root);
}

/* ---- tabs ---- */
static void woken(void *unused) { (void)unused; mx_object_signal(wake, 0, MX_SIGNAL_SIGNALED); }

static void show_tab(void) {
    browser_tab_t *t = browser_tab();
    for(int i = 0; i < count; i++)
        if(pages[i] != t)
            web_view_show(pages[i]->page, 0);
    fit(t);
    web_view_show(t->page, 1);
    web_view_focus(t->page, focused > 0);
    said[0] = 0;
    gui_set_title(browser_window, t->label);
    show_address();
    show_buttons();
    show_status();
    gui_widget_invalidate(&view.widget);
    browser_poll();
}
static void tab_changed(gui_tabs_t *strip, int index) {
    (void)strip;
    browser_view_leave(&view);
    active = index;
    show_tab();
}
browser_tab_t *browser_open(const char *url, int show) {
    browser_tab_t *t = count < TAB_MAX ? calloc(1, sizeof(*t)) : NULL;
    if(!t || !(t->page = web_view_create(engine, woken, NULL))) {
        free(t);
        browser_say("No more tabs can be opened");
        return NULL;
    }
    snprintf(t->label, sizeof(t->label), "New tab");
    t->zoom = 1;
    web_view_scripts(t->page, scripts);
    pages[count] = t;
    gui_tabs_add(&tabs, t->label, NULL);
    count++;
    if(count == 1) {
        active = 0;
        show_tab();
    } else {
        fit(t);
        web_view_show(t->page, 0);
        if(show)
            gui_tabs_select(&tabs, count - 1);
    }
    if(url)
        web_view_navigate(t->page, url);
    return t;
}
void browser_show(browser_tab_t *t) {
    for(int i = 0; i < count; i++)
        if(pages[i] == t && i != active)
            gui_tabs_select(&tabs, i);
}
void browser_close(browser_tab_t *t) {
    int index = 0;
    while(index < count && pages[index] != t)
        index++;
    if(index == count)
        return;
    browser_ask_cancel(t);
    if(count == 1) {
        done = 1;
        return;
    }
    for(int i = index; i + 1 < count; i++) {
        pages[i] = pages[i + 1];
        tabs.labels[i] = pages[i]->label;
    }
    count--;
    pages[count] = NULL;
    tabs.count = count;
    tabs.labels[count] = NULL;
    if(index < active || active >= count)
        active--;
    tabs.selected = active;
    tabs.hot_tab = -1;
    view.inside = 0;
    gui_widget_invalidate(&tabs.widget);
    show_tab();
    web_view_destroy(t->page);
    free(t);
}
static void focus_address(void) {
    gui_widget_focus(&browser_widgets, &address.widget);
    address.anchor = 0;
    address.cursor = address.length;
    gui_widget_invalidate(&address.widget);
}
static void new_tab(void) {
    if(browser_open(NULL, 1))
        focus_address();
}
static void tabs_add(gui_tabs_t *strip) { (void)strip; new_tab(); }
static void tabs_close(gui_tabs_t *strip, int index) { (void)strip; if(index >= 0 && index < count) browser_close(pages[index]); }

enum { TAB_NEW = 1, TAB_RELOAD, TAB_CLOSE, TAB_OTHERS, TAB_RIGHT };
static void tab_command(int id, void *data) {
    browser_tab_t *t = data;
    if(id == TAB_NEW)
        new_tab();
    if(!browser_has(t))
        return;
    if(id == TAB_RELOAD)
        web_view_reload(t->page, 0);
    else if(id == TAB_CLOSE)
        browser_close(t);
    else if(id == TAB_OTHERS || id == TAB_RIGHT)
        for(int i = count - 1; i >= 0; i--) {
            if(pages[i] == t) {
                if(id == TAB_RIGHT) break;
            } else {
                browser_close(pages[i]);
            }
        }
}
static int tab_menu(gui_widget_t *widget, int x, int y) {
    (void)widget;
    int i = gui_tabs_at(&tabs, x, y);
    if(i < 0)
        return 0;
    gui_menu_item_t items[] = {
        {"New tab", "Ctrl+T", TAB_NEW, count >= TAB_MAX ? GUI_MENU_DISABLED : 0},
        {"Reload", NULL, TAB_RELOAD, 0},
        GUI_MENU_SEP,
        {"Close tab", "Ctrl+W", TAB_CLOSE, 0},
        {"Close other tabs", NULL, TAB_OTHERS, count <= 1 ? GUI_MENU_DISABLED : 0},
        {"Close tabs to the right", NULL, TAB_RIGHT, i == count - 1 ? GUI_MENU_DISABLED : 0}
    };
    return gui_menu_open(browser_window, x, y, items, 6, tab_command, pages[i]) == 0;
}

/* ---- commands ---- */
static void open_address(const char *typed) {
    char *url = NULL;
    if(typed[0] == '/') {   /* a file: '%', '#' and '?' are ordinary characters in its name */
        url = malloc(strlen(typed) * 3 + 8);
        char *o = url ? stpcpy(url, "file://") : NULL;
        for(const char *c = typed; o && *c; c++) {
            if(strchr("%#? ", *c))
                o += sprintf(o, "%%%02X", *c);
            else
                *o++ = *c;
        }
        if(o)
            *o = 0;
    } else {
        url = web_address(typed);
    }
    if(!url) {
        browser_say("This is not an address");
        return;
    }
    said[0] = 0;
    web_view_navigate(browser_tab()->page, url);
    gui_text_field_set_text(&address, url);
    gui_widget_focus(&browser_widgets, &view.widget);
    free(url);
}
static void go(void *unused) { (void)unused; open_address(address_text); }
static void chosen(const char *path, void *data) {
    (void)data;
    if(path)
        open_address(path);
}
void browser_zoom(int steps) {
    static const float levels[] = {0.5f, 0.67f, 0.8f, 0.9f, 1, 1.1f, 1.25f, 1.5f, 1.75f, 2, 2.5f, 3};
    int n = (int)(sizeof(levels) / sizeof(levels[0])), i = 0;
    browser_tab_t *t = browser_tab();
    while(i + 1 < n && levels[i] < t->zoom - 0.01f)
        i++;
    i += steps;
    t->zoom = steps ? levels[i < 0 ? 0 : i >= n ? n - 1 : i] : 1;
    fit(t);
    show_status();
}
static void find_now(int backwards) { web_view_find(browser_tab()->page, find_text[0] ? find_text : NULL, backwards); }
static void find_changed(void *unused) { (void)unused; find_now(0); }
static void find_next(void *unused) { (void)unused; find_now(0); }

static unsigned command_state(int id, void *data) {
    browser_tab_t *t = browser_tab();
    (void)data;
    switch(id) {
    case CMD_SCRIPTS: return scripts ? GUI_MENU_CHECKED : 0;
    case CMD_BACK: return t->state.can_back ? 0 : GUI_MENU_DISABLED;
    case CMD_FORWARD: return t->state.can_forward ? 0 : GUI_MENU_DISABLED;
    case CMD_STOP: return t->state.loading ? 0 : GUI_MENU_DISABLED;
    case CMD_NEW: return count >= TAB_MAX ? GUI_MENU_DISABLED : 0;
    case CMD_OPEN: return browser_asking() ? GUI_MENU_DISABLED : 0;
    default: return 0;
    }
}
static void command(int id, void *data) {
    static const gui_file_filter_t filters[] = {{"Web pages", "*.html;*.htm;*.xhtml;*.svg"}, {"All files", "*"}};
    browser_tab_t *t = browser_tab();
    (void)data;
    if(command_state(id, NULL) & GUI_MENU_DISABLED)
        return;
    switch(id) {
    case CMD_NEW: new_tab(); break;
    case CMD_CLOSE: browser_close(t); break;
    case CMD_OPEN:
        if(gui_open_file(browser_window, NULL, filters, 2, chosen, NULL))
            browser_say("Cannot open the file dialog");
        break;
    case CMD_QUIT: done = 1; break;
    case CMD_BACK: web_view_history(t->page, -1); break;
    case CMD_FORWARD: web_view_history(t->page, 1); break;
    case CMD_RELOAD: web_view_reload(t->page, 0); break;
    case CMD_RELOAD_ALL: web_view_reload(t->page, 1); break;
    case CMD_STOP: web_view_stop(t->page); break;
    case CMD_ADDRESS: focus_address(); break;
    case CMD_ZOOM_IN: browser_zoom(1); break;
    case CMD_ZOOM_OUT: browser_zoom(-1); break;
    case CMD_ZOOM_OFF: browser_zoom(0); break;
    case CMD_SCRIPTS:
        scripts = !scripts;
        for(int i = 0; i < count; i++)
            web_view_scripts(pages[i]->page, scripts);
        save_settings();
        web_view_reload(t->page, 0);
        break;
    case CMD_PRINT: web_view_do(t->page, WEB_DO_PRINT); break;
    case CMD_FIND:
        gui_widget_set_hidden(&find.widget, 0);
        gui_widget_focus(&browser_widgets, &find.widget);
        find.anchor = 0;
        find.cursor = find.length;
        gui_widget_invalidate(&find.widget);
        break;
    case CMD_FIND_NEXT: find_now(0); break;
    case CMD_FIND_BACK: find_now(1); break;
    case CMD_FIND_CLOSE:
        gui_widget_set_hidden(&find.widget, 1);
        gui_widget_focus(&browser_widgets, &view.widget);
        web_view_find(t->page, NULL, 0);
        break;
    case CMD_NEXT_TAB: gui_tabs_select(&tabs, (active + 1) % count); break;
    case CMD_LAST_TAB: gui_tabs_select(&tabs, (active + count - 1) % count); break;
    }
}
static void back(void *u) { (void)u; command(CMD_BACK, NULL); }
static void forward(void *u) { (void)u; command(CMD_FORWARD, NULL); }
static void reload_or_stop(void *u) { (void)u; command(browser_tab()->state.loading ? CMD_STOP : CMD_RELOAD, NULL); }
static void main_menu(void *unused) {
    (void)unused;
    static const gui_menu_item_t items[] = {
        {"New tab", "Ctrl+T", CMD_NEW, 0}, {"Close tab", "Ctrl+W", CMD_CLOSE, 0},
        {"Open file", "Ctrl+O", CMD_OPEN, 0}, GUI_MENU_SEP,
        {"Reload", "Ctrl+R", CMD_RELOAD, 0}, {"Stop", "Esc", CMD_STOP, 0}, {"Find in page", "Ctrl+F", CMD_FIND, 0},
        {"Print to PDF...", "Ctrl+P", CMD_PRINT, 0},
        {"Zoom in", "Ctrl++", CMD_ZOOM_IN, 0}, {"Zoom out", "Ctrl+-", CMD_ZOOM_OUT, 0}, {"Actual size", "Ctrl+0", CMD_ZOOM_OFF, 0},
        GUI_MENU_SEP, {"JavaScript", NULL, CMD_SCRIPTS, 0}, GUI_MENU_SEP,
        {"Exit", "Ctrl+Q", CMD_QUIT, 0}
    };
    gui_rect_t r = gui_widget_window_bounds(&menu_button.widget);
    gui_menu_open_state(browser_window, r.x, r.y + r.h, items, (int)(sizeof(items) / sizeof(items[0])), command, command_state, NULL);
}

/* Keys of the browser come before those of the page */
static int shortcut(gui_widget_t *w, const gui_event_t *e, unsigned phase, void *data) {
    (void)w;
    (void)phase;
    (void)data;
    if(e->type == GUI_MOTION && view.inside && browser_widgets.capture != &view.widget) {
        gui_rect_t b = gui_widget_window_bounds(&view.widget);
        if(e->x < b.x || e->y < b.y || e->x >= b.x + b.w || e->y >= b.y + b.h)
            browser_view_leave(&view);
    }
    if(e->type != GUI_KEY || !e->value)
        return 0;
    int id = 0, ctrl = e->mods & INPUT_MOD_CTRL, alt = e->mods & INPUT_MOD_ALT, shift = e->mods & INPUT_MOD_SHIFT;
    int finding = !find.widget.hidden;
    if(ctrl && !alt) {
        switch(e->code) {
        case KC_T: id = CMD_NEW; break;
        case KC_W: id = CMD_CLOSE; break;
        case KC_O: id = CMD_OPEN; break;
        case KC_Q: id = CMD_QUIT; break;
        case KC_L: id = CMD_ADDRESS; break;
        case KC_R: id = shift ? CMD_RELOAD_ALL : CMD_RELOAD; break;
        case KC_P: id = CMD_PRINT; break;
        case KC_F: id = CMD_FIND; break;
        case KC_G: id = shift ? CMD_FIND_BACK : CMD_FIND_NEXT; break;
        case KC_0: case KC_KP0: id = CMD_ZOOM_OFF; break;
        case KC_EQUAL: case KC_KPPLUS: id = CMD_ZOOM_IN; break;
        case KC_MINUS: case KC_KPMINUS: id = CMD_ZOOM_OUT; break;
        case KC_PAGEDOWN: id = CMD_NEXT_TAB; break;
        case KC_PAGEUP: id = CMD_LAST_TAB; break;
        }
    } else if(alt && !ctrl) {
        if(e->code == KC_LEFT) id = CMD_BACK;
        else if(e->code == KC_RIGHT) id = CMD_FORWARD;
    } else if(!ctrl && !alt) {
        if(e->code == KC_ESC && full)
            return 0; /* the page leaves the full screen */
        if(e->code == KC_F5) id = CMD_RELOAD;
        else if(e->code == KC_F3) id = shift ? CMD_FIND_BACK : CMD_FIND_NEXT;
        else if(e->code == KC_ESC && finding) id = CMD_FIND_CLOSE;
        else if(e->code == KC_ESC && browser_tab()->state.loading) id = CMD_STOP;
        else if(e->code == KC_ESC && browser_widgets.focus == &address.widget) {
            show_address();
            return 1;
        }
    }
    if(!id)
        return 0;
    /* A command may detach widgets: it runs after the route of the event */
    pending_command = id;
    return 1;
}

/* ---- the loop ---- */
static void look(void) { /* at what the pages have to tell */
    again = 0;
    for(int i = 0; i < count; i++) {
        browser_tab_t *t = pages[i];
        web_state_t now;
        char label[64];
        web_view_state(t->page, &now);
        int moved = strcmp(now.url, t->state.url) != 0, changed = memcmp(&now, &t->state, sizeof(now)) != 0;
        t->state = now;
        size_t n = (size_t)snprintf(label, sizeof(label), "%.60s", now.title[0] ? now.title : strcmp(now.url, "about:blank") && now.url[0] ? now.url : "New tab");
        while(n && ((unsigned char)label[n - 1] & 0xc0) == 0x80 && n == 60) /* no half of a character at the end */
            label[--n] = 0;
        if(strcmp(label, t->label)) {
            strcpy(t->label, label);
            gui_widget_invalidate(&tabs.widget);
            if(i == active)
                gui_set_title(browser_window, t->label);
        }
        if(i == active && changed) {
            if(moved && (browser_widgets.focus != &address.widget || now.url[0]))
                show_address();
            show_buttons();
            show_status();
        }
    }
    show_full();
    browser_view_damage(&view, &redraw);
    for(int i = 0; i < count && !done; i++)
        browser_ask(pages[i], &view);
}
static void draw(gui_window_t *w, gui_renderer_t *r) {
    (void)w;
    gui_widgets_paint(&browser_widgets, r);
}
static int dispatch(const gui_event_t *e) {
    if(browser_ask_event(e) || e->win != browser_window->id)
        return 0;
    if(e->type == GUI_RESIZE) {
        if(gui_resize(browser_window, e->w, e->h) < 0)
            return -1;
        gui_widgets_layout(&browser_widgets);
    }
    if(e->type == GUI_STATE && full && !(e->value & GUI_STATE_FULLSCREEN)) /* the window was made small again */
        web_view_do(browser_tab()->page, WEB_DO_LEAVE_FULLSCREEN);
    if(!gui_widgets_event(&browser_widgets, e)) {
        if(e->type == GUI_CLOSE)
            done = 1;
        else if(e->type == GUI_ENTER && !e->value)
            browser_view_leave(&view);
    }
    if(pending_command) {
        int id = pending_command;
        pending_command = 0;
        command(id, NULL);
    }
    return 0;
}
static int run(void) {
    gui_renderer_t renderer;
    int result = 0;
    gui_renderer_init_software(&renderer, &browser_window->canvas);
    while(!done && !result) {
        mx_wait_item_t item = {.handle = wake, .waitfor = MX_SIGNAL_SIGNALED};
        gui_event_t e;
        int ready = 0, focus = browser_widgets.active && browser_widgets.focus == &view.widget;
        mx_object_signal(wake, MX_SIGNAL_SIGNALED, 0);  /* clear first, then look */
        look();
        if(done)
            break;
        fit(browser_tab());
        if(focus != focused) {
            focused = focus;
            web_view_focus(browser_tab()->page, focus);
        }
        browser_view_hold();
        result = gui_redraw_render(&redraw, browser_window, &renderer, draw) < 0;
        browser_view_release();
        int wait = again ? 0 : gui_redraw_pending(&redraw) && !browser_window->frame_pending ? 16 : -1;
        if(result || gui_wait_sources(&item, 1, wait, &ready) < 0)
            break;
        for(int i = 0; ready && i < 64 && !done && gui_event(&e, 0) > 0; i++)
            if(dispatch(&e) < 0)
                result = 1;
    }
    gui_renderer_destroy(&renderer);
    return result;
}

static void place(gui_widget_t *w, gui_edge_t l, gui_edge_t t, gui_edge_t r, gui_edge_t b) {
    gui_widget_place(w, (gui_place_t){l, t, r, b});
    gui_widget_attach(&browser_widgets.root, w);
}
static void button(gui_button_t *b, const char *icon, int x, void (*fn)(void *)) {
    gui_button_init_variant(b, (gui_rect_t){0}, NULL, GUI_BUTTON_GHOST, fn, NULL);
    gui_button_set_icon(b, icon);
    place(&b->widget, GUI_START(x), GUI_START(TOOL + 4), GUI_START(x + 34), GUI_START(CONTENT - 4));
}
static void build_window(void) {
    const uint32_t *colors = gui_theme_default()->colors;
    gui_widgets_init(&browser_widgets, browser_window, &redraw);
    gui_panel_init(&top_panel, colors[GUI_COLOR_SURFACE], colors[GUI_COLOR_BORDER], GUI_PANEL_BOTTOM);
    place(&top_panel.widget, GUI_START(0), GUI_START(0), GUI_END(0), GUI_START(CONTENT));
    gui_status_bar_init(&status_bar, (gui_rect_t){0}, status_text, detail_text, 90);
    place(&status_bar.widget, GUI_START(0), GUI_END(-STATUS), GUI_END(0), GUI_END(0));
    gui_event_listen(&shortcuts, &browser_widgets.root, GUI_EVENT_CAPTURE | GUI_EVENT_TARGET, shortcut, NULL);
    gui_tabs_init(&tabs, tab_changed, NULL);
    gui_tabs_set_actions(&tabs, tabs_add, tabs_close);
    tabs.widget.context_menu = tab_menu;
    place(&tabs.widget, GUI_START(0), GUI_START(0), GUI_END(0), GUI_START(TOOL));
    button(&back_button, "arrow-left", 5, back);
    button(&forward_button, "arrow-right", 41, forward);
    button(&reload_button, "refresh", 77, reload_or_stop);
    gui_text_field_init(&address, (gui_rect_t){0}, address_text, sizeof(address_text), 0);
    address.activate = go;
    address.placeholder = "Enter a web address";
    address.background = colors[GUI_COLOR_SURFACE];
    place(&address.widget, GUI_START(118), GUI_START(TOOL + 5), GUI_END(-48), GUI_START(CONTENT - 5));
    gui_button_init_variant(&menu_button, (gui_rect_t){0}, "...", GUI_BUTTON_GHOST, main_menu, NULL);
    place(&menu_button.widget, GUI_END(-42), GUI_START(TOOL + 4), GUI_END(-5), GUI_START(CONTENT - 4));
    browser_view_init(&view);
    place(&view.widget, GUI_START(0), GUI_START(CONTENT), GUI_END(0), GUI_END(-STATUS));
    gui_text_field_init(&find, (gui_rect_t){0}, find_text, sizeof(find_text), 0);
    find.changed = find_changed;
    find.activate = find_next;
    find.placeholder = "Find in page";
    gui_widget_set_hidden(&find.widget, 1);
    place(&find.widget, GUI_END(-FIND_W - 20), GUI_START(CONTENT + 6), GUI_END(-20), GUI_START(CONTENT + 36));
}
static void log_line(const char *level, const char *text) { fprintf(stderr, "browser: %s: %s\n", level, text); }

int main(int argc, char **argv) {
    web_font_file_t *fonts;
    const char *start = NULL;
    int verbose = 0;
    load_settings();
    for(int i = 1; i < argc; i++) {
        if(!strcmp(argv[i], "--javascript")) scripts = 1;
        else if(!strcmp(argv[i], "--no-javascript")) scripts = 0;
        else if(!strcmp(argv[i], "--console")) verbose = 1;
        else start = argv[i];
    }
    if(mx_event_create(0, &wake) != MX_OK || gui_connect() < 0)
        return 1;
    browser_window = gui_create("Web Browser", 1000, 700, 0);
    if(!browser_window) {
        gui_disconnect();
        return 1;
    }
    (void)gui_subscribe_window_metrics(browser_window);
    size_t font_count = browser_fonts(&fonts);
    if(folder())
        mkdir(folder(), 0700);
    engine = web_engine_create(&(web_engine_config_t){.fonts = fonts, .font_count = font_count, .storage = folder(),
                                                      .languages = languages, .log = verbose ? log_line : NULL});
    build_window();
    int result = !engine || !browser_open(NULL, 1);
    if(!result) {
        if(start)
            open_address(start);
        else
            focus_address();
        result = run();
    }
    browser_ask_cancel(NULL);
    gui_event_unlisten(&shortcuts);
    gui_file_dialog_close();
    gui_menu_close();
    while(browser_widgets.root.children)
        gui_widget_detach(browser_widgets.root.children);
    gui_destroy(browser_window);
    gui_disconnect();
    for(int i = 0; i < count; i++)
        web_view_destroy(pages[i]->page);
    web_engine_destroy(engine);
    return result;
}
