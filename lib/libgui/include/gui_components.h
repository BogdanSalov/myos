#ifndef GUI_COMPONENTS_H
#define GUI_COMPONENTS_H
#include <gui_theme.h>
#include <gui_timing.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Passive rounded container. Inset children to avoid rounded corners. */
typedef struct {
    gui_widget_t widget;
    uint32_t background, border;
    int radius;
} gui_card_t;
void gui_card_init(gui_card_t *, gui_rect_t);
void gui_style_card(gui_widget_t *, const gui_palette_t *);

enum { GUI_NOTICE_INFO, GUI_NOTICE_SUCCESS, GUI_NOTICE_WARNING, GUI_NOTICE_ERROR };
typedef struct {
    gui_widget_t widget;
    const char *title, *message; /* borrowed */
    int kind;
    uint32_t background, foreground, muted, accent, info_accent;
} gui_notice_t;
void gui_notice_init(gui_notice_t *, gui_rect_t, int kind, const char *, const char *);
void gui_notice_set(gui_notice_t *, int kind, const char *, const char *);
void gui_style_notice(gui_widget_t *, const gui_palette_t *);

/* Noninteractive progress indicator. -1 is indeterminate; otherwise
 * 0..1000. Poll tick/deadline from the GUI event loop for animation. */
typedef struct {
    gui_widget_t widget;
    int value, phase;
    uint32_t track, fill;
} gui_progress_t;
void gui_progress_init(gui_progress_t *, gui_rect_t, int value);
void gui_progress_set(gui_progress_t *, int value);
void gui_progress_tick(gui_progress_t *, uint64_t now_ms);
uint64_t gui_progress_deadline(const gui_progress_t *, uint64_t now_ms);
void gui_style_progress(gui_widget_t *, const gui_palette_t *);
#ifdef __cplusplus
}
#endif
#endif
