#ifndef GUI_DRAG_H
#define GUI_DRAG_H

#include <gui_widget.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Drag and drop for programs, between all windows and inside one (the protocol
 * is at the top of gui.h). Text fields and text areas give and take text by
 * themselves.
 *
 * To take something, set the drag hook of a widget (tree.root: the whole window):
 *
 *   GUI_DRAG_OVER    gui_drag_take(event, GUI_KIND_FILES, GUI_DRAG_COPY): yes, and show
 *                    where. Only the names of the kinds are known yet
 *   GUI_DRAG_LEAVE   show it no more
 *   GUI_DROP         the same, then gui_drop_read or gui_drop_files, and
 *                    gui_drop_finish with what was done
 *
 * To give something, call gui_widget_drag when gui_drag_began says that the pointer
 * pulls. The drag hook of that widget gets GUI_DRAG_END: after GUI_DRAG_MOVE
 * it removes what was dragged. */

/* Whether a GUI_DRAG_OVER names this kind. */
int gui_drag_has(const gui_event_t *, const char *kind);
/* Answers a GUI_DRAG_OVER: this kind, with the preferred action or the other one when the
 * user or the source allows only that. Returns the action, 0: it can't be taken (nothing
 * was answered). */
unsigned gui_drag_take(const gui_event_t *, const char *kind, unsigned preferred);
/* The dropped GUI_KIND_FILES: absolute paths, each with its 0, an empty one at the end.
 * malloc'd; NULL when it isn't such a list. */
char *gui_drop_files(void);
/* The whole drag hook of a window that opens what is dropped: open gets the path of each file.
 * 0: the event is something else. */
int gui_drag_open(const gui_event_t *, void (*open)(const char *path));

/* Tells a drag from a click. Give it every GUI_BUTTON and GUI_MOTION, set armed after a press
 * on something that can be dragged: 1 once when the pointer has gone far enough. */
typedef struct {
    int armed, x, y;
} gui_drag_press_t;
int gui_drag_began(gui_drag_press_t *, const gui_event_t *);

/* gui_drag_start for something of this widget. picture may be NULL. */
int gui_widget_drag(gui_widget_t *, const gui_drag_data_t *, int count, unsigned actions,
                    gui_buffer_t *picture, int x, int y);
/* Files: paths as above, without the empty one at the end. Offered as text too, for
 * terminals and text fields. */
int gui_widget_drag_files(gui_widget_t *, const char *paths, size_t size,
                          gui_buffer_t *picture, int x, int y);
/* A small label as the picture: the start of the text, one line. Free it with gui_buffer_free.
 * GUI_DRAG_LABEL_X, _Y: where the pointer goes in it. */
#define GUI_DRAG_LABEL_X (-26)
#define GUI_DRAG_LABEL_Y (-9)
int gui_drag_label(gui_buffer_t *, const char *text, size_t length);

#ifdef __cplusplus
}
#endif

#endif
