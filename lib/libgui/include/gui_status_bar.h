#ifndef GUI_STATUS_BAR_H
#define GUI_STATUS_BAR_H
#include <gui_theme.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Borrowed text. Setters invalidate the bar, including when the caller
 * edits a text buffer in place. A right segment is optional. */
typedef struct {
    gui_widget_t widget;
    const char *text, *detail;
    int detail_width;
    uint32_t background, border, foreground, detail_color;
    uint32_t text_color;
    int custom_color;
} gui_status_bar_t;
void gui_status_bar_init(gui_status_bar_t *,gui_rect_t,const char *,const char *,int);
void gui_status_bar_set_text(gui_status_bar_t *,const char *);
void gui_status_bar_set_detail(gui_status_bar_t *,const char *);
void gui_status_bar_set_color(gui_status_bar_t *,uint32_t);
void gui_status_bar_reset_color(gui_status_bar_t *);
void gui_style_status_bar(gui_widget_t *,const gui_palette_t *);
#ifdef __cplusplus
}
#endif
#endif
