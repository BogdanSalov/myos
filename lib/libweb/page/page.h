#ifndef WEB_PAGE_H
#define WEB_PAGE_H
/* A live page: the document, what it loads, its style, layout and picture,
 * input and forms. All of it belongs to the thread of its view (view.c);
 * other threads only post tasks. The parts:
 *   view.c    the thread, its queue, history, the public API
 *   page.c    from the address to a picture: update and drawing
 *   parse.c   the parser with scripts and document.write()
 *   load.c    what a page may fetch, style sheets, pictures, fonts
 *   input.c   mouse, keys, focus, selection, scrolling
 *   forms.c   the live values of controls, editing, sending
 * Nodes are never freed before the document is, so pointers to them stay. */
#include <web.h>
#include "../paint/paint.h"
#include "../network/loader.h"
#include "../security/csp.h"
#include "../media/media.h"
#include <lexbor/dom/interfaces/character_data.h>
#include <pthread.h>

typedef struct web_page web_page_t;
typedef struct web_script web_script_t;
typedef struct web_sheet web_sheet_t;
typedef lxb_dom_node_t web_node_t;
struct web_engine {
    web_loader_t *loader; web_font_file_t *fonts; size_t font_count; char *storage,*languages; void (*log)(const char *,const char *);
    pthread_mutex_t lock,port_lock,db_lock; struct web_db *dbs; /* script/db.c */ struct web_port *ports; struct web_worker *shared; /* script/ports.c */ struct web_blob *blobs; struct web_store *stores; /* localStorage, script/storage.c */
    char agent[200];
};
/* The page of a worker: no picture and no window, script/ports.c. */
struct web_worker_scope { int shared; uint32_t port; char *name,*origin; struct web_module *module; }; void web_worker_scope_free(struct web_worker_scope *); void web_ports_end(web_engine_t *); void web_dbs_free(web_engine_t *);
void web_stores_free(web_engine_t *); void web_stores_leave(web_engine_t *,web_view_t *); /* sessionStorage of a closed tab */
uint64_t web_now(void); /* milliseconds, steady */
double web_clock(void); /* the same with fractions */

/* ---- what hangs on a node: node->user ---- */
typedef struct web_edit { struct web_edit *next; char *text; uint32_t from,to; } web_edit_t; /* for undo */
typedef struct {
    char *value; /* NULL: what the attributes say */
    uint32_t anchor,caret; /* bytes of the value */
    float scroll_x,scroll_y; uint8_t changed,checked_set,checked,mixed,select_set; /* changed: by the user since the focus came, for `change` */
    char *at_focus; char *files; /* paths with '\n' between them */
    web_edit_t *undo,*redo; int *parts; uint8_t part,typed; /* of a date: what is being typed, the chosen part, its digits so far */ uint8_t typing; char *custom_error;
} web_field_t;
typedef struct web_extra {
    void *wrapper; /* the object of a script */
    web_field_t *field; float scroll_x,scroll_y; web_surface_t *canvas; struct web_gl *gl; /* what draws on it */ web_page_t *frame;
    web_node_t *shadow,*host; /* an attached shadow root; of a root: its element */
    css_styler_t *styler; web_sheet_t **adopted; uint32_t adopted_count; /* of a shadow root: for what is inside, adoptedStyleSheets */ web_sheet_t *own; /* for web_scopes_make() */ uint8_t top; /* WEB_TOP_*, its place is in page->tops */
    void *custom; uint8_t started,parsed,loaded,listens,opened; uint32_t order; /* started: a script that has run; listens: some listener on it */
    uint8_t picture,canvas_reset; /* canvas_reset: its size was set again, the context has to start anew */ char *picture_url; /* picture: the url has been chosen */
    web_image_t shown; /* a canvas, frame or video as the painter sees it */ struct web_video *video; uint8_t full,poster; /* full: it fills the screen */ /* of a video: its poster is still shown */
} web_extra_t;
web_extra_t *web_extra(web_node_t *);
css_media_t web_page_media(const web_page_t *); /* makes it; NULL only without memory */
/* Shadow trees: the root in an element, the element of a root, the slot a child of such an element stands in, the parent on the screen. */
const web_node_t *web_shadow_of(const web_node_t *),*web_host_of(const web_node_t *),*web_slot_of(const web_node_t *),*web_above(const web_node_t *);
web_node_t *web_shadow_attach(web_page_t *,web_node_t *); /* NULL: without memory */
enum { WEB_TOP_NO, WEB_TOP_POPOVER, WEB_TOP_MODAL, WEB_TOP_FULL }; void web_top_set(web_page_t *,web_node_t *,int); /* above everything else */
void web_fullscreen(web_page_t *,web_node_t *); int web_fullscreen_leave(web_page_t *); /* node NULL: no element any more; leave: as the user wants it, 1: there was one */
unsigned web_top_place(void *page,const web_node_t *); int web_top_covers(const web_page_t *,const web_node_t *); int web_top_invoke(web_page_t *,web_node_t *button); int web_top_dismiss(web_page_t *,web_node_t *pressed); /* NULL: Escape */
void web_shadow_templates(web_page_t *); void web_shadow_arrived(web_page_t *,web_node_t *root); /* what is in it, in page.c */
void web_scopes_hooks(web_page_t *,css_context_t *); void web_scopes_make(web_page_t *,css_styler_t *outer,void (*add)(css_styler_t *,web_sheet_t *)); void web_scopes_free(web_page_t *); int web_sheet_inside(const web_sheet_t *);
static inline web_extra_t *web_extra_of(const web_node_t *n){return n?(web_extra_t *)n->user:NULL;}

/* ---- loading ---- */
enum { WEB_FOR_PAGE, WEB_FOR_STYLE, WEB_FOR_SCRIPT, WEB_FOR_IMAGE, WEB_FOR_FONT, WEB_FOR_FETCH, WEB_FOR_MEDIA };
typedef struct web_fetch web_fetch_t;
typedef void (*web_fetch_fn)(void *ctx,web_fetch_t *,int event); /* WEB_LOAD_*; on the thread of the page; freed after DONE */
struct web_fetch { web_fetch_t *next,**back; web_page_t *page; web_load_t *load; web_fetch_fn fn; void *ctx; int kind,status; const char *body; size_t size; const char *url,*headers; char error[160]; char *own; };
web_fetch_t *web_page_fetch(web_page_t *,const web_load_request_t *,int kind,web_fetch_fn,void *ctx); /* only url, method, headers, body and the flags have to be set. The callback never comes before this returns. */
char *web_page_origin(const web_page_t *); int web_page_same_origin(const web_page_t *,const char *url);
/* The same as CORS wants it: with the origin, cookies only where they may go (credentials: -1 never, 0 own origin, 1 always). After HEAD web_page_cors() says if the answer may be read. */
web_fetch_t *web_page_fetch_cors(web_page_t *,const web_load_request_t *,int kind,web_fetch_fn,void *ctx,int credentials); int web_page_cors(web_page_t *,const web_fetch_t *,int credentials);
web_fetch_t *web_page_fetch_of(web_page_t *,const web_node_t *,const char *url,int kind,web_fetch_fn,void *ctx); int web_page_cors_of(web_page_t *,const web_node_t *,const web_fetch_t *); /* as the crossorigin attribute of the element (or NULL) wants it */
void web_fetch_cancel(web_fetch_t *); /* no callback comes any more */
char *web_fetch_header(const web_fetch_t *,const char *name);
int web_page_may(web_page_t *,int kind,const char *url,const web_node_t *n); /* the policy of the page; n: the element that asks, may be NULL */
char *web_decode_text(const char *,size_t,const char *type,const char *other,size_t *out); /* to UTF-8: BOM, charset of the Content-Type, <meta>, `other` */
char *web_data_url(const char *url,size_t *n,char **type); /* what is in it; NULL: not valid */
uint8_t *web_decode_base64(const char *,size_t,size_t *out);

struct web_sheet {
    struct web_sheet *next; web_node_t *node; css_sheet_t *sheet; char *url,*base,*text; size_t length; css_cond_t *cond; char *layer;
    struct web_sheet *imports,*owner,*along; /* along: the next one of the same shadow tree */ web_fetch_t *fetch; uint8_t disabled,blocking,failed,adopted,stale; uint32_t order,serial,page; /* adopted: made by a script; stale: the text has to be parsed again */
};
typedef struct web_picture {
    struct web_picture *next; char *url; web_svg_t *svg; web_image_t *image; web_image_t *drawn; int drawn_w,drawn_h; /* drawn: an SVG at the size it was last needed */
    web_fetch_t *fetch; web_node_t **waiting; size_t waiting_count,waiting_capacity; uint8_t state,readable; /* state: 0 asked, 1 there, 2 failed; readable: a canvas with it may be read */
    struct web_moves *moves; /* frames of an animated picture */
} web_picture_t;
/* moves.c: pictures with several frames */
struct web_moves *web_moves_start(const uint8_t *,size_t,web_image_t *,int *drawn); void web_moves_free(struct web_moves *); void web_moves_seen(struct web_moves *,const web_node_t *); double web_moves_next(const web_page_t *); void web_moves_tick(web_page_t *,double now); int web_moves_area(web_page_t *,web_rect_t *,int any);
void web_page_print(web_page_t *); void web_page_print_later(web_page_t *); /* print.c: asks the program to keep a PDF, when the page is loaded; later: it is now */
web_picture_t *web_page_picture(web_page_t *,const char *url,web_node_t *waits); /* starts a load when it is new */
void web_pictures_ready(void *page); void web_img_start(web_page_t *,web_node_t *); void web_img_near(web_page_t *,web_node_t *); /* an image with loading=lazy comes into view */
#define web_page_talks(p) ((p)->script&&!(p)->muted) /* scripts of its own run */
#define web_page_quirks(p) (lxb_dom_interface_document((p)->document)->compat_mode==LXB_DOM_DOCUMENT_CMODE_QUIRKS) /* no doctype, or a very old one */
void web_page_declare_fonts(web_page_t *); void web_page_want_fonts(web_page_t *); const css_font_face_t *web_page_face(web_page_t *,int face); /* the rule of a font */ void web_page_faces_free(web_page_t *); void web_page_loads_free(web_page_t *);
const char *web_img_url(web_page_t *,web_node_t *); /* from src, srcset, sizes and <picture>; kept */

/* ---- the page ---- */
enum { WEB_DIRTY_PAINT=1, WEB_DIRTY_TREE=2, WEB_DIRTY_SHEETS=4, WEB_DIRTY_MEDIA=8, WEB_DIRTY_SCOPES=16, WEB_DIRTY_VIDEO=32, WEB_DIRTY_PART=64, WEB_DIRTY_BOXES=128, WEB_DIRTY_MARKS=256, WEB_DIRTY_CONTROLS=512 }; /* tree: all styles and boxes; boxes: with the styles from before; marks: some styles (web_page_mark(), hover, focus); controls: what fields hold; paint: all that can be seen; scopes: sheets of shadow trees; video: only the next picture of one; part: of the picture, see web_page_part() */
#define WEB_DIRTY_PICTURE ((unsigned)(WEB_DIRTY_PAINT|WEB_DIRTY_VIDEO|WEB_DIRTY_PART))
typedef struct { const web_node_t *node; uint32_t at; } web_point_t; /* a text node and a byte of it, or an element and a child */
struct web_page {
    web_view_t *view; web_engine_t *engine; web_page_t *up,*frames,*next_frame; web_node_t *frame_node; /* of an iframe */
    char *url,*base,*referrer,*type,*charset; int status; uint8_t local,closing,loaded,interactive,painted,muted,told,scripts,activated,printing;
    lxb_html_document_t *document; lxb_html_parser_t *fragments; struct web_parser *parser; web_csp_t csp;
    web_fetch_t *fetches; web_sheet_t *sheets; int waiting_sheets,waiting_other; /* others: what holds back the load event */
    web_picture_t *pictures; struct web_trash { struct web_trash *next; css_sheet_t *sheet; } *trash;
    web_fonts_t *fonts; struct web_face { uint32_t hash; void *tag; int face,loaded; } *faces; size_t face_count,face_capacity; int fonts_loading; css_styler_t *styler; css_reuse_t *reuse; web_tree_t *tree; web_scene_t *scene; web_host_t host; web_painter_t painter; unsigned font_generation;
    float width,height,scale; float scroll_x,scroll_y,extent_w,extent_h; unsigned dirty; web_clip_t part; uint32_t ticks; /* ticks: how often the layout was made */
    web_node_t *hover,*active,*focus,*target,*fullscreen; uint8_t focus_visible,window_focus,hover_rules; struct web_input *input;
    web_point_t anchor,caret; /* the selection */
    web_surface_t work; web_script_t *script; unsigned script_errors,failed_loads; uint64_t started; char *title; double next_picture,blink; struct web_anim *animations;
    /* of page.c */
    web_node_t **roots,**tops,**templates; size_t root_count,root_capacity,top_count,top_capacity,template_count,template_capacity; struct web_scope *scopes; /* shadow roots, the top layer from below, declarative shadow roots not yet read to the end */
    struct web_worker_scope *worker; web_page_t *next_alive; uint32_t serial; /* a number for scripts of other frames */ web_extra_t **extras; size_t extra_count,extra_capacity; lxb_dom_interface_create_f create; web_node_t **fresh,*autofocus; size_t fresh_count,fresh_capacity;
    uint32_t version; struct web_known { uint32_t hash,version; web_node_t *node; } known[256]; uint8_t collecting,updating,restarted,checking,opaque,late; /* collecting: the parser makes nodes right now; restarted: styles are made for the second time in one update */ int buttons; /* of the mouse, as in MouseEvent */ char *refresh; double refresh_at;
};
web_page_t *web_page_create(web_view_t *,web_page_t *up,web_node_t *frame,const char *url,const char *referrer);
void web_page_free(web_page_t *);
web_page_t *web_page_by_serial(uint32_t); /* of this thread */
int web_page_alive(const web_page_t *); /* for tasks that come later; only on its thread */
void web_page_open(web_page_t *,const char *html,size_t,const char *type,const char *headers,int status); /* the document has come */
void web_page_size(web_page_t *,float width,float height,float scale);
void web_page_dirty(web_page_t *,unsigned); /* something has to be made again before the next picture */
/* The DOM changed: update.c marks what that means for the styles. */
void web_page_text_changed(web_page_t *,web_node_t *);
void web_page_attribute_changed(web_page_t *,web_node_t *,const char *name,const char *before,const char *now);
void web_page_children_changed(web_page_t *,web_node_t *parent,web_node_t *,int leaves); /* after it came, before it leaves */
void web_page_parsed(web_page_t *,web_node_t *const *fresh,size_t count);
void web_page_mark(web_page_t *,const web_node_t *); /* its style has to be made again */
void web_page_limit(web_page_t *); /* how far it can be scrolled */
int web_page_update(web_page_t *); /* style and layout as the document is now; 1: they were made again */
int web_page_draw(web_page_t *,web_surface_t *,web_clip_t *drawn); /* 1: drawn, and where; drawn may be NULL */
void web_page_part(web_page_t *,const web_clip_t *); /* these pixels have to be drawn again */
void web_page_check_load(web_page_t *); /* the load event when everything is there */
web_look_t web_page_look(web_page_t *);
void web_page_scroll(web_page_t *,float x,float y); /* of the window; limited to what there is */
int web_page_scroll_box(web_page_t *,const web_box_t *,float x,float y); /* of an element, the same; 1: it moved */
/* snap.c: where scrolling of an element or of the window (its root) really ends */
void web_snap(web_page_t *,const web_node_t *,float *x,float *y,int step); /* step: by wheel or key, always gets to the next place */
int web_snap_stays(web_page_t *,const web_node_t *,int axis); /* overscroll-behavior: what is around doesn't scroll with it */
void web_snap_edges(web_page_t *,const web_node_t *,int padding,float w,float h,float edge[4]); /* scroll-margin or scroll-padding */
void web_page_reveal(web_page_t *,const web_node_t *,int block); /* scrollIntoView: 0 nearest, 1 start, 2 center, 3 end */
int web_page_fragment(web_page_t *,const char *hash); /* goes to #id; 0: not there */
int web_page_svg(web_page_t *,const web_node_t *,web_matrix_t *,float box[4]); /* of a node in a drawing: its own area and the matrix to the window; 0: it is no such node */
int web_page_rect(web_page_t *,const web_node_t *,web_rect_t *); /* in the window, CSS pixels; update first */
void web_page_log(web_page_t *,const char *level,const char *format,...) __attribute__((format(printf,3,4)));
void web_page_navigate(web_page_t *,const char *url,const char *target,int replace,const web_load_request_t *post); /* a link, a form or location= */
web_node_t *web_page_body(web_page_t *); web_node_t *web_page_root(web_page_t *);
web_node_t *web_by_id(web_page_t *,const char *,size_t);
static inline int web_is(const web_node_t *n,lxb_tag_id_t tag){return n&&n->type==LXB_DOM_NODE_TYPE_ELEMENT&&n->local_name==tag&&(n->ns==LXB_NS_HTML||tag==LXB_TAG_SVG);}
int web_connected(const web_page_t *,const web_node_t *); /* it is in the document, also by shadow roots */
web_node_t *web_next(const web_node_t *,const web_node_t *root); /* in order of the document; NULL after the last one inside root */
web_node_t *web_next_out(const web_node_t *,const web_node_t *root); /* the same past what is inside */
char *web_attr(const web_node_t *,const char *name); /* malloc; NULL: absent */
int web_attr_is(const web_node_t *,const char *name,const char *value); /* ASCII case is ignored */
static inline int web_has(const web_node_t *n,const char *name){size_t k;return css_attr(n,name,&k)!=NULL;}
void web_attr_set(web_page_t *,web_node_t *,const char *name,const char *value,size_t); /* value NULL: removes it */
char *web_text(const web_node_t *,size_t *n); /* textContent; malloc */
void web_insert(web_page_t *,web_node_t *parent,web_node_t *n,web_node_t *before); /* does what comes with it: scripts run, sheets and pictures load */
void web_remove(web_page_t *,web_node_t *);
web_node_t *web_fragment(web_page_t *,web_node_t *context,const char *html,size_t); /* a node with the parsed children */
void web_node_arrived(web_page_t *,web_node_t *); void web_node_left(web_page_t *,web_node_t *,web_node_t *parent); /* the subtree came into or left the document */
void web_element_changed(web_page_t *,web_node_t *,const char *attribute); /* what an attribute starts */
void web_page_title(web_page_t *);
void web_frame_load(web_page_t *,web_node_t *,const char *url,const char *srcdoc); void web_frame_drop(web_page_t *,web_node_t *); void web_page_free_later(void *);
void web_sheet_reload_text(web_page_t *,web_node_t *); void web_sheet_reload(web_page_t *,web_node_t *); /* <style> and <link> as they are now */
void web_sheet_write(web_page_t *,web_sheet_t *,char *text,size_t); /* by a script: takes the text, parsed before the next style */ void web_sheets_fresh(web_page_t *); void web_sheet_free(web_page_t *,web_sheet_t *);
void web_sheets_adopt_in(web_page_t *,web_node_t *root,web_sheet_t *const *,size_t); /* of a shadow root */
void web_sheet_drop(web_page_t *,css_sheet_t *); /* freed when nothing shows its styles any more */
void web_sheets_adopt(web_page_t *,web_sheet_t *const *,size_t); /* document.adoptedStyleSheets: borrowed, in this order behind the others */

/* ---- parse.c ---- */
int web_parser_start(web_page_t *,char *html,size_t); /* takes the text */
void web_parser_go(web_page_t *); /* until the end or something to wait for */
void web_parser_write(web_page_t *,const char *,size_t); /* document.write() */
void web_parser_free(web_page_t *); void web_parser_restart(web_page_t *,char *text);
int web_script_prepare(web_page_t *,web_node_t *,int parsing); /* a <script> was put in; 1: the parser has to wait */
int web_page_eval_ready(web_page_t *); /* no style sheet holds scripts back */
void web_parser_took(web_page_t *); /* after a piece of text */ int web_parser_stopped(const web_page_t *); void web_frames_tell(web_page_t *);
int web_parser_waits(web_page_t *); /* the load event has to wait */
void web_page_take(web_page_t *); /* new nodes of the parser: what they start */ void web_page_reopen(web_page_t *); /* document.open() */

/* ---- input.c ---- */
typedef struct { int type,button,x,y,down,repeat; unsigned mods; float dx,dy; char key[24],code[24],text[16]; } web_input_event_t;
struct web_input *web_input_create(void); void web_input_free(struct web_input *);
void web_input_mouse(web_page_t *,const web_input_event_t *);
void web_input_wheel(web_page_t *,const web_input_event_t *);
void web_input_key(web_page_t *,const web_input_event_t *);
void web_input_text(web_page_t *,const char *);
void web_input_window_focus(web_page_t *,int);
void web_input_do(web_page_t *,int command);
void web_input_layout(web_page_t *); /* the boxes moved under the mouse */
void web_input_selection(web_page_t *,web_look_t *); void web_input_bars(web_page_t *,web_surface_t *,const web_clip_t *); /* draws the scroll bars */
void web_page_focus(web_page_t *,web_node_t *,int by_key); /* NULL: nothing */
int web_focusable(web_page_t *,const web_node_t *,int by_tab);
void web_click(web_page_t *,web_node_t *,int trusted); /* click(): the event and what follows it */
typedef struct { web_rect_t *v; size_t count,capacity; } web_range_rects_t;
void web_page_text_rects(web_page_t *,const web_node_t *text,uint32_t from,uint32_t to,web_range_rects_t *); /* in the window; update first; free v */
char *web_selected_text(web_page_t *); char *web_visible_text(web_page_t *,const web_node_t *); /* innerText */
void web_input_again(web_page_t *); /* the mouse over what has moved under it */
/* dates.c: fields for dates and times (web_date_kind()); their values are milliseconds since 1970, months for a month */
double web_date_read(int kind,const char *); /* NAN: not valid */ char *web_date_write(int kind,double); double web_date_unit(int kind); /* of `step` */
char *web_date_shown(web_page_t *,web_node_t *); int web_date_key(web_page_t *,web_node_t *,const web_input_event_t *); void web_date_focus(web_page_t *,web_node_t *,int back);
void web_date_mouse(web_page_t *,web_node_t *,const web_box_t *,float x); void web_date_pick(web_page_t *,web_node_t *); void web_field_window(web_page_t *,const web_node_t *,web_request_t *); /* where it is in the picture */
enum {WEB_FIND_BACK=1,WEB_FIND_ONCE=2,WEB_FIND_EXACT=4}; /* ONCE: not again from the start */
int web_page_find(web_page_t *,const char *,int how);
void web_page_state(web_page_t *,web_state_t *);

/* ---- forms.c ---- */
int web_field_kind(const web_node_t *); /* CONTROL_* */
web_field_t *web_field(web_node_t *);
char *web_field_value(web_node_t *); /* malloc */
void web_field_set(web_page_t *,web_node_t *,const char *);
int web_field_checked(const web_node_t *); void web_field_check(web_page_t *,web_node_t *,int on);
int web_field_disabled(const web_node_t *);
void web_field_control(void *page,const web_node_t *,int kind,web_control_t *); /* web_painter_t.control */
char *web_field_shown(void *page,const web_node_t *); /* web_host_t.control_text */
int web_field_state(void *page,const web_node_t *,int what); /* css_state_t.control */
void web_field_edit(web_page_t *,web_node_t *,uint32_t from,uint32_t to,const char *text,const char *type); /* by the user, with its events */
int web_field_key(web_page_t *,web_node_t *,const web_input_event_t *); /* 1: used */
void web_field_mouse(web_page_t *,web_node_t *,const web_box_t *,float x,float y,int extend,int clicks);
void web_field_reveal(web_page_t *,web_node_t *); int web_field_scroll(web_page_t *,web_node_t *,float dy);
int web_edit_key(web_page_t *,web_node_t *,const web_input_event_t *); void web_edit_text(web_page_t *,web_node_t *,const char *); /* contenteditable */
void web_field_undo(web_page_t *,web_node_t *,int redo); void web_field_command(web_page_t *,web_node_t *,int what,const char *text); /* 0 selects all, 1 puts in text, 2 and 3 delete back and forward, 4 undo, 5 redo */
int web_field_editable(const web_node_t *);
web_node_t *web_form_of(web_page_t *,const web_node_t *);
void web_form_submit(web_page_t *,web_node_t *form,web_node_t *button,int checked); /* checked: with the events and the rules */
void web_form_reset(web_page_t *,web_node_t *);
const char *web_field_problem(web_page_t *,web_node_t *,char *out,size_t n); /* NULL: valid; else the name of the flag in ValidityState and a message in out */
void web_select_choose(web_page_t *,web_node_t *select,web_node_t *option,int add);
web_node_t *web_select_option(const web_node_t *select); web_node_t *web_option_next(const web_node_t *select,const web_node_t *option); /* option NULL: the first */
int web_option_on(const web_node_t *);
void web_control_activate(web_page_t *,web_node_t *); /* what a click on it does */
/* The data of a form. files: 1 as multipart. */
typedef struct { char *name,*value,*file,*type; const void *data; size_t size; } web_entry_t; /* file: its name, value: the path; data: the content when it is no file on the disk */
web_entry_t *web_form_data(web_page_t *,web_node_t *form,web_node_t *button,size_t *count); void web_entries_free(web_entry_t *,size_t);
char *web_form_encode(const web_entry_t *,size_t,const char *enctype,char **type,size_t *size);

/* ---- style/animate.c ---- */
void web_anims_free(web_page_t *);
int web_anims_keep(void *page,const web_node_t *,int pseudo); /* web_host_t.keep */
void web_anims_style(void *page,const web_node_t *,int pseudo,css_style_t *,const css_style_t *parent,const css_style_t *initial,const css_env_t *,web_arena_t *); /* css_context_t.animate */
void web_anims_begin(web_page_t *); void web_anims_end(web_page_t *); /* around making all styles */
void web_anims_tick(web_page_t *,double now); double web_anims_next(const web_page_t *); /* 0: every picture */ void web_anims_flush(web_page_t *);
void web_anims_tell(web_page_t *); /* animationend and the like */
void web_anims_override(web_page_t *,web_node_t *,int key,const char *declarations); /* over all other styles, in the order of the keys; NULL takes it away */
/* ---- video ---- */
/* media.c; url NULL: a MediaSource; cors: -1 no, 0 as crossorigin=anonymous, 1 use-credentials */
typedef struct web_video web_video_t;
const web_media_api_t *web_media_player(void); /* NULL: built without FFmpeg */
web_video_t *web_video_open(web_page_t *,web_node_t *,const char *url,int cors); void web_video_close(web_node_t *); web_media_t *web_video_player(web_video_t *,const web_media_api_t **);
int web_video_size(web_video_t *,float *w,float *h); web_surface_t *web_video_frame(web_video_t *,int w,int h); web_surface_t *web_video_whole(web_video_t *); int web_video_readable(const web_video_t *); /* frame: as the screen needs it; whole: as the file has it */
int web_video_loading(const web_video_t *); double web_video_loaded(web_video_t *); double web_videos_next(void); void web_videos_leave(web_page_t *); void web_videos_tick(double now); int web_videos_area(web_page_t *,web_rect_t *);

/* ---- view.c, for the page ---- */
web_engine_t *web_view_engine(web_view_t *);
void web_view_post(web_view_t *,void (*fn)(void *),void *ctx); /* from any thread */
void web_view_ask(web_view_t *,const web_request_t *,void (*answer)(void *ctx,int ok,const char *text),void *ctx); /* copies; answer NULL: none is needed */
char *web_view_ask_wait(web_view_t *,const web_request_t *,int *ok); /* stops the page until the answer */
void web_view_timer(web_view_t *,double at); /* web_clock() at which the page wants to run */
void web_view_changed(web_view_t *); /* the state has to be told again */
web_page_t *web_view_page(web_view_t *); void web_view_next(web_view_t *,web_page_t *); /* the page it goes to */ pthread_t web_view_thread(const web_view_t *);
int web_view_visible(const web_view_t *); int web_view_stopping(web_view_t *); /* the script that runs has to end: the person pressed stop or closed the tab */
const web_screen_t *web_view_screen_of(const web_view_t *);
void web_view_committed(web_view_t *,web_page_t *); /* the new document is there */
void web_view_go(web_view_t *,const char *url,const char *referrer,int replace,const web_load_request_t *post);
void web_view_keep(web_view_t *,const char *url,const char *name); /* gets a file to keep */
void web_view_step(web_view_t *,int delta); int web_view_length(const web_view_t *);
void web_view_entry(web_view_t *,const char *url,const char *state,int replace); /* pushState */ const char *web_view_entry_state(const web_view_t *);
void web_view_store_scroll(web_view_t *,float x,float y);

/* ---- script/ ---- */
#include "../script/script.h"
#endif
