#ifndef GUI_MENU_H
#define GUI_MENU_H

#include <gui.h>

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
 * Feed every event to gui_menu_event() before the program's own handling.
 * Widget trees open menus through gui_widget_t.context_menu (gui_widget.h). */

enum {
    GUI_MENU_SEPARATOR = 1, /* A line; label, id and other flags unused. */
    GUI_MENU_DISABLED  = 2, /* Shown muted, cannot be chosen. */
    GUI_MENU_CHECKED   = 4, /* Check mark before the label. */
};

#define GUI_MENU_MAX_ITEMS 32

typedef struct {
    const char *label;    /* Copied when the menu opens. */
    const char *shortcut; /* Optional hint at the right, e.g. "Ctrl+S". */
    int id;               /* Passed to the activate callback. */
    unsigned flags;
} gui_menu_item_t;

typedef void (*gui_menu_activate_t)(int id, void *data);

/* Open a menu at (x, y) of parent's content. activate runs after the menu
 * has closed, so it may open another one. Returns -1 with errno set. */
int gui_menu_open(gui_window_t *parent, int x, int y,
                  const gui_menu_item_t *items, int count,
                  gui_menu_activate_t activate, void *data);
void gui_menu_close(void);
int gui_menu_is_open(void);
/* Returns 1 when the event belonged to the menu (the program skips it). */
int gui_menu_event(const gui_event_t *);

#endif
