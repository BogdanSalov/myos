#include <gui_theme.h>
#ifndef VIDEO_VIEW_H
#define VIDEO_VIEW_H

#include <gui_widget.h>
#include "picture.h"
#include "subtitles.h"

/* The picture with what is written on it, and the bar with the controls. */

#define C_PANEL (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define C_LINE (gui_theme_default()->colors[GUI_COLOR_BORDER])
#define C_TEXT (gui_theme_default()->colors[GUI_COLOR_TEXT])
#define C_MUTED (gui_theme_default()->colors[GUI_COLOR_MUTED])
#define C_RED       0xEF7777

typedef struct {
    gui_widget_t widget;
    const picture_t *picture;       /* NULL: none */
    int width, height;              /* the size it should have, for its proportions */
    const subtitle_view_t *subtitles;
    int covered;                    /* pixels at the bottom that the bar hides */
    int note;                       /* a sign that only sound is played */
    char message[256];              /* in the middle */
    int message_bad;
    char notice[128];               /* in the corner, for a moment */
    int (*event)(const gui_event_t *);
} screen_t;

void screen_init(screen_t *, int (*event)(const gui_event_t *));
/* Where the picture is, in window coordinates. */
gui_rect_t screen_picture_area(screen_t *);

typedef struct {
    gui_widget_t widget;
    int over;                       /* over the picture, which shows through */
} bar_t;

void bar_init(bar_t *);

#endif
