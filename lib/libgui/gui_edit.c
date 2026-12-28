/* Copy and paste for the widgets, and the client of the shared clipboard */
#include <gui_edit.h>
#include "gui_components_internal.h"
#include <clipboard.h>
#include <input.h>
#include <stdlib.h>
#include <string.h>

const gui_menu_item_t gui_edit_menu[GUI_EDIT_ITEMS] = {
    {"Cu&t", "Ctrl+X", GUI_EDIT_CUT, 0},
    {"&Copy", "Ctrl+C", GUI_EDIT_COPY, 0},
    {"&Paste", "Ctrl+V", GUI_EDIT_PASTE, 0},
    {"&Delete", "Del", GUI_EDIT_DELETE, 0},
    GUI_MENU_SEP,
    {"Select &all", "Ctrl+A", GUI_EDIT_SELECT_ALL, 0},
};

int gui_edit_key(const gui_event_t *ev) {
    if(ev->type != GUI_KEY || !ev->value) return 0;
    unsigned mods = ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_SHIFT | INPUT_MOD_ALT);
    if(mods == INPUT_MOD_CTRL) {
        /* Key codes, not characters: the same keys in every layout. */
        switch(ev->code) {
        case KC_X: return GUI_EDIT_CUT;
        case KC_C: case KC_INSERT: return GUI_EDIT_COPY;
        case KC_V: return GUI_EDIT_PASTE;
        case KC_A: return GUI_EDIT_SELECT_ALL;
        }
    } else if(mods == INPUT_MOD_SHIFT) {
        if(ev->code == KC_INSERT) return GUI_EDIT_PASTE;
        if(ev->code == KC_DELETE) return GUI_EDIT_CUT;
    }
    return 0;
}

static int (*menu_run)(gui_widget_t *, int);

static void menu_activate(int id, void *data) {
    gui_widget_t *widget = data;
    if(gui_widget_shown(widget)) menu_run(widget, id);
}

void gui_edit_cancel_menu(gui_widget_t *widget) {
    gui_menu_cancel(menu_activate, widget);
}

int gui_edit_open_menu(gui_widget_t *widget, int x, int y, int read_only,
                       int (*can)(const gui_widget_t *, int),
                       int (*run)(gui_widget_t *, int)) {
    if(!widget->tree) return 0;
    gui_menu_item_t items[GUI_EDIT_ITEMS];
    int n = 0;
    for(int i = 0; i < GUI_EDIT_ITEMS; i++) {
        gui_menu_item_t item = gui_edit_menu[i];
        if(read_only && item.id != GUI_EDIT_COPY && item.id != GUI_EDIT_SELECT_ALL) continue;
        if(item.id && !can(widget, item.id)) item.flags |= GUI_MENU_DISABLED;
        items[n++] = item;
    }
    if(gui_menu_open(widget->tree->window, x, y, items, n, menu_activate, widget) < 0) return 0;
    menu_run = run;
    return 1;
}

int gui_clipboard_set(const char *text, size_t length) {
    if(!length) return 0;
    return clipboard_set(MX_HANDLE_INVALID, CLIPBOARD_TEXT, text, length) == MX_OK ? 0 : -1;
}

size_t gui_edit_clean(char *text, size_t length) {
    size_t out = 0;
    for(size_t i = 0; i < length; i++)
        if(text[i] && !(text[i] == '\r' && text[i + 1] == '\n')) text[out++] = text[i];
    text[out] = 0;
    return out;
}

char *gui_clipboard_get(size_t *length) {
    char *text;
    size_t n;
    *length = 0;
    if(clipboard_get(MX_HANDLE_INVALID, CLIPBOARD_TEXT, &text, &n) != MX_OK) return NULL;
    size_t out = gui_edit_clean(text, n);
    if(!out) {
        free(text);
        return NULL;
    }
    *length = out;
    return text;
}

int gui_clipboard_has_text(void) {
    size_t n;
    return clipboard_info(MX_HANDLE_INVALID, CLIPBOARD_TEXT, &n) == MX_OK && n;
}

static int is_cont(char c) {
    return ((unsigned char)c & 0xc0) == 0x80;
}

size_t gui_edit_next(const char *text, size_t length, size_t pos) {
    if(pos >= length) return length;
    pos++;
    while(pos < length && is_cont(text[pos])) pos++;
    return pos;
}

size_t gui_edit_prev(const char *text, size_t pos) {
    if(pos == 0) return 0;
    pos--;
    while(pos > 0 && is_cont(text[pos])) pos--;
    return pos;
}

static int is_word(char ch) {
    unsigned char c = (unsigned char)ch;
    return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') ||
           (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

void gui_edit_word(const char *text, size_t length, size_t pos, size_t *lo, size_t *hi) {
    *lo = *hi = pos;
    while(*lo > 0 && is_word(text[*lo - 1])) (*lo)--;
    while(*hi < length && is_word(text[*hi])) (*hi)++;
}
