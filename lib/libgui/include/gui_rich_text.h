#ifndef GUI_RICH_TEXT_H
#define GUI_RICH_TEXT_H
#include <gui_widget.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { GUI_RICH_UNDERLINE = 1, GUI_RICH_BACKGROUND = 2 };
typedef struct {
    const char *text;
    uint32_t foreground, background;
    int scale; /* 1..8, clamped. */
    unsigned flags;
} gui_rich_span_t;
typedef struct {
    gui_widget_t widget;
    const gui_rich_span_t *spans;
    int count;
} gui_rich_text_t;
/* Read-only UTF-8 spans. Text and array are borrowed. Word wrap, explicit
 * newlines, colors, backgrounds, underline and scale; no markup parser.
 * All lines use the tallest span's line height. */
void gui_rich_text_init(gui_rich_text_t *, gui_rect_t, const gui_rich_span_t *, int count);
void gui_rich_text_set(gui_rich_text_t *, const gui_rich_span_t *, int count);
int gui_rich_text_height(const gui_rich_text_t *, int width);
#ifdef __cplusplus
}
#endif
#endif
