#include "gui_appearance.h"
/* Context menus on popup surfaces (lib/libgui/include/gui_menu.h) */
#include <gui_menu.h>
#include <gui_action.h>
#include <gui_redraw.h>
#include <gui_renderer.h>
#include <gui_text.h>
#include <input.h>
#include <keymap.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define ROW_H       24
#define SEP_H       9
#define PAD_Y       4
#define PAD_X       12
#define CHECK_W     18
#define SHORTCUT_GAP 28
#define MIN_W       150
#define MAX_TEXT_W  420

#define C_BG        GUI_STYLE_PANEL
#define C_BORDER    GUI_STYLE_BORDER_STRONG
#define C_HOVER     GUI_STYLE_SELECTION
#define C_LINE      GUI_STYLE_BORDER
#define C_TEXT      GUI_STYLE_TEXT
#define C_MUTED     GUI_STYLE_HINT
#define C_HINT      GUI_STYLE_MUTED
#define C_CHECK     GUI_STYLE_ACCENT

typedef struct {
    const char *label, *shortcut; /* Inside menu.strings, label without '&'. */
    int id, y, h;
    int key_pos;                  /* Byte offset of the marked character, or -1. */
    uint32_t key;                 /* Its unshifted ASCII character, or 0. */
    unsigned flags;
} item_t;

static struct {
    gui_window_t *popup;
    uint32_t parent;
    item_t items[GUI_MENU_MAX_ITEMS];
    int count, hover, check_w;
    char *strings;
    gui_redraw_t dirty;
    gui_renderer_t renderer;
    gui_menu_activate_t activate;
    void *data;
    gui_action_state_t state;
    gui_menu_owner_t owner;
} menu;

int gui_menu_mnemonic(const char *label, char *out, size_t size) {
    int pos = -1;
    size_t n = 0;
    if(!out || !size) return -1;
    for(const char *s = label ? label : ""; *s; s++) {
        if(*s == '&') {
            if(!*++s) break;
            if(*s != '&' && pos < 0 && n + 1 < size) pos = (int)n;
        }
        if(n + 1 < size) out[n++] = *s;
    }
    out[n] = 0;
    return pos;
}

/* The key of a marked character: ASCII only (the keymap is US). */
static uint32_t key_char(const char *text, int pos) {
    if(pos < 0) return 0;
    unsigned char c = (unsigned char)text[pos];
    if(c >= 'A' && c <= 'Z') return c + ('a' - 'A');
    return c > ' ' && c < 0x7f ? c : 0;
}

static int key_matches(uint32_t key, unsigned code) {
    return key && code < KC_MAX && keymap_char_mods((uint16_t)code, 0, 0) == key;
}

int gui_menu_mnemonic_key(const char *label, unsigned code) {
    char text[128];
    int pos = gui_menu_mnemonic(label, text, sizeof(text));
    return key_matches(key_char(text, pos), code);
}

/* text (marks removed) with a line under its character at pos. */
static void draw_marked(gui_renderer_t *r, int x, int y, int width,
                        const char *text, int pos, uint32_t color) {
    gui_render_text(r, x, y, width, text, color, 1);
    if(pos < 0) return;
    char part[128];
    int n = pos < (int)sizeof(part) - 1 ? pos : (int)sizeof(part) - 1;
    memcpy(part, text, (size_t)n);
    part[n] = 0;
    int ux = gui_text_width(part, 1);
    int len = 1;
    while(((unsigned char)text[pos + len] & 0xc0) == 0x80) len++;
    if(len > (int)sizeof(part) - 1) return;
    memcpy(part, text + pos, (size_t)len);
    part[len] = 0;
    int uw = gui_text_width(part, 1);
    if(uw > 0 && ux + uw <= width)
        gui_render_fill(r, (gui_rect_t){x + ux, y + 13, uw, 1}, color);
}

void gui_menu_draw_label(gui_renderer_t *r, int x, int y, int width,
                         const char *label, uint32_t color) {
    char text[256];
    int pos = gui_menu_mnemonic(label, text, sizeof(text));
    draw_marked(r, x, y, width, text, pos, color);
}

static int selectable(int i) {
    return i >= 0 && i < menu.count &&
           !(menu.items[i].flags & (GUI_MENU_SEPARATOR | GUI_MENU_DISABLED));
}

static int text_w(const char *s) {
    int w = s && *s ? gui_text_width(s, 1) : 0;
    return w > MAX_TEXT_W ? MAX_TEXT_W : w;
}

static void paint(gui_window_t *win, gui_renderer_t *r) {
    int w = win->canvas.width, h = win->canvas.height;
    gui_render_fill(r, (gui_rect_t){0, 0, w, h}, C_BG);
    gui_render_outline(r, (gui_rect_t){0, 0, w, h}, C_BORDER);
    for(int i = 0; i < menu.count; i++) {
        item_t *it = &menu.items[i];
        if(it->flags & GUI_MENU_SEPARATOR) {
            gui_render_fill(r, (gui_rect_t){6, it->y + SEP_H / 2, w - 12, 1}, C_LINE);
            continue;
        }
        if(i == menu.hover)
            gui_render_rounded_fill(r, (gui_rect_t){3, it->y, w - 6, it->h}, 4, C_HOVER);
        int disabled = it->flags & GUI_MENU_DISABLED;
        int ty = it->y + (it->h - 12) / 2;
        if(it->flags & GUI_MENU_CHECKED)
            gui_render_fill(r, (gui_rect_t){PAD_X, it->y + (it->h - 8) / 2, 8, 8},
                            disabled ? C_MUTED : C_CHECK);
        int x = PAD_X + menu.check_w;
        int sw = text_w(it->shortcut);
        draw_marked(r, x, ty, w - x - PAD_X - (sw ? sw + SHORTCUT_GAP : 0),
                    it->label, it->key_pos, disabled ? C_MUTED : C_TEXT);
        if(sw)
            gui_render_text(r, w - PAD_X - sw, ty, sw, it->shortcut,
                            disabled ? C_MUTED : C_HINT, 1);
    }
}

static void repaint(void) {
    if(menu.popup)
        gui_redraw_render(&menu.dirty, menu.popup, &menu.renderer, paint);
}

static void damage_item(int i) {
    if(i >= 0 && i < menu.count)
        gui_redraw_add(&menu.dirty, menu.popup,
                       (gui_rect_t){0, menu.items[i].y, menu.popup->canvas.width, menu.items[i].h});
}

static void set_hover(int i) {
    if(i == menu.hover) return;
    damage_item(menu.hover);
    menu.hover = i;
    damage_item(i);
}

static int item_at(int x, int y) {
    if(x < 0 || x >= menu.popup->canvas.width) return -1;
    for(int i = 0; i < menu.count; i++)
        if(y >= menu.items[i].y && y < menu.items[i].y + menu.items[i].h)
            return selectable(i) ? i : -1;
    return -1;
}

/* Next selectable item from i in direction step (wrapping), or -1. */
static int step_hover(int i, int step) {
    for(int n = 0; n < menu.count; n++) {
        i = (i + step + menu.count) % menu.count;
        if(selectable(i)) return i;
    }
    return -1;
}

void gui_menu_close(void) {
    if(!menu.popup) return;
    gui_menu_owner_t owner = menu.owner;
    gui_renderer_destroy(&menu.renderer);
    gui_destroy(menu.popup);
    free(menu.strings);
    memset(&menu, 0, sizeof(menu));
    if(owner.closed) owner.closed(owner.data);
}

void gui_menu_cancel(gui_menu_activate_t activate, void *data) {
    if(menu.popup && menu.activate == activate && menu.data == data) gui_menu_close();
}

void gui_menu_cancel_owner(void *owner_data) {
    if(menu.popup && menu.owner.closed && menu.owner.data == owner_data) gui_menu_close();
}

void gui_menu_set_owner(const gui_menu_owner_t *owner, int select_first) {
    if(!menu.popup) return;
    menu.owner = owner ? *owner : (gui_menu_owner_t){0};
    if(select_first) {
        set_hover(step_hover(menu.count - 1, 1));
        repaint();
    }
}

int gui_menu_is_open(void) {
    return menu.popup != NULL;
}

/* Menus work in every program, also in one that never calls gui_menu_event.
 * A press in the parent of a menu bar's menu is left to gui_menubar_event. */
static int filter(const gui_event_t *ev) {
    if(!menu.popup) return 0;
    if(ev->win == menu.popup->id || !menu.owner.closed) return gui_menu_event(ev);
    return 0;
}

int gui_menu_open(gui_window_t *parent, int x, int y,
                  const gui_menu_item_t *items, int count,
                  gui_menu_activate_t activate, void *data) {
    if(!parent || !items || count < 1 || count > GUI_MENU_MAX_ITEMS) {
        errno = EINVAL;
        return -1;
    }
    gui_menu_close();
    size_t size = 0;
    for(int i = 0; i < count; i++) {
        if(items[i].flags & GUI_MENU_SEPARATOR) continue;
        size += strlen(items[i].label ? items[i].label : "") + 1;
        size += strlen(items[i].shortcut ? items[i].shortcut : "") + 1;
    }
    char *strings = malloc(size ? size : 1), *p = strings;
    if(!strings) {
        errno = ENOMEM;
        return -1;
    }
    int height = PAD_Y, label_w = 0, hint_w = 0, check_w = 0;
    for(int i = 0; i < count; i++) {
        item_t *it = &menu.items[i];
        *it = (item_t){.id = items[i].id, .flags = items[i].flags, .y = height};
        if(it->flags & GUI_MENU_SEPARATOR) {
            it->h = SEP_H;
        } else {
            const char *s[2] = {items[i].label ? items[i].label : "",
                                items[i].shortcut ? items[i].shortcut : ""};
            /* The label loses its '&' marks: never longer than given. */
            it->label = p;
            if(it->flags & GUI_MENU_LITERAL) {
                memcpy(p, s[0], strlen(s[0]) + 1);
                it->key_pos = -1;
            } else {
                it->key_pos = gui_menu_mnemonic(s[0], p, strlen(s[0]) + 1);
            }
            it->key = key_char(p, it->key_pos);
            p += strlen(p) + 1;
            it->shortcut = p;
            memcpy(p, s[1], strlen(s[1]) + 1);
            p += strlen(p) + 1;
            it->h = ROW_H;
            int lw = text_w(it->label), sw = text_w(it->shortcut);
            if(lw > label_w) label_w = lw;
            if(sw > hint_w) hint_w = sw;
            if(it->flags & GUI_MENU_CHECKED) check_w = CHECK_W;
        }
        height += it->h;
    }
    height += PAD_Y;
    int width = PAD_X + check_w + label_w + (hint_w ? SHORTCUT_GAP + hint_w : 0) + PAD_X;
    if(width < MIN_W) width = MIN_W;

    gui_window_t *popup = gui_create_popup(parent, x, y, width, height);
    if(!popup) {
        int e = errno;
        free(strings);
        memset(&menu, 0, sizeof(menu));
        errno = e;
        return -1;
    }
    menu.popup = popup;
    menu.parent = parent->id;
    menu.count = count;
    menu.hover = -1;
    menu.check_w = check_w;
    menu.strings = strings;
    menu.activate = activate;
    menu.data = data;
    gui_renderer_init_software(&menu.renderer, &popup->canvas);
    gui_redraw_all(&menu.dirty);
    repaint();
    gui_set_event_filter(filter);
    return 0;
}

int gui_menu_open_state(gui_window_t *parent, int x, int y,
                        const gui_menu_item_t *items, int count,
                        gui_menu_activate_t activate, unsigned (*state)(int, void *), void *data) {
    gui_menu_item_t prepared[GUI_MENU_MAX_ITEMS];
    if(gui_action_prepare(items, count, prepared, GUI_MENU_MAX_ITEMS, state, data) < 0)
        return -1;
    int r = gui_menu_open(parent, x, y, prepared, count, activate, data);
    if(!r) menu.state = state;
    return r;
}

static void choose(int i) {
    if(!selectable(i)) return;
    if(menu.state && (menu.state(menu.items[i].id, menu.data) & GUI_MENU_DISABLED)) return;
    gui_menu_activate_t activate = menu.activate;
    void *data = menu.data;
    int id = menu.items[i].id;
    gui_menu_close();
    if(activate) activate(id, data);
}

static void key(const gui_event_t *ev) {
    if(!ev->value) return;
    switch(ev->code) {
    case KC_UP:
        set_hover(step_hover(menu.hover < 0 ? 0 : menu.hover, -1));
        break;
    case KC_DOWN:
        set_hover(step_hover(menu.hover < 0 ? menu.count - 1 : menu.hover, 1));
        break;
    case KC_HOME:
        set_hover(step_hover(menu.count - 1, 1));
        break;
    case KC_END:
        set_hover(step_hover(0, -1));
        break;
    case KC_ENTER:
    case KC_KPENTER:
    case KC_SPACE:
        if(ev->value == 1) choose(menu.hover);
        break;
    case KC_ESC:
    case KC_COMPOSE:
        if(ev->value == 1) gui_menu_close();
        break;
    case KC_LEFT:
    case KC_RIGHT:
        /* A menu bar moves on to the next menu. */
        if(menu.owner.sideways)
            menu.owner.sideways(ev->code == KC_LEFT ? -1 : 1, menu.owner.data);
        break;
    default:
        if(ev->value != 1 || (ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_META))) break;
        for(int i = 0; i < menu.count; i++)
            if(selectable(i) && key_matches(menu.items[i].key, ev->code)) {
                choose(i);
                break;
            }
        break;
    }
}

int gui_menu_event(const gui_event_t *ev) {
    if(!menu.popup) return 0;
    if(ev->win == menu.parent) {
        /* A press in the parent closes the menu and still goes to the parent. */
        if(ev->type == GUI_BUTTON && ev->value) gui_menu_close();
        return 0;
    }
    if(ev->win != menu.popup->id) return 0;
    switch(ev->type) {
    case GUI_POPUP_DONE:
        gui_menu_close();
        return 1;
    case GUI_MOTION:
        set_hover(item_at(ev->x, ev->y));
        break;
    case GUI_ENTER:
        if(!ev->value) set_hover(-1);
        break;
    case GUI_BUTTON:
        if(ev->value) break;
        choose(item_at(ev->x, ev->y));
        if(!menu.popup) return 1;
        break;
    case GUI_KEY:
        key(ev);
        if(!menu.popup) return 1;
        break;
    }
    repaint();
    return 1;
}
