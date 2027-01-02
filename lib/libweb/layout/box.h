#ifndef WEB_BOX_H
#define WEB_BOX_H
/* The box tree and its layout. All lengths are CSS pixels (float); zoom is
 * applied when painting. web_tree_build() makes boxes from the DOM and the
 * styler, web_tree_layout() gives them places; both can run on any thread. */
#include "../style/css.h"

/* What layout needs from the outside. Widths do not include letter spacing. */
typedef struct {
    void *ctx;
    float (*width)(void *,const css_style_t *,const char *,size_t);
    void (*letters)(void *,const css_style_t *,float *average,float *widest);
    void (*metrics)(void *,const css_style_t *,float *ascent,float *descent,float *line,float *x_height);
    /* Natural size of an image, canvas or video; 0 when it is not known (yet). */
    int (*natural)(void *,const lxb_dom_node_t *,const char *url,float *w,float *h);
    const struct web_svg *(*drawing)(void *,const char *url); /* another SVG file with parts for <use>; NULL: not there (yet) */
    /* The text a form control shows (malloc), NULL: what its attributes say. */
    char *(*control_text)(void *,const lxb_dom_node_t *); /* of a date: \1 around its parts */
    /* The place of an element in the top layer, from 1; 0: it isn't there. */
    unsigned (*top)(void *,const lxb_dom_node_t *);
    /* A style from before is used for another layout; 0: it has to be made again. */
    int (*keep)(void *,const lxb_dom_node_t *,int pseudo);
} web_host_t;

typedef struct web_box web_box_t;
enum { BOX_FLOW, BOX_INLINE, BOX_TEXT, BOX_REPLACED, BOX_BREAK, BOX_FLEX, BOX_GRID, BOX_TABLE, BOX_GROUP, BOX_ROW, BOX_CELL, BOX_CAPTION, BOX_COLUMN, BOX_COLUMN_GROUP };
enum { CONTROL_NONE, CONTROL_TEXT, CONTROL_TEXTAREA, CONTROL_BUTTON, CONTROL_SELECT, CONTROL_LIST, CONTROL_CHECKBOX, CONTROL_RADIO, CONTROL_RANGE, CONTROL_COLOR, CONTROL_FILE, CONTROL_DATE, CONTROL_PROGRESS, CONTROL_METER };
enum { WEB_DATE_NONE, WEB_DATE_DATE, WEB_DATE_MONTH, WEB_DATE_WEEK, WEB_DATE_TIME, WEB_DATE_LOCAL }; /* fields for dates and times */
int web_date_kind(const lxb_dom_node_t *);
static inline float web_date_button(const lxb_dom_node_t *n,const css_style_t *s){return s->font_size+(web_date_kind(n)==WEB_DATE_TIME?15.7f:20.7f);} /* the room right of its text */
/* A piece of a line. TEXT: box->text[start,start+length]; BOX: a slice of an inline box; ATOM: a box of its own. */
enum { FRAG_TEXT, FRAG_BOX, FRAG_ATOM };
typedef struct {
    web_box_t *box; float x,y,w,h; /* relative to the border box of the container */
    float baseline,space; /* baseline from y; space: extra width of each space of justified text */
    uint32_t start,length; uint8_t type,first,last,ellipsis,reversed; /* ellipsis: 1 ends with one, 2 hidden behind it, 3 a hyphen at a soft one */ uint16_t depth;
} web_frag_t;
typedef struct { float y,h,baseline; uint32_t frag,count; uint8_t hidden; } web_line_box_t;
typedef struct web_columns { struct web_columns *next; float x,y,w,h,gap; int count; } web_columns_t; /* a row of columns, for the lines between them */
typedef struct { float avail_w,avail_h,force_w,force_h; uint8_t shrink,measure; } web_space_t; /* avail_h, force_*: <0 is unknown or not given; measure: only the size is wanted */
struct web_box {
    web_box_t *parent,*first,*last,*next,*prev,*same; /* same: the next box of the node */
    web_box_t *holder; /* of a block inside an inline box: that inline box; of the inline box: the block around */
    const css_style_t *style; const lxb_dom_node_t *node; css_style_t *anonymous_style;
    uint8_t inner,pseudo,control;
    uint8_t is_inline:1,anonymous:1,bfc:1,lines_only:1,out:1,floats:1,no_start:1,no_end:1,list_item:1,empty_known:1,empty:1,stretched:1,collapsed_borders:1,hidden:1,is_root:1,ellipsed:1,anonymous_kinds:1; /* kinds: anonymous_style is only the last one */
    /* text */
    const char *text; uint32_t length; uint8_t space_before;
    const char *marker; /* of a list item; drawn outside when list_position says so */
    const css_style_t *extra_style; /* ::marker, or ::placeholder of a text field */
    float x,y,w,h; /* the border box, relative to that of the parent box */
    float margin[4],border[4],padding[4];
    float scroll_w,scroll_h; /* extent of the content from the padding box, at least its size */
    float baseline,last_baseline; /* from the top of the border box, <0: none */
    float grid_y,grid_h; /* of a table without its captions */
    float static_x,static_y; /* where an absolute box would be in the flow */
    web_line_box_t *lines; web_frag_t *frags; uint32_t line_count,frag_count;
    float nat_w,nat_h,ratio; uint8_t has_natural;
    float min_w,max_w; uint8_t intrinsic_known,registered;
    /* margins after collapsing, for the parent flow */
    web_columns_t *columns; float strut_pos,strut_neg,strut_base,end_pos,end_neg; uint8_t through,strut_known;
    struct { web_space_t space; float w,h,baseline; } cache[4]; uint8_t cached,current; web_space_t placed;
    struct web_segments *segments; /* the text of its lines, measured */
    /* tables */
    uint16_t colspan,rowspan,col,row;
    float *track_x,*track_y; uint16_t track_cols,track_rows; /* sizes for getComputedStyle() and subgrid */
    struct web_svg *svg; /* the drawing of an inline <svg> */
    struct web_svg_filter *svg_filter; /* filter: url(#id) */ struct web_svg_clip *svg_clip;
    /* filled by paint/: the place in the document, what is drawn in it (x0 y0 x1 y1), its place in the order of drawing */
    float ax,ay,ink[4]; struct web_layer *layer; struct web_space_node *space,*inside; uint32_t order; uint8_t layered; unsigned top; /* its place in the top layer */
};
typedef struct {
    web_arena_t arena; web_box_t *root; web_map_t boxes; /* node -> first box */
    const lxb_dom_node_t *(*above)(const lxb_dom_node_t *); /* css_state_t.above; the styler may be gone before the tree */
    const web_host_t *host; css_styler_t *styler; css_reuse_t *reuse; /* NULL: the styles belong to this tree */ float width,height; /* of the viewport */ uint8_t old; /* the page has: 2 no doctype, 1 an old one; images in table cells have no gap below then */
    struct web_width_cache *widths; web_box_t **absolute; size_t absolute_count,absolute_capacity;
    int failed;
} web_tree_t;

struct web_svg *web_tree_drawing(web_tree_t *,const lxb_dom_node_t *,const css_style_t *); /* of an <svg>; css_styler_enter() was called for it */
web_tree_t *web_tree_build(css_styler_t *,css_reuse_t *,const lxb_dom_node_t *root,const web_host_t *,float width,float height);
void web_tree_layout(web_tree_t *);
void web_tree_free(web_tree_t *);
web_box_t *web_tree_box(const web_tree_t *,const lxb_dom_node_t *);
/* Border box relative to the document, before transforms and scrolling. */
void web_box_origin(const web_box_t *,float *x,float *y);
typedef struct {float x,y,w,h;} web_rect_t;
int web_tree_rects(const web_tree_t *,const lxb_dom_node_t *,web_rect_t *,int max); /* one for each piece; returns how many there are */
int web_tree_rect(const web_tree_t *,const lxb_dom_node_t *,web_rect_t *); /* around all of them; 0: the node has no box */
int web_box_of_window(const web_box_t *); /* overflow of html, or of body when html has none, is for the window: the box itself neither cuts nor scrolls */
int web_tree_container(void *tree,const lxb_dom_node_t *,const char *name,int axis,float *w,float *h); /* css_context_t.container */

/* ---- between the files of layout/ ---- */
#define EDGE_T 0
#define EDGE_R 1
#define EDGE_B 2
#define EDGE_L 3
typedef struct web_floats web_floats_t;
static inline float max_f(float a,float b){return a>b?a:b;}
static inline float min_f(float a,float b){return a<b?a:b;}
static inline float web_grid(float v){return (float)(int)(v*64)/64;} /* browsers count in 1/64 px: text lands on the same pixels */
static inline int is_float(const web_box_t *b){return b->style->float_&&b->inner!=BOX_TEXT;} /* text has the style of its parent */
static inline float box_hpad(const web_box_t *b){return b->padding[1]+b->padding[3]+b->border[1]+b->border[3];}
static inline float box_vpad(const web_box_t *b){return b->padding[0]+b->padding[2]+b->border[0]+b->border[2];}
static inline float content_x(const web_box_t *b){return b->padding[3]+b->border[3];}
static inline float content_y(const web_box_t *b){return b->padding[0]+b->border[0];}
int web_tree_restyled(web_box_t *); /* what is only painted changed in the style of a box: the anonymous ones in it follow; 0: the tree has to be made again */
css_style_t *web_anonymous_style(web_tree_t *,web_box_t *parent,int display);
web_box_t *web_box_new(web_tree_t *,int inner,const css_style_t *,const lxb_dom_node_t *);
void web_box_append(web_box_t *parent,web_box_t *);
void web_box_remove(web_box_t *);
void web_edges(web_box_t *,float base); /* margins, borders and padding from the style */
/* Lays the box out. Sets w, h, baselines and the places of everything inside, not x and y. */
void web_layout_box(web_tree_t *,web_box_t *,web_space_t);
/* Returns the height of the lines; fx, fy: the content box within the float context. */
void web_relative(web_box_t *,float w,float h); /* moves a box of position:relative */
float web_layout_lines(web_tree_t *,web_box_t *,float content_w,float content_h,web_floats_t *,float fx,float fy);
void web_layout_flex(web_tree_t *,web_box_t *,float content_w,float content_h,web_space_t);
void web_layout_grid(web_tree_t *,web_box_t *,float content_w,float content_h,web_space_t);
void web_layout_table(web_tree_t *,web_box_t *,web_space_t);
/* Border-box widths a box has at least and at most (min-content, max-content), with min-width and max-width. */
void web_intrinsic(web_tree_t *,web_box_t *,float *min,float *max);
void web_intrinsic_lines(web_tree_t *,web_box_t *,float *min,float *max);
void web_intrinsic_flex(web_tree_t *,web_box_t *,float *min,float *max);
void web_intrinsic_grid(web_tree_t *,web_box_t *,float *min,float *max);
void web_intrinsic_table(web_tree_t *,web_box_t *,float *min,float *max);
/* A width or height property as a border box size; <0 when it is auto. base <0: percentages are unknown. */
float web_size(web_tree_t *,web_box_t *,const css_len_t *,float base,int vertical);
float web_clamp_w(web_tree_t *,web_box_t *,float w,float base);
float web_clamp_h(web_tree_t *,web_box_t *,float h,float base);
void web_replaced_size(web_tree_t *,web_box_t *,web_space_t,float *w,float *h);
void web_out_of_flow(web_tree_t *,web_box_t *,float x,float y); /* remembers the static place, in the parent's border box */
void web_place_absolute(web_tree_t *);
float web_text_width(web_tree_t *,const css_style_t *,const char *,size_t);
void web_move_into(web_box_t *,float x,float y);
float web_shrink_width(web_tree_t *,web_box_t *,float avail); /* fit-content, border box */

/* floats of one block formatting context; its origin is the content box of the root */
web_floats_t *web_floats_new(web_tree_t *);
void web_floats_room(const web_floats_t *,float y,float h,float *left,float *right); /* narrows [left,right] */
void web_floats_lines(const web_floats_t *,float y,float h,float *left,float *right); /* the same for a line of text, which follows shape-outside */
void web_floats_shape(web_tree_t *,web_floats_t *,const web_box_t *); /* of the float that was placed last */
float web_floats_next_line(const web_floats_t *,float y); /* like web_floats_next() */
float web_floats_place(web_floats_t *,int side,float y,float w,float h,float left,float right,float *x);
float web_floats_clear(const web_floats_t *,int clear,float y);
float web_floats_next(const web_floats_t *,float y); /* the nearest lower end of a float, or y */
float web_floats_bottom(const web_floats_t *);
int web_floats_any(const web_floats_t *);
#endif
