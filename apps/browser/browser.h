#ifndef MYOS_BROWSER_INTERNAL_H
#define MYOS_BROWSER_INTERNAL_H
#include <web.h>
#include <pthread.h>
#include <gui_widget.h>
#include <gui_font.h>

#define HISTORY_MAX 32
#define TAB_MAX 8
#define BROWSER_PAD 12
#define BROWSER_TRACK 12
#define BROWSER_CONTENT_INSET (2*BROWSER_PAD+BROWSER_TRACK)

typedef struct { char *location; int local; } history_entry_t;
typedef struct {
    web_page_t page;
    web_session_t *session;
    web_layout_t layout;
    gui_font_t *web_fonts[WEB_FONT_MAX];unsigned web_fonts_tried;
    history_entry_t history[HISTORY_MAX];
    int count, current, offset, zoom, selected, fragment_pending;
    int layout_zoom,layout_valid;
    uint64_t document_ms,image_ms;
    long http_status;
    int images_stopped;
    char label[64], status[256];
} browser_tab_t;

typedef struct {
    gui_widget_t widget;
    browser_tab_t *tab;
    void (*navigate)(const char *);
    void (*navigate_form)(web_form_request_t *);
    void (*report)(const char *);
    struct browser_forms *forms;
    int scroll_drag,scroll_grab,scroll_press,content_press,loading;
} browser_view_t;
size_t browser_view_hit(browser_view_t *,int,int);
size_t browser_forms_focus_block(browser_view_t *);
void browser_view_init(browser_view_t *,void (*navigate)(const char *));
void browser_view_set(browser_view_t *,browser_tab_t *);
void browser_view_scroll(browser_view_t *,int64_t delta);
void browser_view_scroll_at(browser_view_t *,int x,int y,int delta,int horizontal);
void browser_forms_sync(browser_view_t *);
void browser_forms_clear(browser_view_t *);
void browser_forms_position(browser_view_t *);
void browser_forms_destroy(browser_view_t *);

browser_tab_t *tab_create(void);
void browser_fonts_clear(browser_tab_t *);
gui_font_t *browser_font_face(browser_tab_t *,const web_block_t *);
void tab_destroy(browser_tab_t *);
int tab_commit(browser_tab_t *, const char *location, int local, int history_index);
const history_entry_t *tab_location(const browser_tab_t *);

typedef struct {
    pthread_t thread;
    browser_tab_t *tab;
    char *location, *effective;
    int local, index, cancel, finished, active, success, scripting, discard;
    web_window_metrics_t window;
    int images,next_local,next_index,next_scripting;
    char *next_location;
    web_form_request_t *form,*next_form;
    web_resource_request_t image_requests[WEB_RESOURCE_MAX];
    size_t image_count;
    uint64_t started_ms,ready_ms;
    web_page_t page;
    char error[256];
    long status;
} browser_job_t;

int job_start(browser_job_t *, browser_tab_t *, const char *, int local, int index,int scripting,web_window_metrics_t window);
int job_start_request(browser_job_t *,browser_tab_t *,const char *,int,int,int,web_window_metrics_t,web_form_request_t *);
int job_start_images(browser_job_t *,browser_tab_t *,long status);
int job_finished(const browser_job_t *);
void job_cancel(browser_job_t *);
void job_join(browser_job_t *);
void job_clear(browser_job_t *);
#endif
