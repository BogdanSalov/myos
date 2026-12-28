#ifndef GUI_MENU_H
#define GUI_MENU_H

#include <gui.h>
#include <gui_renderer.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Context menus: a popup surface (GUI_ROLE_POPUP) with a list of items.
 *
 * A process has at most one open menu; opening another closes the first.
 * The menu belongs to a parent window, opens at a point of its content
 * (the compositor keeps it on the screen) and takes the keyboard while open:
 * Up/Down/Home/End choose, Enter/Space activate, Esc closes. A click on an
 * item activates it; a press anywhere else closes the menu (a press in the
 * parent window is also delivered to it, so a right click elsewhere opens
 * the next menu there).
 *
 * gui_event() handles the events of an open menu, a program does nothing for
 * it (calling gui_menu_event() with every event, as before, does no harm).
 * Widget trees open menus through gui_widget_t.context_menu (gui_widget.h).
 *
 * An '&' in a label marks the next character as its key: it is underlined
 * and typing it chooses the item ("&Open" -> O). "&&" is a plain '&'. */

enum {
    GUI_MENU_SEPARATOR = 1, /* A line; label, id and other flags unused. */
    GUI_MENU_DISABLED  = 2, /* Shown muted, cannot be chosen. */
    GUI_MENU_LITERAL   = 8, /* Label has no mnemonic markup. */
    GUI_MENU_CHECKED   = 4, /* Check mark before the label. */
};

#define GUI_MENU_MAX_ITEMS 32

typedef struct {
    const char *label;    /* Copied when the menu opens. "&Save": S is its key. */
    const char *shortcut; /* Optional hint at the right, e.g. "Ctrl+S". */
    int id;               /* Passed to the activate callback. */
    unsigned flags;
} gui_menu_item_t;

/* A separator line in an item table. */
#define GUI_MENU_SEP {.flags = GUI_MENU_SEPARATOR}

typedef void (*gui_menu_activate_t)(int id, void *data);

/* Open a menu at (x, y) of parent's content. activate runs after the menu
 * has closed, so it may open another one. Returns -1 with errno set. */
int gui_menu_open(gui_window_t *parent, int x, int y,
                  const gui_menu_item_t *items, int count,
                  gui_menu_activate_t activate, void *data);
/* Same popup, but resolves dynamic command state at open and rechecks
 * disabled state just before activation. */
int gui_menu_open_state(gui_window_t *parent, int x, int y,
                        const gui_menu_item_t *items, int count,
                        gui_menu_activate_t activate, unsigned (*state)(int, void *), void *data);
void gui_menu_close(void);
/* Close only a menu with this exact callback and data. */
void gui_menu_cancel(gui_menu_activate_t activate, void *data);
/* Close only the popup owned by this owner data (e.g. a menu bar). */
void gui_menu_cancel_owner(void *owner_data);
int gui_menu_is_open(void);
/* Returns 1 when the event belonged to the menu (the program skips it). */
int gui_menu_event(const gui_event_t *);

/* For menu bars and other code that opens menus for a part of a window. */
typedef struct {
    void (*closed)(void *data);            /* The menu went away (before activate runs). */
    void (*sideways)(int dir, void *data); /* Left (-1) or Right (+1) pressed in it. */
    void *data;
} gui_menu_owner_t;
/* Attach the menu just opened to owner (copied). select_first highlights
 * its first item, for a menu opened from the keyboard. */
void gui_menu_set_owner(const gui_menu_owner_t *owner, int select_first);
/* The text of label without its '&' marks into out (always terminated);
 * returns the byte offset of the marked character in out, or -1. */
int gui_menu_mnemonic(const char *label, char *out, size_t size);
/* Draw label (with '&' marks) at x, y within width, underlining its key. */
void gui_menu_draw_label(gui_renderer_t *, int x, int y, int width,
                         const char *label, uint32_t color);
/* Whether key code is the key of label's mark (any modifiers). */
int gui_menu_mnemonic_key(const char *label, unsigned code);

#ifdef __cplusplus
}
#endif

#endif
