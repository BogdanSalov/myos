#ifndef GUI_ICONS_H
#define GUI_ICONS_H

#include <gui_drag.h>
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
    const char *icon_name; /* optional borrowed theme name; image overrides it */
} gui_icon_t;

/* The icon fills its bounds (one grid cell): picture at the top, label below.
 * It takes no input itself; the grid around it does. */
void gui_icon_init(gui_icon_t *, const char *label, int kind, void *data);
void gui_icon_set_name(gui_icon_t *, const char *name);

/* A container that places icons in cells (column-major: down, then right) and
 * lets the user drag them (gui_drag.h). Dropped on the grid again an icon goes to
 * the cell under its center, or to the free cell nearest to it when that one is
 * taken; what else can be done with it is up to the program. Double click activates. */
typedef struct {
    gui_widget_t widget;
    int cell_width, cell_height, margin;
    uint32_t drop_color;        /* Outline of the target cell while something is dragged. */
    gui_icon_t *selected;
    void (*select)(gui_icon_t *, void *data);   /* Any press; NULL = empty space. */
    void (*activate)(gui_icon_t *, void *data); /* Double click. */
    void (*moved)(gui_icon_t *, void *data);    /* A drop changed column/row. */
    /* The user pulls the icon: gui_widget_drag of grid.widget with what it stands for, this
     * picture and place of the pointer. NULL: icons stay where they are. */
    int (*drag_out)(gui_icon_t *, gui_buffer_t *picture, int x, int y, void *data);
    /* Something is over an icon (NULL: over the space between them, also when the icon there
     * takes nothing). Answers with gui_drag_take and returns the action. NULL: takes nothing. */
    unsigned (*drag_over)(gui_icon_t *, const gui_event_t *, void *data);
    /* It was dropped there; for the space also the cell where a new icon would go.
     * gui_drop_finish is up to the program. */
    void (*dropped)(gui_icon_t *, int column, int row, const gui_event_t *, void *data);
    void *data;
    /* Private. */
    gui_icon_t *pressed, *last_click, *drop_icon;
    gui_icon_t *drag;           /* Its own icon that is dragged now. */
    gui_drag_press_t press;
    int grab_x, grab_y, dropping, drop_column, drop_row;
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
 * left detached (widget.tree NULL). Clears the selection; an icon that is dragged
 * can still go to other windows, but no more to another cell.
 * Call again after the grid's bounds change. Returns the number placed. */
size_t gui_icon_grid_set(gui_icon_grid_t *, gui_icon_t *icons, size_t count);

#ifdef __cplusplus
}
#endif

#endif
