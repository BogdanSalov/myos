#ifndef GUI_ICONS_H
#define GUI_ICONS_H

#include <gui_widget.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Desktop style icons: a picture with a label under it, laid out by an icon
 * grid in cells of an invisible table. */

enum { GUI_ICON_FILE, GUI_ICON_FOLDER, GUI_ICON_SHORTCUT };

typedef struct {
    gui_widget_t widget;
    const char *label;      /* Borrowed. */
    int kind;               /* GUI_ICON_*: the drawn glyph. */
    const uint8_t *image;   /* Optional RGBA picture (borrowed), replaces the glyph. */
    uint32_t image_width, image_height;
    int selected;
    int column, row;        /* Cell in its grid; -1 = let the grid choose. */
    uint32_t foreground, label_background, selection;
    void *data;
} gui_icon_t;

/* The icon fills its bounds (one grid cell): picture at the top, label below.
 * It takes no input itself; the grid around it does. */
void gui_icon_init(gui_icon_t *, const char *label, int kind, void *data);

/* A container that places icons in cells (column-major: down, then right)
 * and lets the user drag them to another cell. A dragged icon follows the
 * pointer; on release it snaps to the cell under its center, or to the free
 * cell nearest to it when that one is taken. Double click activates. */
typedef struct {
    gui_widget_t widget;
    int cell_width, cell_height, margin;
    uint32_t drop_color;        /* Outline of the target cell while dragging. */
    gui_icon_t *selected;
    void (*select)(gui_icon_t *, void *data);   /* Any press; NULL = empty space. */
    void (*activate)(gui_icon_t *, void *data); /* Double click. */
    void (*moved)(gui_icon_t *, void *data);    /* A drop changed column/row. */
    void *data;
    /* Private. */
    gui_icon_t *drag, *last_click;
    int press_x, press_y, grab_x, grab_y, dragging, drop_column, drop_row;
    unsigned long click_time;
} gui_icon_grid_t;

void gui_icon_grid_init(gui_icon_grid_t *, int cell_width, int cell_height, int margin);
int gui_icon_grid_columns(const gui_icon_grid_t *);
int gui_icon_grid_rows(const gui_icon_grid_t *);
/* Cell bounds relative to the grid. */
gui_rect_t gui_icon_grid_cell(const gui_icon_grid_t *, int column, int row);
/* Replace the grid's icons (the grid must be attached; the old icons stay
 * valid until this returns). Icons whose column/row is inside the grid and
 * free keep it, the rest get the first free cells. Icons that do not fit are
 * left detached (widget.tree NULL). Clears the selection and any drag.
 * Call again after the grid's bounds change. Returns the number placed. */
size_t gui_icon_grid_set(gui_icon_grid_t *, gui_icon_t *icons, size_t count);

#ifdef __cplusplus
}
#endif

#endif
