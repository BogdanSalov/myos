/* The part of the window that shows a page: draws its picture and turns
 * events of the window into those of web.h. Interface: browser.h. */
#include "browser.h"
#include <gui_renderer.h>
#include <input.h>
#include <keymap.h>
#include <stdio.h>
#include <string.h>

#define WHEEL_STEP 100  /* CSS pixels of one notch */

static unsigned mods_of(const gui_event_t *e) {
    return (e->mods & INPUT_MOD_SHIFT ? WEB_MOD_SHIFT : 0) | (e->mods & INPUT_MOD_CTRL ? WEB_MOD_CTRL : 0) |
           (e->mods & INPUT_MOD_ALT ? WEB_MOD_ALT : 0) | (e->mods & INPUT_MOD_META ? WEB_MOD_META : 0);
}

/* KeyboardEvent.key and .code of a key, and the text it types. 0: a key pages don't know */
int browser_key_name(const gui_event_t *e, char key[16], char code[16], char text[8]) {
    static const struct { uint16_t kc; const char *key, *code; } named[] = {
        {KC_ESC, "Escape", "Escape"}, {KC_BACKSPACE, "Backspace", "Backspace"}, {KC_TAB, "Tab", "Tab"},
        {KC_ENTER, "Enter", "Enter"}, {KC_KPENTER, "Enter", "NumpadEnter"}, {KC_DELETE, "Delete", "Delete"},
        {KC_INSERT, "Insert", "Insert"}, {KC_HOME, "Home", "Home"}, {KC_END, "End", "End"},
        {KC_PAGEUP, "PageUp", "PageUp"}, {KC_PAGEDOWN, "PageDown", "PageDown"}, {KC_UP, "ArrowUp", "ArrowUp"},
        {KC_DOWN, "ArrowDown", "ArrowDown"}, {KC_LEFT, "ArrowLeft", "ArrowLeft"}, {KC_RIGHT, "ArrowRight", "ArrowRight"},
        {KC_LEFTSHIFT, "Shift", "ShiftLeft"}, {KC_RIGHTSHIFT, "Shift", "ShiftRight"},
        {KC_LEFTCTRL, "Control", "ControlLeft"}, {KC_RIGHTCTRL, "Control", "ControlRight"},
        {KC_LEFTALT, "Alt", "AltLeft"}, {KC_RIGHTALT, "AltGraph", "AltRight"},
        {KC_LEFTMETA, "Meta", "MetaLeft"}, {KC_RIGHTMETA, "Meta", "MetaRight"},
        {KC_CAPSLOCK, "CapsLock", "CapsLock"}, {KC_NUMLOCK, "NumLock", "NumLock"},
        {KC_F1, "F1", "F1"}, {KC_F2, "F2", "F2"}, {KC_F3, "F3", "F3"}, {KC_F4, "F4", "F4"}, {KC_F5, "F5", "F5"},
        {KC_F6, "F6", "F6"}, {KC_F7, "F7", "F7"}, {KC_F8, "F8", "F8"}, {KC_F9, "F9", "F9"}, {KC_F10, "F10", "F10"},
        {KC_F11, "F11", "F11"}, {KC_F12, "F12", "F12"}, {KC_COMPOSE, "ContextMenu", "ContextMenu"},
    };
    static const struct { uint16_t kc; const char *code; } other[] = {
        {KC_SPACE, "Space"}, {KC_MINUS, "Minus"}, {KC_EQUAL, "Equal"}, {KC_LEFTBRACE, "BracketLeft"},
        {KC_RIGHTBRACE, "BracketRight"}, {KC_SEMICOLON, "Semicolon"}, {KC_APOSTROPHE, "Quote"}, {KC_GRAVE, "Backquote"},
        {KC_BACKSLASH, "Backslash"}, {KC_COMMA, "Comma"}, {KC_DOT, "Period"}, {KC_SLASH, "Slash"},
        {KC_102ND, "IntlBackslash"}, {KC_KPASTERISK, "NumpadMultiply"}, {KC_KPMINUS, "NumpadSubtract"},
        {KC_KPPLUS, "NumpadAdd"}, {KC_KPSLASH, "NumpadDivide"}, {KC_KPDOT, "NumpadDecimal"}, {KC_KP0, "Numpad0"},
        {KC_KP1, "Numpad1"}, {KC_KP2, "Numpad2"}, {KC_KP3, "Numpad3"}, {KC_KP4, "Numpad4"}, {KC_KP5, "Numpad5"},
        {KC_KP6, "Numpad6"}, {KC_KP7, "Numpad7"}, {KC_KP8, "Numpad8"}, {KC_KP9, "Numpad9"},
    };
    static const char rows[][11] = {"QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
    static const uint16_t starts[] = {KC_Q, KC_A, KC_Z};
    char letter = 0;
    key[0] = code[0] = text[0] = 0;
    for(size_t i = 0; i < 3; i++)
        if(e->code >= starts[i] && e->code < starts[i] + strlen(rows[i])) {
            letter = rows[i][e->code - starts[i]];
            snprintf(code, 16, "Key%c", letter);
        }
    if(e->code >= KC_1 && e->code <= KC_0)
        snprintf(code, 16, "Digit%d", (e->code - KC_1 + 1) % 10);
    for(size_t i = 0; !code[0] && i < sizeof(other) / sizeof(other[0]); i++)
        if(other[i].kc == e->code)
            snprintf(code, 16, "%s", other[i].code);
    if(keymap_is_text(e->ch) && e->ch != 0x7f) {
        int n = keymap_utf8(e->ch, text);
        text[n] = 0;
        snprintf(key, 16, "%s", text);
        if(e->mods & (INPUT_MOD_CTRL | INPUT_MOD_META))
            text[0] = 0;
        return 1;
    }
    for(size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++)
        if(named[i].kc == e->code) {
            snprintf(key, 16, "%s", named[i].key);
            snprintf(code, 16, "%s", named[i].code);
            return 1;
        }
    if(letter) {    /* with Ctrl the character is a control code */
        key[0] = e->mods & INPUT_MOD_SHIFT ? letter : (char)(letter + 32);
        key[1] = 0;
        return 1;
    }
    return 0;
}

void browser_view_leave(browser_view_t *v) {
    browser_tab_t *t = browser_tab();
    if(v->inside && t)
        web_view_mouse(t->page, WEB_MOUSE_LEAVE, 0, 0, 0, 0);
    v->inside = 0;
}

static int button_of(int code) {
    return code == BTN_LEFT ? 0 : code == BTN_MIDDLE ? 1 : code == BTN_RIGHT ? 2 : -1;
}

static int event(gui_widget_t *w, const gui_event_t *e) {
    browser_view_t *v = (browser_view_t *)w;
    browser_tab_t *t = browser_tab();
    gui_rect_t b = gui_widget_window_bounds(w);
    int x = e->x - b.x, y = e->y - b.y;
    unsigned mods = mods_of(e);
    if(!t)
        return 0;
    switch(e->type) {
    case GUI_MOTION:
        v->inside = 1;
        web_view_mouse(t->page, WEB_MOUSE_MOVE, x, y, 0, mods);
        return 1;
    case GUI_BUTTON:
        if(e->code == BTN_SIDE || e->code == BTN_EXTRA) {
            if(e->value)
                web_view_history(t->page, e->code == BTN_SIDE ? -1 : 1);
            return 1;
        }
        if(button_of(e->code) < 0)
            return 0;
        v->inside = 1;
        web_view_mouse(t->page, e->value ? WEB_MOUSE_DOWN : WEB_MOUSE_UP, x, y, button_of(e->code), mods);
        return 1;
    case GUI_WHEEL:
        if(mods & WEB_MOD_CTRL)
            browser_zoom(e->value > 0 ? 1 : -1);
        else if(mods & WEB_MOD_SHIFT)
            web_view_wheel(t->page, x, y, (float)-e->value * WHEEL_STEP, 0, mods);
        else
            web_view_wheel(t->page, x, y, 0, (float)-e->value * WHEEL_STEP, mods);
        return 1;
    case GUI_KEY: {
        char key[16], code[16], text[8];
        if(!browser_key_name(e, key, code, text))
            return 0;
        web_view_key(t->page, e->value != 0, key, code, text[0] ? text : NULL, mods, e->value == 2);
        return 1;
    }
    }
    return 0;
}

/* The page opens the menu itself (WEB_ASK_MENU): a script may have its own */
static int menu(gui_widget_t *w, int x, int y) {
    browser_tab_t *t = browser_tab();
    gui_rect_t b = gui_widget_window_bounds(w);
    if(!t)
        return 0;
    web_view_mouse(t->page, WEB_MOUSE_DOWN, x - b.x, y - b.y, 2, 0);
    return 1;
}

/* The renderer reads the pixels at the end of the frame: the page keeps its picture as it is until then */
static struct { browser_tab_t *tab; const uint32_t *pixels; int width, height, stride; } held;
void browser_view_hold(void) {
    held.tab = browser_tab();
    held.pixels = held.tab ? web_view_lock(held.tab->page, &held.width, &held.height, &held.stride, NULL) : NULL;
}
void browser_view_release(void) {
    if(held.pixels)
        web_view_unlock(held.tab->page);
    held.pixels = NULL;
}

static void paint(gui_widget_t *w, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    int width = 0, height = 0;
    (void)w;
    (void)state;
    if(held.pixels) {
        width = held.width < b.w ? held.width : b.w;
        height = held.height < b.h ? held.height : b.h;
        gui_render_pixels(r, (gui_rect_t){b.x, b.y, width, height}, held.pixels, (uint32_t)held.stride, (gui_rect_t){0, 0, width, height});
    }
    /* The window is larger until the page has drawn itself in the new size */
    gui_render_fill(r, (gui_rect_t){b.x + width, b.y, b.w - width, height}, 0xffffff);
    gui_render_fill(r, (gui_rect_t){b.x, b.y + height, b.w, b.h - height}, 0xffffff);
}

void browser_view_damage(browser_view_t *v, gui_redraw_t *redraw) {
    browser_tab_t *t = browser_tab();
    int width, height, stride, d[4];
    if(!t || !web_view_lock(t->page, &width, &height, &stride, d))
        return;
    web_view_unlock(t->page);
    gui_rect_t b = gui_widget_window_bounds(&v->widget);
    if(d[2] > d[0] && d[3] > d[1])
        gui_redraw_add(redraw, browser_window, (gui_rect_t){b.x + d[0], b.y + d[1], d[2] - d[0], d[3] - d[1]});
}

void browser_view_init(browser_view_t *v) {
    static const gui_widget_ops_t ops = {
        .paint = paint, .event = event, .focusable = 1, .ignores_state = 1, .wants_tab = 1, .drags = 1
    };
    *v = (browser_view_t){0};
    gui_widget_init(&v->widget, &ops, (gui_rect_t){0});
    v->widget.context_menu = menu;
}
