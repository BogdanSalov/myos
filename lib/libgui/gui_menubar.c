/* Menu bar with drop-down menus (lib/libgui/include/gui_menubar.h) */
#include <gui_menubar.h>
#include <gui_text.h>
#include <input.h>
#include <keymap.h>
#include <string.h>
#include "gui_components_internal.h"

#define TITLE_PAD   10  /* Space left and right of a title. */
#define FIRST_X     4

static const gui_widget_ops_t manual_ops, automatic_ops;

static int title_width(const char *title) {
    char text[64];
    gui_menu_mnemonic(title, text, sizeof(text));
    return gui_text_width(text, 1) + 2 * TITLE_PAD;
}

/* Title i in window coordinates. */
static gui_rect_t title_rect(gui_menubar_t *bar, int i) {
    gui_rect_t r = gui_widget_window_bounds(&bar->widget);
    int x = r.x + FIRST_X;
    for(int k = 0; k < i; k++) x += title_width(bar->menus[k].title);
    return (gui_rect_t){x, r.y, title_width(bar->menus[i].title), r.h};
}

static int inside(gui_rect_t r, int x, int y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

static int title_at(gui_menubar_t *bar, int x, int y) {
    if(!inside(gui_widget_window_bounds(&bar->widget), x, y)) return -1;
    for(int i = 0; i < bar->count; i++)
        if(inside(title_rect(bar, i), x, y)) return i;
    return -1;
}

static void damage_title(gui_menubar_t *bar, int i) {
    gui_widgets_t *tree = bar->widget.tree;
    if(i < 0 || i >= bar->count || !tree) return;
    gui_redraw_add(tree->redraw, tree->window, title_rect(bar, i));
}

static void set_hot(gui_menubar_t *bar, int i) {
    if(i == bar->hot) return;
    damage_title(bar, bar->hot);
    bar->hot = i;
    damage_title(bar, i);
}

static void paint(gui_widget_t *widget, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    (void)state;
    gui_menubar_t *bar = (gui_menubar_t *)widget;
    gui_render_fill(r, b, bar->background);
    gui_render_fill(r, (gui_rect_t){b.x, b.y + b.h - 1, b.w, 1}, bar->line);
    for(int i = 0; i < bar->count; i++) {
        gui_rect_t t = title_rect(bar, i);
        if(i == bar->open)
            gui_render_fill(r, (gui_rect_t){t.x, t.y + 2, t.w, t.h - 3}, bar->highlight);
        else if(i == bar->hot)
            gui_render_fill(r, (gui_rect_t){t.x, t.y + 2, t.w, t.h - 3}, bar->hover);
        gui_menu_draw_label(r, t.x + TITLE_PAD, t.y + (t.h - 12) / 2 - 1,
                            t.w - 2 * TITLE_PAD, bar->menus[i].title, bar->foreground);
    }
}

static void menu_closed(void *data) {
    gui_menubar_t *bar = data;
    damage_title(bar, bar->open);
    bar->open = -1;
}

static void menu_sideways(int dir, void *data) {
    gui_menubar_t *bar = data;
    if(bar->open < 0 || bar->count < 2) return;
    gui_menubar_open(bar, (bar->open + dir + bar->count) % bar->count, 1);
}

static void menu_activate(int id, void *data) {
    gui_menubar_t *bar = data;
    if(!gui_widget_shown(&bar->widget) || !bar->activate) return;
    /* The command may have become disabled since the popup was opened. */
    if(bar->state && (bar->state(id, bar->data) & GUI_MENU_DISABLED)) return;
    bar->activate(id, bar->data);
}

int gui_menubar_open(gui_menubar_t *bar, int i, int keyboard) {
    gui_widgets_t *tree = bar->widget.tree;
    if(!tree || !gui_widget_shown(&bar->widget) || i < 0 || i >= bar->count) return -1;
    const gui_menubar_menu_t *m = &bar->menus[i];
    gui_menu_item_t items[GUI_MENU_MAX_ITEMS];
    int n = m->count < GUI_MENU_MAX_ITEMS ? m->count : GUI_MENU_MAX_ITEMS;
    if(!m->items || n <= 0) return -1;
    for(int k = 0; k < n; k++) {
        items[k] = m->items[k];
        if(bar->state && !(items[k].flags & GUI_MENU_SEPARATOR))
            items[k].flags |= bar->state(items[k].id, bar->data);
    }
    gui_rect_t t = title_rect(bar, i);
    /* Closes the menu open before, which resets bar->open through menu_closed. */
    if(gui_menu_open(tree->window, t.x, t.y + t.h, items, n, menu_activate, bar) < 0)
        return -1;
    bar->open = i;
    damage_title(bar, i);
    gui_menu_owner_t owner = {menu_closed, menu_sideways, bar};
    gui_menu_set_owner(&owner, keyboard);
    return 0;
}

/* Alt+key of a title: its '&' mark, else its first letter. */
static int title_key(const char *title, unsigned code) {
    char text[64];
    if(gui_menu_mnemonic(title, text, sizeof(text)) >= 0)
        return gui_menu_mnemonic_key(title, code);
    unsigned char c = (unsigned char)text[0];
    if(c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return c > ' ' && c < 0x7f && code < KC_MAX && keymap_char_mods((uint16_t)code, 0, 0) == c;
}

static const struct { const char *name; unsigned code; } key_names[] = {
    {"Del", KC_DELETE}, {"Delete", KC_DELETE}, {"Ins", KC_INSERT}, {"Insert", KC_INSERT},
    {"Home", KC_HOME}, {"End", KC_END}, {"PgUp", KC_PAGEUP}, {"PageUp", KC_PAGEUP},
    {"PgDn", KC_PAGEDOWN}, {"PageDown", KC_PAGEDOWN}, {"Esc", KC_ESC}, {"Enter", KC_ENTER},
    {"Tab", KC_TAB}, {"Space", KC_SPACE}, {"Backspace", KC_BACKSPACE}, {"Up", KC_UP},
    {"Down", KC_DOWN}, {"Left", KC_LEFT}, {"Right", KC_RIGHT},
};

static int same_word(const char *a, size_t n, const char *b) {
    if(strlen(b) != n) return 0;
    for(size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if(x >= 'A' && x <= 'Z') x += 'a' - 'A';
        if(y >= 'A' && y <= 'Z') y += 'a' - 'A';
        if(x != y) return 0;
    }
    return 1;
}

/* Whether the key event is the shortcut text s, for the shortcuts the bar
 * runs itself (Ctrl or Alt, or a function key). */
static int shortcut_matches(const char *s, const gui_event_t *ev) {
    if(!s || !*s) return 0;
    unsigned mods = 0, code = 0;
    uint32_t ch = 0;
    int fkey = 0;
    while(*s) {
        const char *end = strchr(s, '+');
        size_t n = end ? (size_t)(end - s) : strlen(s);
        if(end && n == 0) return 0;
        if(end) {
            if(same_word(s, n, "Ctrl")) mods |= INPUT_MOD_CTRL;
            else if(same_word(s, n, "Shift")) mods |= INPUT_MOD_SHIFT;
            else if(same_word(s, n, "Alt")) mods |= INPUT_MOD_ALT;
            else return 0;
            s = end + 1;
            continue;
        }
        if(n == 1) {
            ch = (unsigned char)s[0];
            if(ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        } else if((s[0] == 'F' || s[0] == 'f') && n <= 3) {
            int f = 0;
            for(size_t i = 1; i < n; i++) {
                if(s[i] < '0' || s[i] > '9') return 0;
                f = f * 10 + s[i] - '0';
            }
            if(f < 1 || f > 12) return 0;
            code = f <= 10 ? KC_F1 + f - 1 : f == 11 ? KC_F11 : KC_F12;
            fkey = 1;
        } else {
            for(size_t i = 0; i < sizeof(key_names) / sizeof(key_names[0]); i++)
                if(same_word(s, n, key_names[i].name)) code = key_names[i].code;
            if(!code) return 0;
        }
        break;
    }
    if(!fkey && !(mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT))) return 0;
    if((ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_SHIFT | INPUT_MOD_META)) != mods) return 0;
    if(ch) return ev->code < KC_MAX && keymap_char_mods((uint16_t)ev->code, 0, 0) == ch;
    return code && ev->code == code;
}

static int shortcut(gui_menubar_t *bar, const gui_event_t *ev) {
    for(int i = 0; i < bar->count; i++) {
        const gui_menubar_menu_t *m = &bar->menus[i];
        if(!m->items) continue;
        int n = m->count < GUI_MENU_MAX_ITEMS ? m->count : GUI_MENU_MAX_ITEMS;
        for(int k = 0; k < n; k++) {
            const gui_menu_item_t *it = &m->items[k];
            if(it->flags & (GUI_MENU_SEPARATOR | GUI_MENU_DISABLED) ||
               !shortcut_matches(it->shortcut, ev))
                continue;
            if(bar->state && (bar->state(it->id, bar->data) & GUI_MENU_DISABLED))
                continue;
            if(bar->activate) bar->activate(it->id, bar->data);
            return 1;
        }
    }
    return 0;
}

static int bar_event(gui_menubar_t *bar, const gui_event_t *ev) {
    switch(ev->type) {
    case GUI_ENTER:
        if(!ev->value) set_hot(bar, -1);
        return 0;
    case GUI_MOTION: {
        int i = title_at(bar, ev->x, ev->y);
        set_hot(bar, i);
        if(bar->open >= 0 && i >= 0 && i != bar->open) gui_menubar_open(bar, i, 0);
        return 0;
    }
    case GUI_BUTTON:
        if(!ev->value || ev->code != BTN_LEFT ||
           !inside(gui_widget_window_bounds(&bar->widget), ev->x, ev->y))
            return 0;
        {
            int i = title_at(bar, ev->x, ev->y);
            if(i >= 0 && i != bar->open) gui_menubar_open(bar, i, 0);
            else gui_menubar_close(bar);
        }
        return 1;
    case GUI_KEY:
        if(ev->value != 1 || (ev->mods & INPUT_MOD_META)) return 0;
        if(ev->code == KC_F10 && !(ev->mods & (INPUT_MOD_SHIFT | INPUT_MOD_CTRL | INPUT_MOD_ALT)))
            return gui_menubar_open(bar, 0, 1) == 0;
        if((ev->mods & INPUT_MOD_ALT) && !(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_SHIFT)))
            for(int i = 0; i < bar->count; i++)
                if(title_key(bar->menus[i].title, ev->code))
                    return gui_menubar_open(bar, i, 1) == 0;
        return shortcut(bar, ev);
    }
    return 0;
}

int gui_menubar_event(gui_menubar_t *bar, const gui_event_t *ev) {
    gui_widgets_t *tree = bar->widget.tree;
    if(tree && gui_widget_shown(&bar->widget) && ev->win == tree->window->id &&
       (ev->type != GUI_KEY || tree->active) && bar_event(bar, ev)) return 1;
    return gui_menu_event(ev);
}

void gui_menubar_init(gui_menubar_t *bar, const gui_menubar_menu_t *menus, int count,
                      gui_menu_activate_t activate, void *data) {

    *bar = (gui_menubar_t){
        .menus = menus, .count = menus && count > 0 ? count : 0,
        .activate = activate, .data = data, .open = -1, .hot = -1,
        .background = 0x222B39, .foreground = 0xE8EDF5, .hover = 0x2D394B,
        .highlight = 0x35507A, .line = 0x3A4658,
    };
    gui_widget_init(&bar->widget, &manual_ops, (gui_rect_t){0});
}

static const gui_widget_ops_t manual_ops = {.paint = paint, .ignores_state = 1};
static const gui_widget_ops_t automatic_ops = {.paint = paint, .ignores_state = 1};

int gui_menubar_attach(gui_widgets_t *tree, gui_menubar_t *bar) {
    if(!tree || !bar || bar->widget.tree || (bar->widget.ops != &manual_ops && bar->widget.ops != &automatic_ops)) return -1;
    for(gui_widget_t *w = tree->root.children; w; w = w->next)
        if(w->ops == &automatic_ops) return -1;
    if(gui_widget_attach(&tree->root, &bar->widget) < 0) return -1;
    bar->widget.ops = &automatic_ops;
    gui_widget_place(&bar->widget, (gui_place_t){GUI_START(0), GUI_START(0),
                                                GUI_END(0), GUI_START(GUI_MENUBAR_HEIGHT)});
    return 0;
}

void gui_menubar_close(gui_menubar_t *bar) {
    if(!bar) return;
    gui_menu_cancel_owner(bar);
    menu_closed(bar);
}

/* Called before normal widget hit testing, only for opt-in automatic bars. */
int gui_menubar_route(gui_widgets_t *tree, const gui_event_t *ev) {
    for(gui_widget_t *w = tree->root.children; w; w = w->next) {
        if(w->ops != &automatic_ops || w->hidden) continue;
        gui_menubar_t *bar = (gui_menubar_t *)w;
        if(ev->type != GUI_KEY || tree->active)
            if(bar_event(bar, ev)) return 1;
        return gui_menu_event(ev);
    }
    return 0;
}

void gui_menubar_cancel_widget(gui_widget_t *w) {
    if(w->ops == &manual_ops || w->ops == &automatic_ops) {
        gui_menubar_t *bar = (gui_menubar_t *)w;
        gui_menubar_close(bar);
        set_hot(bar, -1);
    }
}
