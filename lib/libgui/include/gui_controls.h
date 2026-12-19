#ifndef GUI_CONTROLS_H
#define GUI_CONTROLS_H

#include <gui_widget.h>

typedef struct {
    gui_widget_t widget;
    const char *text;
    uint32_t color;
} gui_label_t;

/* Text is borrowed. Invalidate the label after changing the contents in place. */
void gui_label_init(gui_label_t *, gui_rect_t, const char *, uint32_t color);

typedef struct {
    gui_widget_t widget;
    int row_height, count, offset, selected;
    int inset, scrollbar;
    uint32_t selection, stripe, track, thumb;
    void (*paint_row)(gui_renderer_t *, gui_rect_t bounds, int index, int selected);
    void (*select_row)(int index);
} gui_list_view_t;

/* The application owns the data and selection. Supply their current values
 * before recording a frame. The view draws only the rows inside the clip. */
void gui_list_view_init(gui_list_view_t *, int row_height,
                        void (*paint_row)(gui_renderer_t *, gui_rect_t, int, int),
                        void (*select_row)(int));
void gui_list_view_update(gui_list_view_t *, int count, int offset, int selected);
/* Index of the row at window point x, y, or -1 (e.g. for a context menu). */
int gui_list_view_row_at(const gui_list_view_t *, int x, int y);

/* Single-line text entry. The caller owns the NUL-terminated UTF-8 buffer;
 * it holds at most GUI_TEXT_FIELD_MAX bytes of text. Keys: characters,
 * Left/Right/Home/End, Backspace (Ctrl: to the start), Delete, Enter calls
 * activate. Escape and Tab are left to the window. */
#define GUI_TEXT_FIELD_MAX 255
#define GUI_TEXT_FIELD_PASSWORD 1 /* Shown as '*' unless revealed. */
#define GUI_TEXT_FIELD_ASCII    2 /* Accept only printable ASCII. */

typedef struct {
    gui_widget_t widget;
    char *text;
    size_t capacity, length, cursor; /* Byte offsets on UTF-8 boundaries. */
    int scroll;                      /* Pixels hidden at the left edge. */
    unsigned flags;
    int reveal;
    const char *placeholder;         /* Borrowed; shown while empty. */
    uint32_t background, foreground, border, focus_border, placeholder_color;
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

#endif
