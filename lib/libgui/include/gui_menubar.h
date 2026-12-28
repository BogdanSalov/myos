#ifndef GUI_MENUBAR_H
#define GUI_MENUBAR_H

#include <gui_widget.h>
#include <gui_menu.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A menu bar: a row of menu titles at the top of a window, each opening a
 * drop-down menu (gui_menu.h) below it.
 *
 * The program describes its menus once, as constant tables:
 *
 *     enum { CMD_NEW = 1, CMD_OPEN, CMD_SAVE, CMD_QUIT, CMD_WRAP };
 *     static const gui_menu_item_t file_menu[] = {
 *         {"&New", "Ctrl+N", CMD_NEW, 0},
 *         {"&Open...", "Ctrl+O", CMD_OPEN, 0},
 *         {"&Save", "Ctrl+S", CMD_SAVE, 0},
 *         GUI_MENU_SEP,
 *         {"&Quit", "Ctrl+Q", CMD_QUIT, 0},
 *     };
 *     static const gui_menubar_menu_t menus[] = {
 *         GUI_MENUBAR_MENU("&File", file_menu),
 *         GUI_MENUBAR_MENU("&View", view_menu),
 *     };
 *
 *     gui_menubar_init(&bar, menus, 2, command, NULL);
 *     bar.state = command_state;          // optional: disabled / checked
 *     gui_widget_attach(&widgets.root, &bar.widget);
 *     gui_widget_place(&bar.widget, (gui_place_t){GUI_START(0), GUI_START(0),
 *                                                 GUI_END(0), GUI_START(GUI_MENUBAR_HEIGHT)});
 *
 * Alternatively use gui_menubar_attach(&widgets, &bar) instead of the
 * manual attach/place above, then only gui_widgets_event().
 * With manual attachment, pass every event to gui_menubar_event() first (instead of
 * gui_menu_event, which it calls itself; context menus keep working).
 * Every choice ends in one callback, command(id, data), however it was made:
 * a click, the keyboard in a menu, or the item's shortcut.
 *
 * Mouse: a click on a title opens its menu, a second click closes it; while a
 * menu is open, moving over another title opens that one.
 * Keyboard: Alt+key opens the menu whose title marks that key with '&' (a
 * title without a mark: its first letter), F10 the first menu; in a menu,
 * Up/Down/Enter/Esc, Left/Right go to the neighbouring menu and the marked
 * letter of an item chooses it.
 * Shortcuts: the bar runs an item whose shortcut text has Ctrl or Alt
 * ("Ctrl+S", "Ctrl+Shift+Z", "Alt+Enter") or is a function key ("F5"),
 * unless it is disabled now. Other shortcut texts ("Del", "Enter") are only
 * shown: the focused widget or the program handles those keys.
 * Names: a single character, F1-F12, Del, Ins, Home, End, PgUp, PgDn,
 * Esc, Enter, Tab, Space, Backspace, Up, Down, Left, Right; modifiers Ctrl,
 * Shift, Alt. */

#define GUI_MENUBAR_HEIGHT 26

typedef struct {
    const char *title;            /* "&File": F is its Alt key. */
    const gui_menu_item_t *items; /* At most GUI_MENU_MAX_ITEMS shown. */
    int count;
} gui_menubar_menu_t;

#define GUI_MENUBAR_MENU(title, items) \
    {(title), (items), (int)(sizeof(items) / sizeof((items)[0]))}

typedef struct gui_menubar gui_menubar_t;

struct gui_menubar {
    gui_widget_t widget;
    const gui_menubar_menu_t *menus; /* Borrowed while the bar is in use. */
    int count;
    gui_menu_activate_t activate;
    /* Optional: flags added to item id now (GUI_MENU_DISABLED,
     * GUI_MENU_CHECKED). Asked when a menu opens and before a shortcut runs. */
    unsigned (*state)(int id, void *data);
    void *data;
    int open;  /* Index of the open menu, or -1. */
    int hot;   /* Title under the pointer, or -1. */
    uint32_t background, foreground, hover, highlight, line;
};

/* Colors get the default dark palette; change the fields before painting. */
void gui_menubar_init(gui_menubar_t *, const gui_menubar_menu_t *menus, int count,
                      gui_menu_activate_t activate, void *data);
/* Attach an initialized bar at the top of the window's content area,
 * automatically stretching across its width. gui_widgets_event handles its
 * input and shortcuts; no separate gui_menubar_event call is necessary.
 * Attach at most one automatic bar per tree. Place application content
 * below GUI_MENUBAR_HEIGHT. Detach before releasing the bar. */
int gui_menubar_attach(gui_widgets_t *, gui_menubar_t *);
/* Close this bar's popup only. */
void gui_menubar_close(gui_menubar_t *);
/* Handle the bar's mouse and keys, then gui_menu_event(). Returns 1 when the
 * event was used (the program skips it). */
int gui_menubar_event(gui_menubar_t *, const gui_event_t *);
/* Open menu i, from the keyboard (first item highlighted) or not. */
int gui_menubar_open(gui_menubar_t *, int menu, int keyboard);

#ifdef __cplusplus
}
#endif

#endif
