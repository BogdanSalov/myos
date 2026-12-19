/* Context menus on popup surfaces (lib/libgui/include/gui_menu.h) */
#include <gui_menu.h>
#include <gui_redraw.h>
#include <gui_renderer.h>
#include <gui_text.h>
#include <input.h>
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

#define C_BG        0x222B39
#define C_BORDER    0x46556B
#define C_HOVER     0x35507A
#define C_LINE      0x3A4658
#define C_TEXT      0xE8EDF5
#define C_MUTED     0x6F7D90
#define C_HINT      0x9AA9BC
#define C_CHECK     0x5794E8

typedef struct {
    const char *label, *shortcut; /* Inside menu.strings. */
    int id, y, h;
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
} menu;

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
            gui_render_fill(r, (gui_rect_t){3, it->y, w - 6, it->h}, C_HOVER);
        int disabled = it->flags & GUI_MENU_DISABLED;
        int ty = it->y + (it->h - 12) / 2;
        if(it->flags & GUI_MENU_CHECKED)
            gui_render_fill(r, (gui_rect_t){PAD_X, it->y + (it->h - 8) / 2, 8, 8},
                            disabled ? C_MUTED : C_CHECK);
        int x = PAD_X + menu.check_w;
        int sw = text_w(it->shortcut);
        gui_render_text(r, x, ty, w - x - PAD_X - (sw ? sw + SHORTCUT_GAP : 0),
                        it->label, disabled ? C_MUTED : C_TEXT, 1);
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
    gui_renderer_destroy(&menu.renderer);
    gui_destroy(menu.popup);
    free(menu.strings);
    memset(&menu, 0, sizeof(menu));
}

int gui_menu_is_open(void) {
    return menu.popup != NULL;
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
            for(int k = 0; k < 2; k++) {
                size_t n = strlen(s[k]) + 1;
                memcpy(p, s[k], n);
                if(k) it->shortcut = p; else it->label = p;
                p += n;
            }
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
    return 0;
}

static void choose(int i) {
    if(!selectable(i)) return;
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
