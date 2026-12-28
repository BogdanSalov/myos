/* Shared command descriptors, state and keyboard shortcuts. */
#include <gui_action.h>
#include <input.h>
#include <keymap.h>
#include <errno.h>
#include <string.h>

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
int gui_shortcut_matches(const char *s, const gui_event_t *ev) {
    if(!s || !*s || !ev || ev->type != GUI_KEY || ev->value != 1) return 0;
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


int gui_actions_from_menus(gui_actions_t *actions, gui_menu_item_t *storage, int capacity,
                           const gui_menubar_menu_t *menus, int count,
                           gui_menu_activate_t activate, gui_action_state_t state, void *data) {
    if(!actions || capacity < 0 || count < 0 || (capacity && !storage) || (count && !menus)) {
        errno = EINVAL; return -1;
    }
    int n = 0;
    for(int i = 0; i < count; i++) {
        const gui_menubar_menu_t *m = &menus[i];
        if(m->count < 0 || (m->count && !m->items)) { errno = EINVAL; return -1; }
        for(int j = 0; j < m->count; j++) {
            const gui_menu_item_t *item = &m->items[j];
            if(item->flags & GUI_MENU_SEPARATOR) continue;
            if(!item->id) { errno = EINVAL; return -1; }
            for(int k = 0; k < n; k++)
                if(storage[k].id == item->id) { errno = EEXIST; return -1; }
            if(n == capacity) { errno = ENOSPC; return -1; }
            storage[n++] = *item;
        }
    }
    *actions = (gui_actions_t){storage, n, activate, state, data};
    return 0;
}

const gui_menu_item_t *gui_action_find(const gui_actions_t *a, int id) {
    if(!a || !a->items || !id) return NULL;
    for(int i = 0; i < a->count; i++)
        if(a->items[i].id == id && !(a->items[i].flags & GUI_MENU_SEPARATOR))
            return &a->items[i];
    return NULL;
}

unsigned gui_action_flags(const gui_actions_t *a, int id) {
    const gui_menu_item_t *it = gui_action_find(a, id);
    if(!it) return GUI_MENU_DISABLED;
    return it->flags | (a->state ? a->state(id, a->data) & (GUI_MENU_DISABLED | GUI_MENU_CHECKED) : 0);
}

int gui_action_invoke(const gui_actions_t *a, int id) {
    if(!a || !a->activate || (gui_action_flags(a, id) & GUI_MENU_DISABLED)) return 0;
    a->activate(id, a->data);
    return 1;
}

int gui_actions_key(const gui_actions_t *a, const gui_event_t *ev) {
    if(!a || !a->items) return 0;
    for(int i = 0; i < a->count; i++)
        if(!(a->items[i].flags & GUI_MENU_SEPARATOR) &&
           gui_shortcut_matches(a->items[i].shortcut, ev) && gui_action_invoke(a, a->items[i].id))
            return 1;
    return 0;
}

int gui_actions_items(const gui_actions_t *a, const int *ids, int n,
                      gui_menu_item_t *out, int capacity) {
    if(n < 0 || n > capacity || (n && (!ids || !out))) { errno = EINVAL; return -1; }
    /* Validate before changing the output. */
    for(int i = 0; i < n; i++)
        if(ids[i] && !gui_action_find(a, ids[i])) { errno = ENOENT; return -1; }
    for(int i = 0; i < n; i++) {
        if(!ids[i]) out[i] = (gui_menu_item_t)GUI_MENU_SEP;
        else {
            out[i] = *gui_action_find(a, ids[i]);
            out[i].flags = gui_action_flags(a, ids[i]);
        }
    }
    return n;
}

static void activate(int id, void *data) {
    gui_action_invoke((const gui_actions_t *)data, id);
}

static unsigned menu_flags(int id, void *data) {
    return gui_action_flags((const gui_actions_t *)data, id) & (GUI_MENU_CHECKED | GUI_MENU_DISABLED);
}

void gui_actions_menubar_init(const gui_actions_t *a, gui_menubar_t *bar,
                              const gui_menubar_menu_t *menus, int count) {
    gui_menubar_init(bar, menus, count, activate, (void *)a);
    bar->state = menu_flags;
}

int gui_actions_popup(const gui_actions_t *a, gui_window_t *win, int x, int y,
                      const int *ids, int n) {
    gui_menu_item_t items[GUI_MENU_MAX_ITEMS];
    if(gui_actions_items(a, ids, n, items, GUI_MENU_MAX_ITEMS) < 0) return -1;
    return gui_menu_open(win, x, y, items, n, activate, (void *)a);
}

int gui_action_prepare(const gui_menu_item_t *in, int count, gui_menu_item_t *out,
                       int capacity, gui_action_state_t state, void *data) {
    if(count < 0 || count > capacity || (count && (!in || !out))) { errno = EINVAL; return -1; }
    for(int i = 0; i < count; i++) {
        out[i] = in[i];
        if(state && !(out[i].flags & GUI_MENU_SEPARATOR))
            out[i].flags |= state(out[i].id, data) & (GUI_MENU_DISABLED | GUI_MENU_CHECKED);
    }
    return count;
}
