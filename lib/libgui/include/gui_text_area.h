#ifndef GUI_TEXT_AREA_H
#define GUI_TEXT_AREA_H

#include <gui_widget.h>
#include <gui_drag.h>
#include <gui_edit.h>
#include <gui_menu.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Multi-line editable UTF-8 text (one-line entry: gui_text_field_t).
 *
 * The widget owns its text. Keys: arrows, Home/End (Ctrl: whole text),
 * PgUp/PgDn, Backspace/Delete, Shift extends the selection, Ctrl+A/C/X/V
 * select all / copy / cut / paste (the clipboard of all programs, gui_edit.h).
 * Mouse: click places the cursor, drag selects, double click selects a word,
 * the wheel scrolls. Selected text can be dragged to another place or window, and
 * text from anywhere dropped here (widget.drag = gui_text_area_drag). Enter inserts a line break keeping the indentation,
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
    gui_drag_press_t press;     /* On the selection: a click or a drag. */
    int dragged;                /* The selection is what is dragged now. */
    size_t drop_pos;            /* Where a drop would go, (size_t)-1: none. */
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

/* Nonzero if the command (GUI_EDIT_*, gui_edit.h) would do something
 * now (selection, clipboard). */
int gui_text_area_can(const gui_text_area_t *, int command);
/* Run it like its key; -1 for an unknown command or no memory. */
int gui_text_area_command(gui_text_area_t *, int command);
/* Fill out with Cut, Copy, Paste, Delete, a separator and Select all,
 * disabled where they cannot run. Returns the count (at most max). An app
 * adds its own items after them and passes the edit ids to
 * gui_text_area_command from its activate callback. */
int gui_text_area_menu_items(const gui_text_area_t *, gui_menu_item_t *out, int max);
/* For the state hook of a menu bar with gui_edit_menu: GUI_MENU_DISABLED when
 * the command cannot run now, 0 for ids that are not edit commands. */
unsigned gui_text_area_item_state(const gui_text_area_t *, int id);
/* The drag hook: takes GUI_KIND_TEXT. For a hook of the program that takes something else. */
int gui_text_area_drag(gui_widget_t *, const gui_event_t *);
/* The default context_menu hook: the edit items alone. */
int gui_text_area_context_menu(gui_widget_t *, int x, int y);

#ifdef __cplusplus
}
#endif

#endif
