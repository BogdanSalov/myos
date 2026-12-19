#ifndef GUI_WIDGET_H
#define GUI_WIDGET_H

#include <gui_redraw.h>
#include <gui_renderer.h>

typedef struct gui_widget gui_widget_t;
typedef struct gui_widgets gui_widgets_t;

enum {
    GUI_WIDGET_HOVERED = 1,
    GUI_WIDGET_FOCUSED = 2,
    GUI_WIDGET_PRESSED = 4
};

typedef struct {
    /* Bounds and drawing coordinates are relative to the window. The renderer
     * clip is set to the visible portion of the widget. */
    void (*paint)(gui_widget_t *, gui_renderer_t *, gui_rect_t bounds, unsigned state);
    /* Receives window coordinates. Return nonzero to consume the event. */
    int (*event)(gui_widget_t *, const gui_event_t *);
    int focusable;
    int ignores_state; /* Paint is independent of hover, focus and capture. */
    int wants_tab;     /* Tab goes to the focused widget; Ctrl+Tab still moves focus. */
    int drags;         /* Gets the release of its press anywhere (drag and drop),
                        * not only over itself like a button. */
} gui_widget_ops_t;

struct gui_widget {
    const gui_widget_ops_t *ops;
    gui_rect_t bounds; /* Relative to parent. Use gui_widget_set_bounds after attachment. */
    gui_widget_t *parent, *children, *next;
    gui_widgets_t *tree;
    /* Optional context menu (right click, Menu key, Shift+F10) of the widget
     * and its children: open one with gui_menu_open (gui_menu.h) at window
     * point x, y and return nonzero, or return 0 to let the parent's hook
     * try. tree.root's hook is the menu of the whole window. */
    int (*context_menu)(gui_widget_t *, int x, int y);
};

struct gui_widgets {
    gui_window_t *window;
    gui_redraw_t *redraw;
    gui_widget_t root;
    gui_widget_t *hover, *focus, *capture;
    int active;
};

/* Initialize after creating the window. Attach to tree.root first, then
 * attach descendants to their parents. Later siblings paint on top.
 * Run gui_widgets_paint() within an active renderer frame,
 * after drawing the background. Pass input to gui_widgets_event() before
 * app-specific input handlers. The root tracks the current canvas size.
 *
 * The caller owns widget storage. Detach a subtree before releasing it.
 * Detaching clears the subtree's links and any focus, hover or capture.
 * gui_widgets_init clears the root: set root.context_menu after it.
 * Paint callbacks must leave the tree and renderer frame intact. Event callbacks
 * may detach widgets. Detach all children before destroying the window. */
void gui_widgets_init(gui_widgets_t *, gui_window_t *, gui_redraw_t *);
void gui_widget_init(gui_widget_t *, const gui_widget_ops_t *, gui_rect_t);
int gui_widget_attach(gui_widget_t *parent, gui_widget_t *child);
void gui_widget_detach(gui_widget_t *);
void gui_widget_set_bounds(gui_widget_t *, gui_rect_t);
void gui_widget_invalidate(gui_widget_t *);
/* Unclipped bounds in window coordinates, for mapping pointer events. */
gui_rect_t gui_widget_window_bounds(gui_widget_t *);
void gui_widgets_paint(gui_widgets_t *, gui_renderer_t *);
int gui_widgets_event(gui_widgets_t *, const gui_event_t *);
/* Move keyboard focus to an attached focusable widget, or clear it with NULL. */
void gui_widget_focus(gui_widgets_t *, gui_widget_t *);

typedef struct {
    gui_widget_t widget;
    const char *label; /* Borrowed while the button is in use. */
    uint32_t background, foreground, highlight;
    void (*activate)(void *);
    void *data;
    int disabled; /* Drawn muted, ignores input. Invalidate after changing it. */
} gui_button_t;

void gui_button_init(gui_button_t *, gui_rect_t, const char *,
                     uint32_t background, uint32_t foreground, uint32_t highlight,
                     void (*activate)(void *), void *data);

#endif
