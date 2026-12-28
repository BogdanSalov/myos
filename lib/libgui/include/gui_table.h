#ifndef GUI_TABLE_H
#define GUI_TABLE_H

#include <gui_widget.h>
#include <gui_selection.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A table: a header row of column titles over a scrolled list of rows.
 *
 * The program owns the data: it tells the table how many rows there are and
 * gives the text of each cell when asked (cell callback, at paint time).
 * The table owns the scroll position and the selected row; the program is
 * told when the user changes the selection (select) or chooses a row
 * (activate: Enter or a double click), and when a column title is clicked
 * (sort: sort_column / sort_descending are already updated, the program
 * re-sorts its data and invalidates the table).
 *
 * Mouse: click selects, double click activates, wheel scrolls, the scroll
 * bar at the right can be dragged. Keys (focused): Up/Down, PgUp/PgDn,
 * Home/End move the selection, Enter activates, Ctrl+C copies the row.
 *
 * After the data changed in place, call gui_widget_invalidate(&t.widget);
 * after the number of rows changed, gui_table_set_count. */

#define GUI_TABLE_MAX_COLUMNS 16

enum { GUI_ALIGN_LEFT, GUI_ALIGN_RIGHT };

typedef struct {
    const char *title; /* Borrowed. */
    int width;         /* Pixels; 0: an equal share of the width left over. */
    int align;         /* GUI_ALIGN_* */
} gui_table_column_t;

typedef struct gui_table gui_table_t;

struct gui_table {
    gui_widget_t widget;
    const gui_table_column_t *columns; /* Borrowed while in use. */
    int column_count;
    int count, offset, selected;       /* selected -1: none. */
    int row_height, header_height;     /* header_height 0: no header row. */
    int sort_column, sort_descending;  /* sort_column -1: no sort mark. */
    int sortable;                      /* Clicks on titles call sort. */
    const char *empty_text;            /* Shown when there are no rows. */
    /* The text of a cell into buf (NUL-terminated). color starts as the
     * foreground; set it for a different one. */
    void (*cell)(gui_table_t *, int row, int column, char *buf, size_t size, uint32_t *color);
    void (*select)(gui_table_t *, int row);
    void (*activate)(gui_table_t *, int row);
    void (*sort)(gui_table_t *, int column);
    void *data;
    uint32_t background, foreground, header_background, header_foreground,
             selection, selection_inactive, stripe, line, track, thumb, muted;
    /* Internal. */
    int last_click, dragging;
    unsigned long last_click_time;
    /* Optional model/selection binding. Legacy callback API remains valid. */
    gui_model_t *model;
    gui_selection_t *selection_model;
    gui_model_observer_t model_observer;
};

/* Colors get the default dark palette; change the fields before painting. */
void gui_table_init(gui_table_t *, const gui_table_column_t *columns, int column_count,
                    void *data);
/* The number of rows changed: keeps the scroll position and the selection
 * inside (no callback) and redraws. */
void gui_table_set_count(gui_table_t *, int count);
/* Optional borrowed model and selection; binding is removed on widget detach.
 * Model reset controls count/reordering; cell callback falls back to table.cell.
 * Multiple selection: Ctrl+click toggles, Shift extends, Ctrl+A selects all.
 * selected remains the current row, and Ctrl+C copies the current row only.
 * Call sync after editing the shared selection directly. */
int gui_table_bind_model(gui_table_t *, gui_model_t *, gui_selection_t *);
void gui_table_unbind_model(gui_table_t *);
void gui_table_sync_selection(gui_table_t *);
/* Select a row (-1: none) without calling select; a new selection is
 * scrolled into view (the same one is left where the user scrolled). */
void gui_table_set_selected(gui_table_t *, int row);
/* Scroll so that row is visible. */
void gui_table_reveal(gui_table_t *, int row);
/* The row at window point x, y, or -1 (e.g. for a context menu). */
int gui_table_row_at(const gui_table_t *, int x, int y);
/* Rows that fit now. */
int gui_table_visible_rows(const gui_table_t *);

#ifdef __cplusplus
}
#endif

#endif
