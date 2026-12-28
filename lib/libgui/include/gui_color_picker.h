#ifndef GUI_COLOR_PICKER_H
#define GUI_COLOR_PICKER_H
#include <gui_widget.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct gui_color_picker gui_color_picker_t;
struct gui_color_picker {
    gui_widget_t widget;
    uint32_t rgb;
    int channel, disabled, dragging;
    uint32_t background, foreground, border, focus;
    void (*changed)(gui_color_picker_t *);
    void *data;
};
/* RGB888 selector, three channel sliders and a hex preview. Up/Down select
 * channel, Left/Right adjust (Shift: 16), Home/End set limits. Silent setter. */
void gui_color_picker_init(gui_color_picker_t *, gui_rect_t, uint32_t rgb,
                           void (*changed)(gui_color_picker_t *), void *data);
void gui_color_picker_set(gui_color_picker_t *, uint32_t rgb);
#ifdef __cplusplus
}
#endif
#endif
