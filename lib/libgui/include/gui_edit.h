#ifndef GUI_EDIT_H
#define GUI_EDIT_H

#include <gui_menu.h>
#include <gui_widget.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Copy and paste as every widget with text has it, over the clipboard shared
 * by all programs (clipd, lib/libclipboard). The widgets do it by themselves:
 *
 *   text field, text area   select with the mouse or Shift, cut, copy, paste
 *   label                   select with the mouse, copy
 *   table                   Ctrl+C copies the selected row, tabs between cells
 *
 * Keys: Ctrl+X/C/V (Shift+Delete, Ctrl+Insert, Shift+Insert), Ctrl+A; a right
 * click opens the edit menu. A program needs no code for any of it. What
 * follows is for widgets and programs that show text of their own. */

#define GUI_EDIT_SELECTION       0x2F4F7A /* Background of selected text. */
#define GUI_EDIT_DOUBLE_CLICK_MS 400

/* Edit commands, also the ids of the edit menu items. */
enum {
    GUI_EDIT_CUT = 1,
    GUI_EDIT_COPY,
    GUI_EDIT_PASTE,
    GUI_EDIT_DELETE,
    GUI_EDIT_SELECT_ALL,
};

/* Cut, Copy, Paste, Delete, a separator, Select all: also usable as the Edit
 * menu of a menu bar (GUI_MENUBAR_MENU("&Edit", gui_edit_menu)). */
#define GUI_EDIT_ITEMS 6
extern const gui_menu_item_t gui_edit_menu[GUI_EDIT_ITEMS];

/* The command of a key event, 0 if it is none (Delete alone is not). */
int gui_edit_key(const gui_event_t *);

/* The context menu of a widget: the edit items, those can refuses disabled.
 * read_only leaves out the ones that change text. Returns nonzero when open
 * (what a gui_widget_t.context_menu hook returns). */
int gui_edit_open_menu(gui_widget_t *, int x, int y, int read_only,
                       int (*can)(const gui_widget_t *, int command),
                       int (*run)(gui_widget_t *, int command));

/* The shared clipboard, UTF-8 text. set: 0, or -1 when it could not be stored
 * (the old text stays); empty text is ignored. get: a malloc'd string without
 * NUL and CR LF inside, or NULL when there is none. */
int gui_clipboard_set(const char *text, size_t length);
char *gui_clipboard_get(size_t *length);
int gui_clipboard_has_text(void);
/* Takes NUL and the CR of CR LF out of text from another program, in place (text[length]
 * must be 0). Returns the new length. */
size_t gui_edit_clean(char *text, size_t length);

/* UTF-8 text: the character boundary after and before pos, and the word
 * around it (lo == hi when there is none). */
size_t gui_edit_next(const char *text, size_t length, size_t pos);
size_t gui_edit_prev(const char *text, size_t pos);
void gui_edit_word(const char *text, size_t length, size_t pos, size_t *lo, size_t *hi);

#ifdef __cplusplus
}
#endif

#endif
