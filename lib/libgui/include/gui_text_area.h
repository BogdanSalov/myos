#ifndef GUI_TEXT_AREA_H
#define GUI_TEXT_AREA_H

#include <gui_widget.h>
#include <gui_menu.h>
#include <stddef.h>

/* Multi-line editable UTF-8 text (one-line entry: gui_text_field_t).
 *
 * The widget owns its text. Keys: arrows, Home/End (Ctrl: whole text),
 * PgUp/PgDn, Backspace/Delete, Shift extends the selection, Ctrl+A/C/X/V
 * select all / copy / cut / paste (clipboard shared by the process's edits).
 * Mouse: click places the cursor, drag selects, double click selects a word,
 * the wheel scrolls. Enter inserts a line break keeping the indentation,
 * Tab a tab character (Ctrl+Tab moves the focus). Keys the widget does not use
 * (other Ctrl combinations, Esc, F-keys) return to the application.
 * A right click opens the edit menu below (widget.context_menu =
 * gui_text_area_context_menu); replace the hook for a menu of your own. */

enum {
    GUI_TEXT_AREA_LINE_NUMBERS = 1,
};

typedef struct gui_text_area gui_text_area_t;

struct gui_text_area {
    gui_widget_t widget;
    unsigned flags;
    char *text;                 /* NUL-terminated, owned */
    size_t length, capacity;
    size_t *lines;              /* Start offset of every line. */
    int line_count, line_capacity;
    size_t cursor, anchor;      /* Byte offsets; the selection lies between them. */
    int top, scroll_x, goal_x;  /* First visible line, horizontal scroll in px. */
    int line_height, padding;
    int modified;               /* Set by edits, cleared by set_text; the app may clear it. */
    unsigned long last_click;
    size_t last_click_pos;
    uint32_t background, foreground, muted, gutter, selection, caret, focus_border;
    void (*changed)(gui_text_area_t *, void *data);   /* After the text changed. */
    void (*moved)(gui_text_area_t *, void *data);     /* After cursor or selection moved. */
    void *data;
};

/* Returns -1 when the initial buffers cannot be allocated. Colors get a dark
 * default palette; change the fields before the first paint if needed. */
int gui_text_area_init(gui_text_area_t *, gui_rect_t, unsigned flags);
/* Detach the widget first. */
void gui_text_area_destroy(gui_text_area_t *);
/* Replace the whole text, put the cursor at the start, clear modified. */
int gui_text_area_set_text(gui_text_area_t *, const char *text, size_t length);
const char *gui_text_area_text(const gui_text_area_t *, size_t *length);
/* Replace the selection, as typed text. */
int gui_text_area_insert(gui_text_area_t *, const char *text, size_t length);
void gui_text_area_select_all(gui_text_area_t *);
/* 1-based line and column (in characters) of the cursor. */
void gui_text_area_position(const gui_text_area_t *, int *line, int *column);

/* Edit commands, also the ids of the edit menu items. */
enum {
    GUI_TEXT_AREA_CUT = 1,
    GUI_TEXT_AREA_COPY,
    GUI_TEXT_AREA_PASTE,
    GUI_TEXT_AREA_DELETE,
    GUI_TEXT_AREA_SELECT_ALL,
};
/* Nonzero if the command would do something now (selection, clipboard). */
int gui_text_area_can(const gui_text_area_t *, int command);
/* Run it like its key; -1 for an unknown command or no memory. */
int gui_text_area_command(gui_text_area_t *, int command);
/* Fill out with Cut, Copy, Paste, Delete, a separator and Select all,
 * disabled where they cannot run. Returns the count (at most max). An app
 * adds its own items after them and passes the edit ids to
 * gui_text_area_command from its activate callback. */
int gui_text_area_menu_items(const gui_text_area_t *, gui_menu_item_t *out, int max);
/* The same items as a table, for an Edit menu of a menu bar
 * (GUI_MENUBAR_MENU("&Edit", gui_text_area_edit_menu)); its state hook
 * returns gui_text_area_item_state for them: GUI_MENU_DISABLED when the
 * command cannot run now, 0 for ids that are not edit commands. */
#define GUI_TEXT_AREA_EDIT_ITEMS 6
extern const gui_menu_item_t gui_text_area_edit_menu[GUI_TEXT_AREA_EDIT_ITEMS];
unsigned gui_text_area_item_state(const gui_text_area_t *, int id);
/* The default context_menu hook: the edit items alone. */
int gui_text_area_context_menu(gui_widget_t *, int x, int y);

#endif
