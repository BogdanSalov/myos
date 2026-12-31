#ifndef GUI_CONTROLS_H
#define GUI_CONTROLS_H

#include <gui_drag.h>
#include <gui_widget.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    gui_widget_t widget;
    const char *text;
    uint32_t color;
    size_t cursor, anchor;           /* Byte offsets; the selection lies between them */
    unsigned long last_click;        /* while it is widget.tree->selection. */
    size_t last_click_pos;
} gui_label_t;

/* Its text can be selected with the mouse and copied (gui_edit.h).
 * Text is borrowed. Invalidate the label after changing the contents in place. */
void gui_label_init(gui_label_t *, gui_rect_t, const char *, uint32_t color);

typedef struct {
    gui_widget_t widget;
    int row_height, count, offset, selected;
    int inset, scrollbar;
    uint32_t selection, stripe, track, thumb;
    void (*paint_row)(gui_renderer_t *, gui_rect_t bounds, int index, int selected);
    void (*select_row)(int index);
    void (*drag_row)(int index);     /* Optional: the user pulls a row: gui_widget_drag. */
    gui_drag_press_t press;
    int pressed;                     /* The row of the press. */
    int hot_row;
    int (*is_selected)(void *,int); /* optional borrowed selection predicate */
    void (*select_modified)(void *,int,unsigned); /* optional modifier-aware selection */
    void *selection_data;
} gui_list_view_t;

/* The application owns the data and selection. Supply their current values
 * before recording a frame. The view draws only the rows inside the clip. */
void gui_list_view_init(gui_list_view_t *, int row_height,
                        void (*paint_row)(gui_renderer_t *, gui_rect_t, int, int),
                        void (*select_row)(int));
void gui_list_view_update(gui_list_view_t *, int count, int offset, int selected);
/* Index of the row at window point x, y, or -1 (e.g. for a context menu). */
int gui_list_view_row_at(const gui_list_view_t *, int x, int y);
int gui_list_view_is_selected(const gui_list_view_t *,int row);

/* Single-line text entry. The caller owns the NUL-terminated UTF-8 buffer;
 * it holds at most GUI_TEXT_FIELD_MAX bytes of text. Keys: characters,
 * Left/Right/Home/End (Shift selects), Backspace (Ctrl: to the start), Delete,
 * Enter calls activate. Escape and Tab are left to the window. The mouse
 * selects, a double click a word; copy and paste: gui_edit.h; the selection can be
 * dragged, text dropped. A hidden password can't be copied or dragged; pasted line breaks become spaces. */
#define GUI_TEXT_FIELD_MAX 4095
#define GUI_TEXT_FIELD_PASSWORD 1 /* Shown as '*' unless revealed. */
#define GUI_TEXT_FIELD_ASCII    2 /* Accept only printable ASCII. */
#define GUI_TEXT_FIELD_READONLY 4 /* Select and copy, but do not edit. */

typedef struct {
    gui_widget_t widget;
    char *text;
    size_t capacity, length, cursor; /* Byte offsets on UTF-8 boundaries. */
    size_t anchor;                   /* The selection lies between it and cursor. */
    unsigned long last_click;
    size_t last_click_pos;
    gui_drag_press_t press;          /* On the selection: a click or a drag. */
    int dragged;                     /* The selection is what is dragged now. */
    size_t drop_pos;                 /* Where a drop would go, (size_t)-1: none. */
    int scroll;                      /* Pixels hidden at the left edge. */
    unsigned flags;
    int reveal;
    const char *placeholder;         /* Borrowed; shown while empty. */
    uint32_t background, foreground, border, focus_border, placeholder_color, selection;
    gui_control_skin_t skin;
    void (*changed)(void *);         /* After every edit. */
    void (*activate)(void *);        /* Enter. */
    void *data;
} gui_text_field_t;

void gui_text_field_init(gui_text_field_t *, gui_rect_t, char *buffer,
                         size_t capacity, unsigned flags);
/* Replaces the text (cleared buffer first, so old secrets do not linger). */
void gui_text_field_set_text(gui_text_field_t *, const char *);
void gui_text_field_set_reveal(gui_text_field_t *, int reveal);

typedef struct {
    gui_widget_t widget;
    const char *label; /* Borrowed. */
    int checked;
    gui_control_skin_t skin;
    int radio;
    uint32_t box, mark, foreground, highlight;
    void (*toggled)(void *);
    void *data;
} gui_check_box_t;

/* Click, Space or Enter toggles and then calls toggled. */
void gui_check_box_init(gui_check_box_t *, gui_rect_t, const char *label, int checked,
                        void (*toggled)(void *), void *data);

/* A picture: RGBA8888 rows of width pixels, borrowed while the widget is in
 * use. COVER fills the bounds and crops the middle, CONTAIN shows the whole
 * picture centered, STRETCH ignores the aspect ratio. The background shows
 * around and through the picture (alpha); with no pixels only it is drawn. */
enum { GUI_IMAGE_COVER, GUI_IMAGE_CONTAIN, GUI_IMAGE_STRETCH };

typedef struct {
    gui_widget_t widget;
    const uint8_t *rgba;
    uint32_t width, height;
    int fit;
    uint32_t background;
} gui_image_t;

void gui_image_init(gui_image_t *, gui_rect_t, const uint8_t *rgba,
                    uint32_t width, uint32_t height, int fit, uint32_t background);

/* A plain area: fills its bounds with background and draws the edges
 * named in borders (GUI_PANEL_*) in border. A container for other widgets
 * (attach them to panel.widget); it takes no input itself. */
enum { GUI_PANEL_TOP = 1, GUI_PANEL_BOTTOM = 2, GUI_PANEL_LEFT = 4, GUI_PANEL_RIGHT = 8 };

typedef struct {
    gui_widget_t widget;
    uint32_t background, border;
    unsigned borders;
} gui_panel_t;

void gui_panel_init(gui_panel_t *, uint32_t background, uint32_t border, unsigned borders);

/* A horizontal bar showing a fraction (0..1000 permille) with a text over
 * it ("CPU 12%"). gui_meter_set redraws only when something changed. */
#define GUI_METER_TEXT 64

typedef struct {
    gui_widget_t widget;
    int permille;
    char text[GUI_METER_TEXT];
    uint32_t background, fill, foreground, border;
} gui_meter_t;

void gui_meter_init(gui_meter_t *, uint32_t fill);
void gui_meter_set(gui_meter_t *, int permille, const char *text);

/* A slider: a value from 0 to max chosen on a line. Press or drag anywhere on
 * it, the wheel, or Left/Right while it has the focus. changed runs for every
 * step; final is 0 while the user still drags, for programs that act on the
 * end only. gui_slider_set does not call it and is ignored during a drag. */
typedef struct gui_slider gui_slider_t;

struct gui_slider {
    gui_widget_t widget;
    int value, max, step;            /* step: of the wheel and the keys. */
    int disabled;                    /* Drawn without its handle, ignores input. */
    int dragging;
    uint32_t track, fill, handle;
    void (*changed)(gui_slider_t *, int final);
    void *data;
};

void gui_slider_init(gui_slider_t *, int max, int step,
                     void (*changed)(gui_slider_t *, int final), void *data);
void gui_slider_set(gui_slider_t *, int value);

/* Tabs: a row of titles, each with an optional page: any widget the
 * program attached and placed (usually all in the same spot). The chosen
 * tab's page is shown, the others are hidden (gui_widget_set_hidden), so
 * only that page is drawn and gets input. Click a title, or Left/Right while
 * the tab row has the focus. changed runs after a switch made by the user or
 * by gui_tabs_select. */
#define GUI_TABS_MAX    12
#define GUI_TABS_HEIGHT 28

typedef struct gui_tabs gui_tabs_t;

struct gui_tabs {
    gui_widget_t widget;
    const char *labels[GUI_TABS_MAX];   /* Borrowed. */
    gui_widget_t *pages[GUI_TABS_MAX];  /* NULL: the tab has no page widget. */
    int count, selected, hot_tab;
    /* Optional browser-style actions; ordinary tab rows remain unchanged. */
    void (*close_requested)(gui_tabs_t *, int index);
    void (*add_requested)(gui_tabs_t *);
    void (*changed)(gui_tabs_t *, int index);
    void *data;
    uint32_t background, foreground, active_background, active_foreground,
             accent, line, hover;
};

void gui_tabs_init(gui_tabs_t *, void (*changed)(gui_tabs_t *, int), void *data);
/* Its index, or -1 when full. The page is hidden unless it is the first. */
int gui_tabs_add(gui_tabs_t *, const char *label, gui_widget_t *page);
/* Show tab index. */
void gui_tabs_select(gui_tabs_t *, int index);
/* The tab under window point x, y, or -1. */
int gui_tabs_at(const gui_tabs_t *, int x, int y);
void gui_tabs_set_actions(gui_tabs_t *, void (*add)(gui_tabs_t *),
                          void (*close)(gui_tabs_t *, int));

/* On/off switch. The optional label is borrowed. The setter is silent;
 * mouse and keyboard changes call changed after invalidating the widget.
 * Set disabled to suppress user input, then invalidate the widget. */
typedef struct gui_switch gui_switch_t;
struct gui_switch {
    gui_widget_t widget;
    const char *label;
    int checked, disabled;
    uint32_t off, on, knob, foreground, focus;
    void (*changed)(gui_switch_t *);
    void *data;
};

void gui_switch_init(gui_switch_t *, gui_rect_t, const char *label, int checked,
                     void (*changed)(gui_switch_t *), void *data);
void gui_switch_set(gui_switch_t *, int checked);

/* Exclusive selection from a row of equally sized segments. Labels and
 * their array are borrowed; count <= 0 or NULL labels means an empty row.
 * A nonempty row always has one selected item. The setter is silent;
 * invalid indices are ignored. Arrow keys, Home/End and clicks select. */
typedef struct gui_segmented gui_segmented_t;
struct gui_segmented {
    gui_widget_t widget;
    const char *const *labels;
    int count, selected, disabled;
    uint32_t background, active, foreground, active_foreground, border, focus;
    void (*changed)(gui_segmented_t *);
    void *data;
};

void gui_segmented_init(gui_segmented_t *, gui_rect_t, const char *const *labels,
                        int count, int selected, void (*changed)(gui_segmented_t *), void *data);
void gui_segmented_set(gui_segmented_t *, int selected);

/* Integer stepper: minus/plus buttons, arrow keys, Home/End and wheel.
 * Values saturate at min/max; max < min becomes min, step <= 0 becomes 1.
 * This control displays a number but is not an editable text field.
 * The setter is silent. User changes call changed only on a new value. */
typedef struct gui_stepper gui_stepper_t;
struct gui_stepper {
    gui_widget_t widget;
    int min, max, step, value, disabled;
    uint32_t background, button, foreground, border, focus;
    void (*changed)(gui_stepper_t *);
    void *data;
};

void gui_stepper_init(gui_stepper_t *, gui_rect_t, int min, int max, int step, int value,
                      void (*changed)(gui_stepper_t *), void *data);
void gui_stepper_set(gui_stepper_t *, int value);

/* Noneditable drop-down. Labels and the array are borrowed. Up/Down
 * select directly; Space/Enter or click opens the popup. At most
 * GUI_MENU_MAX_ITEMS entries. The setter is silent; invalid indices ignored. */
typedef struct gui_combo gui_combo_t;
struct gui_combo {
    gui_widget_t widget;
    const char *const *labels;
    int count, selected, disabled;
    gui_control_skin_t skin;
    uint32_t background, foreground, border, focus;
    void (*changed)(gui_combo_t *);
    void *data;
};
void gui_combo_init(gui_combo_t *, gui_rect_t, const char *const *labels,
                    int count, int selected, void (*changed)(gui_combo_t *), void *data);
void gui_combo_set(gui_combo_t *, int index);

/* Tree items in preorder. Depth starts at zero, increases by at most one.
 * The caller owns the mutable array and borrowed labels. The tree changes
 * expanded flags in place; call update after replacing/editing the model.
 * Selection is a model index, not a visible row (-1 means none).
 * changed runs on user selection/expansion; setters are silent. */
typedef struct {
    const char *label;
    int depth, expanded;
} gui_tree_item_t;
typedef struct gui_tree_view gui_tree_view_t;
struct gui_tree_view {
    gui_widget_t widget;
    gui_tree_item_t *items;
    int count, selected, offset, row_height;
    uint32_t background, foreground, selection, accent;
    void (*changed)(gui_tree_view_t *);
    void *data;
};
void gui_tree_view_init(gui_tree_view_t *, gui_rect_t, int row_height,
                        void (*changed)(gui_tree_view_t *), void *data);
/* Invalid preorder is rejected without changing the view. */
int gui_tree_view_update(gui_tree_view_t *, gui_tree_item_t *, int count);
void gui_tree_view_select(gui_tree_view_t *, int index);
void gui_tree_view_expand(gui_tree_view_t *, int index, int expanded);

#ifdef __cplusplus
}
#endif

#endif
