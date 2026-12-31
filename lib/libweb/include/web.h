#ifndef MYOS_WEB_H
#define MYOS_WEB_H
#include <stddef.h>
#include <stdint.h>
#include <gd_rgba.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WEB_URL_MAX 4095
#define WEB_CSP_MAX 8192
#define WEB_BODY_MAX (8u * 1024u * 1024u)
#define WEB_RESOURCE_BODY_MAX (2u * 1024u * 1024u)
#define WEB_TEXT_MAX (512u * 1024u)
#define WEB_BLOCK_MAX 8192u
#define WEB_LINE_MAX 16384u
#define WEB_TRANSPARENT UINT32_MAX
#define WEB_RESOURCE_MAX 64u
#define WEB_FORM_MAX 128u
#define WEB_FORM_VALUE_MAX 4095u
#define WEB_IMAGE_PIXELS (2u*1024u*1024u)

typedef struct {
    char *body, *url, *mime,*redirect;
    size_t size;
    long status;
    int has_csp; /* 0 absent, 1 captured, 2 invalid/overflow */
    char csp[WEB_CSP_MAX+1];
    char error[256];
} web_response_t;

int web_init(void);
void web_shutdown(void);
/* HTTP(S) only. Relative references are resolved against base, if given.
 * Returns malloc-owned canonical URL, or NULL. Rejects embedded credentials. */
char *web_url(const char *base, const char *reference);
/* Blocking, bounded operation; call from a worker, not the GUI thread.
 * Cancel flag is accessed atomically by the caller and callee. */
int web_fetch(const char *url, const int *cancel, web_response_t *out);
void web_response_free(web_response_t *);
int web_same_origin(const char *a,const char *b);
/* Same-origin HTTP(S) request without redirects, with a short timeout. */
int web_fetch_resource(const char *base,const char *url,const int *cancel,web_response_t *out);

typedef struct web_session web_session_t;
typedef enum { WEB_RESOURCE_STYLE, WEB_RESOURCE_IMAGE, WEB_RESOURCE_SCRIPT, WEB_RESOURCE_FONT } web_resource_kind_t;
typedef struct { const char *url; web_resource_kind_t kind; } web_resource_request_t;
/* One session per tab; navigation and uncached resource operations require
 * exclusive ownership. Cached readers may overlap a single prefetch batch
 * as long as the session is not reset or destroyed. Cookie jar is in memory
 * and partitioned by exact origin; no cross-origin credentials. */
web_session_t *web_session_create(void);
void web_session_destroy(web_session_t *);
int web_session_fetch(web_session_t *,const char *url,const int *cancel,web_response_t *);
void web_session_begin_document(web_session_t *,const char *base,int passive_cross_origin);
/* Credential-free HTTPS subresources may cross origins when enabled.
 * Script/style element authorization, CSP and CORS constraints are enforced by callers. */
int web_resource_allowed(const char *base,const char *url,web_resource_kind_t,int passive_cross_origin);
void web_session_prefetch(web_session_t *,const web_resource_request_t *,size_t,const int *cancel);
int web_session_resource(web_session_t *,const char *base,const char *url,web_resource_kind_t,const int *cancel,web_response_t *);

enum { WEB_SPACE_NORMAL, WEB_SPACE_PRESERVE, WEB_SPACE_PRE_LINE, WEB_SPACE_NOWRAP, WEB_SPACE_PRE };
enum { WEB_DECOR_UNDERLINE=1, WEB_DECOR_OVERLINE=2, WEB_DECOR_STRIKE=4 };
enum { WEB_ALIGN_LEFT, WEB_ALIGN_CENTER, WEB_ALIGN_RIGHT };
enum { WEB_JUSTIFY_START, WEB_JUSTIFY_CENTER, WEB_JUSTIFY_END, WEB_JUSTIFY_BETWEEN, WEB_JUSTIFY_AROUND, WEB_JUSTIFY_EVENLY };
enum { WEB_CROSS_START, WEB_CROSS_CENTER, WEB_CROSS_END, WEB_CROSS_STRETCH };
enum { WEB_POSITION_STATIC, WEB_POSITION_RELATIVE, WEB_POSITION_ABSOLUTE, WEB_POSITION_FIXED, WEB_POSITION_STICKY };
enum { WEB_BOX_FLOW, WEB_BOX_FLEX_ROW, WEB_BOX_FLEX_COLUMN, WEB_BOX_GRID, WEB_BOX_TABLE, WEB_BOX_TABLE_ROW, WEB_BOX_TABLE_GROUP, WEB_BOX_TABLE_CAPTION };
typedef struct {
    int width,height,width_percent,height_percent,min_height_percent,max_height_percent,intrinsic_width,inline_box,margin[4],padding[4],border,border_box;
    int mode,columns,gap;
    int grow,shrink,shrink_set,justify,cross;
    int basis,basis_percent,basis_set;
    int position,offset[4]; unsigned offsets;
    int radius;
    int corners[4],border_sides[4];unsigned corner_mask,border_mask,border_color_mask;
    uint32_t border_colors[4];
    int overflow_x,overflow_y,text_ellipsis;
    int translate_x,translate_y,translate_percent;
    int transform_scale,origin_x,origin_y,origin_set;
    int opacity_set,opacity,affine_set;double affine[6];
    int z_index,z_set;
    int animation_ms,animation_delay,animation_repeat,animation_fill,animation_ease;
    int animation_defined,animation_from[2],animation_to[2];
    int transition_ms;
    int gradient,shadow,shadow_x,shadow_y,shadow_blur;
    uint32_t gradient_start,gradient_end,shadow_color;
    unsigned colspan,rowspan;
    int max_width,max_width_percent,has_max_width;
    int min_height,min_width,min_width_percent,max_height,has_max_height;
    int row_gap,column_gap,row_gap_set,column_gap_set;
    int order,self_align,reverse,wrap;
    int grid_rows,grid_col,grid_row,grid_span,grid_row_span;
    int grid_widths[12],grid_heights[12]; /* positive px, negative fr weights; zero auto */
    int aspect_w,aspect_h;
    int object_fit,object_x,object_y,object_position_set;
    int bg_size,bg_width,bg_height,bg_position_set,bg_x,bg_y,bg_repeat;
    unsigned auto_margin; /* bit 1: right, bit 3: left */
    uint32_t border_color;
} web_box_style_t;
enum { WEB_FORM_NONE, WEB_FORM_TEXT, WEB_FORM_SUBMIT, WEB_FORM_CHECKBOX, WEB_FORM_UNSUPPORTED, WEB_FORM_PASSWORD, WEB_FORM_BUTTON, WEB_FORM_RESET, WEB_FORM_RADIO, WEB_FORM_SELECT };
#define WEB_FORM_OPTIONS_MAX 32
typedef struct {
    unsigned id,kind;
    int disabled,readonly,checked;
    size_t capacity;
    const char *value,*label,*placeholder;
    unsigned option_count;
    int selected;
    const char *const *options;
} web_form_info_t;
typedef struct {
    char *text, *href, *anchor;
    uint32_t color;
    unsigned char color_alpha,background_alpha,color_alpha_set,background_alpha_set;
    int scale;
    char font_family[64],font_local[64];int font_weight,font_italic,font_px;
    unsigned font_resource;
    uint32_t background;
    int align; /* inherited CSS text-align */
    int whitespace,decoration;
    int line_height,hidden,pointer_none,transform,list_style;
    int letter_spacing,word_spacing,vertical_align,line_clamp;
    int text_indent,decoration_thickness;uint32_t decoration_color;int decoration_color_set;
    int break_before; /* 0 inline, 1 line, 2 paragraph */
    char *src;
    gd_rgba_t pixels;
    unsigned box_kind; /* 0 content, 1 opening box, 2 closing box, 3 anchor */
    size_t box_end;
    web_box_style_t box;
    unsigned control; /* 1-based document-owned form control ID */
    void *event_node; /* borrowed DOM node, valid for page lifetime */
} web_block_t;

typedef struct web_document web_document_t;
#define WEB_FONT_MAX 8u
#define WEB_FONT_BYTES_MAX (512u*1024u)
typedef struct {char *url,*data;size_t size;} web_font_resource_t;
typedef struct {
    char *title;
    gd_rgba_t image;
    web_block_t *blocks;
    size_t count, capacity, text_size;
    int truncated,viewport_height;
    uint32_t background;
    unsigned resources_failed,script_errors;
    web_font_resource_t fonts[WEB_FONT_MAX];unsigned font_count;
    web_document_t *document; /* owned; opaque live HTML document */
} web_page_t;

/* Lexbor HTML5 parser; builds a bounded reader document, not a full CSS layout.
 * Plain text is also supported. Unsupported content types are rejected. */
int web_parse(const web_response_t *, web_page_t *);
/* Optional loader for automatic same-origin CSS/images. Callback owns no
 * returned allocations; the engine frees the response. NULL is offline. */
typedef int (*web_resource_loader_t)(const char *base,const char *url,void *ctx,web_response_t *);
int web_parse_resources(const web_response_t *,web_resource_loader_t,void *,web_page_t *);
int web_parse_session(const web_response_t *,web_session_t *,const int *cancel,web_page_t *);
/* Experimental opt-in classic scripts, same-origin ES modules and bounded
 * event loop. No OS bindings; supported CSP directives are enforced.
 * All calls must be serialized; a page may move between threads after join. */
int web_parse_scripted(const web_response_t *,web_session_t *,const int *cancel,web_page_t *);
int web_parse_viewport(const web_response_t *,web_session_t *,const int *cancel,int scripted,int width,web_page_t *);
/* Render after critical resources, leaving remote image URLs for a later prefetch. */
/* Host-supplied CSS-pixel viewport and native display/window information.
 * Zero screen dimensions mean the embedding host has not supplied them. */
typedef struct {
    int inner_width,inner_height,outer_width,outer_height,screen_x,screen_y;
    int screen_width,screen_height,avail_width,avail_height,color_depth;
    double device_pixel_ratio;
} web_window_metrics_t;
int web_parse_window(const web_response_t *,web_session_t *,const int *cancel,int scripted,const web_window_metrics_t *,int progressive,web_page_t *);
void web_page_window_metrics(web_page_t *,const web_window_metrics_t *,int scroll,int zoom);
int web_parse_viewport_progressive(const web_response_t *,web_session_t *,const int *cancel,int scripted,int width,web_page_t *);
/* Rebuild from cached resources; never performs network I/O. */
int web_page_refresh_cached(web_page_t *,web_session_t *);
/* Rebuild using cached resources only, on the owning thread. */
int web_page_viewport(web_page_t *,web_session_t *,int width);
int web_page_viewport_size(web_page_t *,web_session_t *,int width,int height);
int web_page_eval(web_page_t *,const char *source,size_t length,web_session_t *,const int *cancel);
/* Poll on the owning thread, only after the document loader has joined.
 * Returns 1 when rendered content changed, 0 otherwise, -1 on failure. */
int web_page_tick(web_page_t *,web_session_t *);
int web_page_has_script(const web_page_t *);
/* Milliseconds to next runnable JS work, -1 when idle. */
int web_page_script_wait(const web_page_t *);
/* Borrowed last diagnostic, or NULL. */
const char *web_page_script_diagnostic(const web_page_t *);
/* Dispatch a click, returning 1 when the default action was prevented. */
int web_page_click(web_page_t *,size_t block);
/* SIZE_MAX denotes no element. Restyles only on a changed interaction state. */
int web_page_interaction(web_page_t *,web_session_t *,size_t hover,size_t active,size_t focus,int keyboard);
int web_session_cached(web_session_t *,const char *base,const char *url,web_resource_kind_t,web_response_t *);
void web_page_free(web_page_t *);
/* Form info strings are borrowed until next mutation or document destruction.
 * Values are independent of rendered blocks and persist across reflow. */
int web_form_info(const web_page_t *,unsigned id,web_form_info_t *);
int web_form_set(web_page_t *,unsigned id,const char *value,int checked);
int web_form_select(web_page_t *,unsigned id,int selected);
/* Returns 1 for a canceled click. Reset and ordinary buttons do not submit. */
int web_form_activate(web_page_t *,unsigned id);
/* Returns an owned HTTP(S) URL for an explicit same-origin GET submission.
 * No request is sent by this function. Error describes unsupported forms. */
char *web_form_submit(web_page_t *,unsigned id,char *error,size_t error_size);
/* Explicit UI submission. Body is never placed in navigation history or a URL.
 * The request owns a snapshot of the originating document policy. */
typedef struct {
    char *url,*body,*base;
    int csp_state;
    char csp[WEB_CSP_MAX+1];
} web_form_request_t;
web_form_request_t *web_form_prepare(web_page_t *,unsigned id,char *error,size_t error_size);
void web_form_request_free(web_form_request_t *);
int web_session_submit(web_session_t *,const web_form_request_t *,const int *cancel,web_response_t *);

typedef struct { size_t block, start, length; int x,y,w,h; int position,pin_top,pin_origin; size_t clip_parent,stack_parent; int ellipsis,visual_scale,vertical_align; } web_line_t;
typedef struct { int x,y,w,h,border; uint32_t background,border_color; int radius; int position,pin_top,pin_origin; int hidden;
    size_t clip_parent,block,stack_parent; int overflow_x,overflow_y,z_index,stack_context;
    int opacity_set,opacity,affine_set,origin_x,origin_y;double affine[6];unsigned char background_alpha,background_alpha_set;
    int corners[4],border_sides[4];uint32_t border_colors[4];
    size_t line_first,line_end,box_end;
    void *node;
    int translate[2],transition_ms;
    int scroll_x,scroll_y,scroll_max_x,scroll_max_y;
    int anim_ms,anim_delay,anim_repeat,anim_fill,anim_ease,anim_from[2],anim_to[2],anim_current[2];
    uint64_t anim_start;int anim_started,anim_done;
    int gradient,shadow,shadow_x,shadow_y,shadow_blur;
    uint32_t gradient_start,gradient_end,shadow_color;
} web_box_rect_t;
typedef struct { size_t index; int is_box; } web_paint_item_t;
typedef int (*web_style_measure_t)(const char *,const web_block_t *,int zoom,void *);
typedef struct { web_line_t *lines; size_t count, capacity; int truncated, height, viewport_width,containing_height; web_box_rect_t *boxes; size_t box_count,box_capacity; web_style_measure_t style_measure; web_paint_item_t *paint; size_t paint_count; int animated; } web_layout_t;
typedef int (*web_measure_t)(const char *text, int scale, void *context);
int web_layout(const web_page_t *, int width, web_measure_t, void *, web_layout_t *);
int web_layout_zoom(const web_page_t *,int width,int zoom,web_measure_t,void *,web_layout_t *);
int web_layout_styled(const web_page_t *,int width,int zoom,web_measure_t,web_style_measure_t,void *,web_layout_t *);
void web_layout_free(web_layout_t *);
/* Poll JS with a borrowed, current painted layout and viewport scroll. */
int web_page_tick_layout(web_page_t *,web_session_t *,const web_layout_t *,int scroll,int zoom);
/* In-place paint geometry animation. No HTML parse or layout is performed. */
int web_layout_animate(web_layout_t *,uint64_t now_ms);
void web_layout_local_point(const web_layout_t *,size_t parent,int scroll,int *x,int *y);
int web_layout_scroll_box(web_layout_t *,size_t index,int delta,int horizontal);
/* Apply queued script scroll requests on the owning GUI thread. */
int web_page_apply_scroll(web_page_t *,web_layout_t *,int *page_scroll,int zoom,int viewport_height);
int web_layout_scroll_at(web_layout_t *,int x,int y,int page_scroll,int delta,int horizontal);
void web_layout_transitions(web_layout_t *next,const web_layout_t *previous);
/* Convert document Y to viewport Y consistently for paint and hit testing. */
int web_viewport_y(int y,int position,int pin_top,int pin_origin,int scroll);
/* Intersect viewport coordinates with the chain of overflow clipping boxes. */
void web_layout_clip(const web_layout_t *,size_t parent,int scroll,int rect[4]);
/* Resolve a URL fragment to a document Y coordinate; -1 if missing. */
int web_layout_anchor(const web_page_t *,const web_layout_t *,const char *fragment);

#ifdef __cplusplus
}
#endif
#endif
