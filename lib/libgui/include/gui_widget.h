#ifndef GUI_WIDGET_H
#define GUI_WIDGET_H

#include <gui_redraw.h>
#include <gui_renderer.h>

#ifdef __cplusplus
extern "C" {
#endif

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
    int passive;       /* Gets the pointer only where no other widget takes it
                        * (labels: they never cover what is behind them). */
} gui_widget_ops_t;

/* Relative placement. Each edge of the widget sits at a fraction of the
 * parent's size (anchor, 0..GUI_ANCHOR_MAX) plus a pixel offset:
 * left = parent_w * left.anchor / GUI_ANCHOR_MAX + left.offset, the same for
 * the other edges. Both edges on one anchor give a fixed size there; anchors
 * on both sides stretch with the parent. The parent of tree.root's children
 * is the window canvas. */
#define GUI_ANCHOR_MAX 1000

typedef struct { int anchor, offset; } gui_edge_t;
typedef struct { gui_edge_t left, top, right, bottom; } gui_place_t;

#define GUI_EDGE(permille, px) ((gui_edge_t){(permille), (px)})
#define GUI_START(px)  GUI_EDGE(0, px)                  /* From the left/top. */
#define GUI_CENTER(px) GUI_EDGE(GUI_ANCHOR_MAX / 2, px) /* From the middle. */
#define GUI_END(px)    GUI_EDGE(GUI_ANCHOR_MAX, px)     /* From the right/bottom. */

struct gui_widget {
    const gui_widget_ops_t *ops;
    /* Relative to parent. Use gui_widget_set_bounds or gui_widget_place after
     * attachment. A placed widget gets its bounds from place. */
    gui_rect_t bounds;
    gui_place_t place;
    int placed;
    gui_widget_t *parent, *children, *next;
    gui_widgets_t *tree;
    /* Hidden with its children: not drawn, gets no input or focus
     * (gui_widget_set_hidden). */
    int hidden;
    /* Optional context menu (right click, Menu key, Shift+F10) of the widget
     * and its children: open one with gui_menu_open (gui_menu.h) at window
     * point x, y and return nonzero, or return 0 to let the parent's hook
     * try. tree.root's hook is the menu of the whole window. */
    int (*context_menu)(gui_widget_t *, int x, int y);
    /* Optional: drag and drop on the widget and its children (gui_drag.h). Gets
     * GUI_DRAG_OVER (answer it and return nonzero, or return 0 to let the
     * parent's hook try), then GUI_DRAG_LEAVE or GUI_DROP; and GUI_DRAG_END of
     * a drag that gui_widget_drag started here. Widgets with text have one;
     * a program may put its own in front of it. */
    int (*drag)(gui_widget_t *, const gui_event_t *);
};

struct gui_widgets {
    gui_window_t *window;
    gui_redraw_t *redraw;
    gui_widget_t root;
    gui_widget_t *hover, *focus, *capture;
    /* A widget without the keyboard whose text was selected with the mouse
     * (a label): gets the keys nobody else used, until the next left press. */
    gui_widget_t *selection;
    gui_widget_t *drag_over, *drag_source; /* Its drag hook is in use. */
    int active;
    int width, height; /* Canvas size the placed widgets were laid out for. */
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
/* Fixed bounds; drops any relative placement. Children placed relative to
 * the widget follow a size change. */
void gui_widget_set_bounds(gui_widget_t *, gui_rect_t);
/* Relative placement, kept up to date when the parent's size changes. Before
 * attachment it only records the placement; attaching computes the bounds. */
void gui_widget_place(gui_widget_t *, gui_place_t);
/* Lays the placed widgets out again after the canvas size changed (call it
 * after gui_resize) and then redraws everything. Painting and event handling
 * do it too when it was not called. */
void gui_widgets_layout(gui_widgets_t *);
void gui_widget_invalidate(gui_widget_t *);
/* Unclipped bounds in window coordinates, for mapping pointer events. */
gui_rect_t gui_widget_window_bounds(gui_widget_t *);
void gui_widgets_paint(gui_widgets_t *, gui_renderer_t *);
int gui_widgets_event(gui_widgets_t *, const gui_event_t *);
/* Hide or show a widget with its children (pages of tabs, optional parts).
 * Hiding drops the hover, focus and capture inside it. */
void gui_widget_set_hidden(gui_widget_t *, int hidden);
/* Attached and neither it nor an ancestor is hidden. */
int gui_widget_shown(const gui_widget_t *);
/* Move keyboard focus to an attached focusable widget, or clear it with NULL. */
void gui_widget_focus(gui_widgets_t *, gui_widget_t *);

/* Optional CSS-like appearance; zero-initialized keeps native defaults. */
typedef struct {int enabled,radius,border_width,pad_left,pad_right,text_scale;uint32_t border;int disabled;} gui_control_skin_t;
void gui_control_skin_paint(gui_renderer_t *,gui_rect_t,const gui_control_skin_t *,uint32_t bg,uint32_t border);
enum {
    GUI_BUTTON_LEGACY, GUI_BUTTON_PRIMARY, GUI_BUTTON_SECONDARY,
    GUI_BUTTON_GHOST, GUI_BUTTON_DANGER
};
typedef struct {
    gui_widget_t widget;
    const char *label; /* Borrowed while the button is in use. */
    uint32_t background, foreground, highlight;
    void (*activate)(void *);
    void *data;
    int disabled; /* Drawn muted, ignores input. Invalidate after changing it. */
    int variant;
    gui_control_skin_t skin;
    uint32_t border;
    const char *icon_name; /* borrowed theme resource name; NULL = no icon */
} gui_button_t;

void gui_button_init(gui_button_t *, gui_rect_t, const char *,
                     uint32_t background, uint32_t foreground, uint32_t highlight,
                     void (*activate)(void *), void *data);

/* Themed alternative to the explicit-color legacy initializer. */
void gui_button_init_variant(gui_button_t *, gui_rect_t, const char *, int variant,
                             void (*activate)(void *), void *data);
void gui_button_set_disabled(gui_button_t *, int disabled);
void gui_button_set_icon(gui_button_t *, const char *name);
#ifdef __cplusplus
}
#endif

#endif
