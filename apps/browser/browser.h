#ifndef BROWSER_H
#define BROWSER_H
/* The Web Browser: a window with tabs around libweb (web.h). Every tab is a
 * web_view_t with a thread of its own; the window never waits for a page.
 * browser.c: the window, tabs, commands, the loop; view.c: the picture of the
 * page and its input; ask.c: what pages ask for (messages, files, lists,
 * menus); calendar.c: the calendar of date fields; fonts.c: the installed fonts. */
#include <web.h>
#include <gui.h>
#include <gui_controls.h>
#include <gui_redraw.h>
#include <gui_widget.h>

typedef struct browser_tab {
    web_view_t *page;
    web_state_t state;
    char label[64];
    float zoom;
    int width, height, x, y;    /* what the page knows about its size and place */
    float scale;
    int opened;                 /* by another page: only such a tab may close itself */
} browser_tab_t;

/* browser.c */
extern gui_window_t *browser_window;
extern gui_widgets_t browser_widgets;
browser_tab_t *browser_tab(void);                       /* the one that is shown */
browser_tab_t *browser_open(const char *url, int show); /* NULL: no more tabs */
void browser_show(browser_tab_t *);
void browser_close(browser_tab_t *);
int browser_has(const browser_tab_t *);                 /* not closed meanwhile */
void browser_say(const char *text);                     /* in the status bar, until the page says something */
void browser_zoom(int steps);                           /* 0: back to 100 % */
void browser_poll(void);                                /* looks at the pages again before the next wait */

/* view.c */
typedef struct {
    gui_widget_t widget;
    int inside;                 /* the page knows that the pointer is over it */
} browser_view_t;
void browser_view_init(browser_view_t *);
void browser_view_leave(browser_view_t *);
void browser_view_damage(browser_view_t *, gui_redraw_t *); /* redraws what changed in the picture */
void browser_view_hold(void);   /* the picture stays as it is while a frame is drawn */
void browser_view_release(void);
int browser_key_name(const gui_event_t *, char key[16], char code[16], char text[8]);

/* ask.c */
void browser_ask(browser_tab_t *, browser_view_t *);    /* answers what the page asks; one question to the user at a time */
int browser_asking(void);
int browser_ask_event(const gui_event_t *);             /* events of the question's window */
void browser_ask_cancel(const browser_tab_t *);         /* the tab goes away; NULL: all */

/* calendar.c */
int browser_calendar(const web_request_t *, browser_view_t *, void (*done)(int ok, const char *day)); /* -1: it can't be shown */
gui_widget_t *browser_calendar_widget(void);            /* NULL: closed */
void browser_calendar_close(void);

/* fonts.c */
size_t browser_fonts(web_font_file_t **);               /* all fonts of fontd, mapped for the life of the program */
#endif
