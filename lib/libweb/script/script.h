#ifndef WEB_SCRIPT_H
#define WEB_SCRIPT_H
/* JavaScript of a page (QuickJS). core.c has the runtime, scripts, modules,
 * timers and events; dom.c the nodes; prelude.js most of the Web API in
 * JavaScript over the functions of native.c; the other files bigger parts.
 * Included by page/page.h. All functions do nothing when script is NULL. */
web_script_t *web_script_create(web_page_t *);
void web_script_policy(web_script_t *); /* the Content-Security-Policy of the page has changed; NULL: nothing to do */
void web_script_free(web_script_t *);
/* A classic script; url: for messages and import(). */
void web_script_run(web_script_t *,web_node_t *element,const char *text,size_t,const char *url);
/* A module with everything it imports. ready comes when it can run (ok) or can't be loaded; then web_module_run(), whose done comes after its top-level await. */
typedef struct web_module web_module_t;
typedef void (*web_module_fn)(void *ctx,int ok);
web_module_t *web_module_load(web_script_t *,web_node_t *,const char *url,const char *text,size_t,web_module_fn ready,void *ctx); /* text NULL: from the url */
void web_module_run(web_script_t *,web_module_t *,web_module_fn done,void *ctx);
void web_script_import_map(web_script_t *,const char *text,size_t);
int web_script_matches(web_script_t *,const char *pattern,const char *text); /* the pattern= attribute */
char *web_script_eval(web_script_t *,const char *text); /* the result as a string, "!..." after an error */
void web_script_inline(web_script_t *,web_node_t *,const char *name); /* an onclick= attribute came, changed or went */

char *web_script_blob(web_page_t *,const char *url,size_t *n,char **type); /* the bytes behind a blob: address, malloc; NULL: there are none */

/* ---- what the page tells ---- */
enum { WEB_EVENT_BUBBLES=1, WEB_EVENT_CANCELABLE=2 };
/* They return 1 when a listener called preventDefault(). target NULL: the window; the document is its node. */
int web_event(web_page_t *,web_node_t *target,const char *type,unsigned flags);
int web_event_mouse(web_page_t *,web_node_t *target,const char *type,const web_input_event_t *,int detail,web_node_t *related); /* click, mouse*, pointer*, wheel, contextmenu... with what bubbles of each */
int web_font_style(web_page_t *,web_arena_t *,const char *font,css_style_t *); /* a style from the text of `font`; 0: not valid */
char *web_kept(web_page_t *,web_node_t *,const char *name); /* a property without effect on the layout (style/kept.c), computed; NULL without scripts; free() */
int web_event_key(web_page_t *,web_node_t *target,const char *type,const web_input_event_t *);
int web_event_input(web_page_t *,web_node_t *target,const char *type,const char *kind,const char *data); /* beforeinput, input */
int web_event_named(web_page_t *,web_node_t *target,const char *type,const char *name,const char *value,const char *other); /* hashchange (old, new), popstate (state), animation* and transition* (name, seconds, pseudo), error (message, url), focus* (-) */
int web_event_focus(web_page_t *,web_node_t *target,const char *type,web_node_t *related);
int web_event_submit(web_page_t *,web_node_t *form,web_node_t *submitter);
void web_script_changed(web_page_t *,web_node_t *,int what,const char *attribute,const char *old,web_node_t *added,web_node_t *removed,web_node_t *prev,web_node_t *next); /* for MutationObserver; see web_script_watches() */
int web_script_watches(const web_page_t *); /* somebody observes mutations or has custom elements */
void web_script_element(web_page_t *,web_node_t *,int what,const char *attribute,const char *old,const char *now); /* custom elements: 0 came, 1 left, 2 an attribute */

/* ---- time ---- */
double web_script_next(const web_script_t *); /* when a timer is due; INFINITY: never; 0: something waits for the next picture */
void web_script_timers(web_script_t *);
void web_script_frame(web_script_t *,double now); /* requestAnimationFrame, then the observers of size and place after the layout */
void web_script_observe(web_script_t *);
void web_script_jobs(web_script_t *); /* promises */
int web_script_running(const web_script_t *); /* one of its scripts is on the stack */
int web_script_busy(const web_script_t *); /* requests of its own are on the way */
#endif
