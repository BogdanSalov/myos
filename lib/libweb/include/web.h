#ifndef MYOS_WEB_H
#define MYOS_WEB_H
/* libweb shows web pages. A web_engine_t holds what all pages of a program
 * share: the network, its cookies and cache, fonts, storage. A web_view_t is
 * one tab: a page with its history, on a thread of its own, so a slow script
 * never stops the window. The program sends it input and reads pictures,
 * the state and requests; every call here returns at once (except the ones
 * that say otherwise) and may come from any one thread. */
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct web_engine web_engine_t;
typedef struct web_view web_view_t;
typedef struct { const void *data; size_t size; } web_font_file_t;
typedef struct {
    const web_font_file_t *fonts; size_t font_count; /* must outlive the engine; the first one is the usual font */
    const char *storage; /* a directory for localStorage and cookies; NULL: they are forgotten at the end */
    const char *languages; /* "uk,en-US"; NULL: English */
    void (*log)(const char *level,const char *text); /* console messages, from any thread; may be NULL */
} web_engine_config_t;
web_engine_t *web_engine_create(const web_engine_config_t *);
void web_engine_destroy(web_engine_t *); /* after all views */

/* wake: there is something new to read; called on the thread of the page, should only wake the program. */
web_view_t *web_view_create(web_engine_t *,void (*wake)(void *),void *ctx);
void web_view_destroy(web_view_t *); /* waits for the page to stop */

/* ---- what to show ---- */
void web_view_navigate(web_view_t *,const char *url); /* also "file:///path", "about:blank" */
void web_view_save(web_view_t *,const char *url,const char *name); /* gets a file: WEB_ASK_DOWNLOAD comes with it; name: NULL: its own */
void web_view_load_html(web_view_t *,const char *html,size_t,const char *url);
void web_view_history(web_view_t *,int delta);
void web_view_reload(web_view_t *,int from_server);
void web_view_stop(web_view_t *);
void web_view_scripts(web_view_t *,int on); /* for the next page; on at the start */
/* width, height: pixels of the picture; scale: pixels in one CSS pixel. */
void web_view_resize(web_view_t *,int width,int height,float scale);
typedef struct { int x,y,width,height,screen_width,screen_height,available_width,available_height; } web_screen_t; /* of the window, for window.screenX and the like */
void web_view_screen(web_view_t *,const web_screen_t *);
void web_view_show(web_view_t *,int visible); /* a hidden page doesn't draw */

/* ---- input; x, y: pixels of the picture ---- */
enum { WEB_MOD_SHIFT=1, WEB_MOD_CTRL=2, WEB_MOD_ALT=4, WEB_MOD_META=8 };
enum { WEB_MOUSE_MOVE, WEB_MOUSE_DOWN, WEB_MOUSE_UP, WEB_MOUSE_LEAVE };
void web_view_mouse(web_view_t *,int type,int x,int y,int button,unsigned mods); /* button: 0 left, 1 middle, 2 right */
void web_view_wheel(web_view_t *,int x,int y,float dx,float dy,unsigned mods); /* CSS pixels to scroll */
/* key, code: as in KeyboardEvent ("a", "Enter"; "KeyA"); text: what it types or NULL. */
void web_view_key(web_view_t *,int down,const char *key,const char *code,const char *text,unsigned mods,int repeat);
void web_view_paste(web_view_t *,const char *text);
void web_view_focus(web_view_t *,int focused);
enum { WEB_DO_COPY, WEB_DO_CUT, WEB_DO_SELECT_ALL, WEB_DO_UNDO, WEB_DO_REDO, WEB_DO_LEAVE_FULLSCREEN, WEB_DO_PRINT }; /* print: WEB_ASK_DOWNLOAD comes with a PDF */
void web_view_do(web_view_t *,int command);
void web_view_find(web_view_t *,const char *text,int backwards); /* the next place; NULL: no more */

/* ---- what came out ---- */
typedef enum { WEB_CURSOR_DEFAULT, WEB_CURSOR_POINTER, WEB_CURSOR_TEXT, WEB_CURSOR_MOVE, WEB_CURSOR_WAIT, WEB_CURSOR_NO, WEB_CURSOR_RESIZE_X, WEB_CURSOR_RESIZE_Y, WEB_CURSOR_RESIZE_NWSE, WEB_CURSOR_RESIZE_NESW, WEB_CURSOR_CROSS, WEB_CURSOR_NONE } web_cursor_t;
typedef struct {
    char url[2048],title[256],status[256]; /* status: a link under the mouse, or an error */
    uint8_t loading,can_back,can_forward,secure,editing,fullscreen; web_cursor_t cursor; /* editing: keys go to a field; fullscreen: an element wants the whole screen, until Escape or WEB_DO_LEAVE_FULLSCREEN */
    int http_status; unsigned frames,loads; /* frames: pictures drawn so far; loads: pages shown so far */
    unsigned script_errors,failed_loads;
} web_state_t;
void web_view_state(web_view_t *,web_state_t *);
/* The picture: 0xffRRGGBB. Stays as it is until web_view_unlock(). NULL: nothing drawn yet. damage: what changed since the last call with one, x0 y0 x1 y1; may be NULL. */
const uint32_t *web_view_lock(web_view_t *,int *width,int *height,int *stride,int damage[4]);
void web_view_unlock(web_view_t *);

/* What the page wants from the program; some wait for web_view_answer(). */
enum {
    WEB_ASK_OPEN,      /* url in a new tab */
    WEB_ASK_DOWNLOAD,  /* a file to keep; url; text: its name; data, size: the content */
    WEB_ASK_COPY,      /* text for the clipboard */
    WEB_ASK_PASTE,     /* answer: the text of the clipboard */
    WEB_ASK_ALERT,     /* text; answer: anything */
    WEB_ASK_CONFIRM,   /* text; answer: ok */
    WEB_ASK_PROMPT,    /* text, value: what to start with; answer: ok and a text */
    WEB_ASK_FILES,     /* value: the accept attribute, flag: many; answer: paths with '\n' between them */
    WEB_ASK_SELECT,    /* text: lines of a list ("-": a heading, "!": not for choosing, "*": chosen, " " the others, then the label), x y w h: where; answer: the number of the line */
    WEB_ASK_DATE,      /* text: "date", "week" or "month", then lines with the first and the last day (may be empty); value: the day now (2024-02-09), x y w h: where; answer: a day, "": none */
    WEB_ASK_MENU,      /* a menu at x, y; url: of a link, value: of a picture, text: selected text, flag: in a field */
    WEB_ASK_CLOSE      /* window.close() */
};
typedef struct { int kind,id,flag,x,y,w,h; char *url,*text,*value; void *data; size_t size; } web_request_t; /* x y w h: pixels of the picture */
int web_view_request(web_view_t *,web_request_t *); /* takes the next one; 0: none */
void web_request_free(web_request_t *);
void web_view_answer(web_view_t *,int id,int ok,const char *text);

/* ---- for tests; these wait ---- */
int web_view_wait(web_view_t *,int timeout_ms); /* until the page is loaded and has nothing to do; 0: the time is over */
char *web_view_eval(web_view_t *,const char *script,int timeout_ms); /* the result as a string, "!..." after an error; free() */

/* ---- addresses ---- */
char *web_address(const char *typed); /* what a person typed in the address field as a full address; NULL: it is not one */
char *web_url_resolve(const char *base,const char *reference); /* NULL: not valid; free() */
#ifdef __cplusplus
}
#endif
#endif
