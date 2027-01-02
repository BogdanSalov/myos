#ifndef WEB_PAINT_H
#define WEB_PAINT_H
/* Drawing a page that has been laid out. web_scene_create() sorts the boxes
 * into layers (the stacking contexts of CSS) once per layout; drawing, hit
 * tests and scrolling then only walk them. */
#include "../layout/box.h"
#include "../text/font.h"
#include "raster.h"

typedef struct { char *text; uint8_t placeholder,checked,mixed,disabled,focused,hide_text; float value; uint32_t color;
    uint32_t from,to; float scroll_x,scroll_y; uint8_t caret,selected; } web_control_t; /* text: malloc; value: 0..1 of a range, progress or meter, <0: unknown; from, to: selected bytes of the text, the caret is at `to` */
typedef struct {
    void *ctx; web_fonts_t *fonts;
    /* The picture of an element (url NULL) or of a url in its style; w, h: pixels it will take, for drawings. NULL: not there (yet). */
    web_image_t *(*image)(void *,const lxb_dom_node_t *,const char *url,int w,int h);
    int (*natural)(void *,const char *url,float *w,float *h,float *ratio); /* CSS pixels, 0: unknown; 0: there is no picture */
    void (*scroll)(void *,const lxb_dom_node_t *,float *x,float *y); /* how far the content of an element is scrolled */
    void (*control)(void *,const lxb_dom_node_t *,int kind,web_control_t *); /* starts with what the attributes say */
} web_painter_t;
/* A place in the text of the page, by order of drawing. */
typedef struct { const web_box_t *box; uint32_t at; } web_text_place_t;
typedef struct { float zoom,scroll_x,scroll_y; web_text_place_t from,to; uint32_t select_color,select_text,canvas; } web_look_t; /* canvas: the color under everything; select_text 0: as it is */
typedef struct web_scene web_scene_t;
web_scene_t *web_scene_create(web_tree_t *,const web_painter_t *); /* both must outlive it */
void web_scene_free(web_scene_t *);
void web_scene_draw(web_scene_t *,web_surface_t *,const web_clip_t *,const web_look_t *);
typedef struct { const web_box_t *box; float x,y; web_text_place_t text; } web_hit_t; /* x, y: from its border box; text: the nearest letter of the same block, box NULL: none */
int web_scene_hit(web_scene_t *,const web_look_t *,float x,float y,web_hit_t *); /* x, y: CSS pixels of the window; 0: only the canvas is there */
/* Around the pieces of an element as they are on the screen, with transforms and scrolling, in CSS pixels of the window. */
int web_scene_rect(web_scene_t *,const web_look_t *,const web_box_t *,web_rect_t *);
/* What a box covers in the surface with all it holds, in pixels; 0: nothing that can be seen, -1: not known. */
int web_scene_covers(web_scene_t *,const web_look_t *,const web_box_t *,web_clip_t *);
int web_scene_restyled(web_scene_t *,const web_box_t *,const css_style_t *old); /* only the picture changed in the style of a box; 0: the scene has to be made again */
void web_scene_extent(const web_scene_t *,float *w,float *h); /* what the page can be scrolled over */
int web_box_scrolls(const web_box_t *,int axis); /* by the user: 1 if it has something to scroll */

/* The text of a field in lines, as it is drawn; x, y: from the content box, without the scrolling of the field. */
typedef struct { uint32_t start,length; float x,y; } web_field_line_t;
typedef struct { const css_style_t *style; char *shown; web_field_line_t *lines; unsigned count; float height,ascent,descent,width; uint8_t hidden; } web_field_text_t;
void web_field_layout(web_fonts_t *,const web_box_t *,const web_control_t *,web_field_text_t *);
void web_field_text_free(web_field_text_t *);
void web_field_place(web_fonts_t *,const web_field_text_t *,uint32_t at,float *x,float *y,unsigned *line); /* of the caret before a byte of the value */
float web_date_width(web_fonts_t *,const css_style_t *,const char *text,uint32_t n); /* \1: one pixel */
uint32_t web_field_at(web_fonts_t *,const web_field_text_t *,float x,float y); /* the nearest place for it */
uint32_t web_field_in_line(web_fonts_t *,const web_field_text_t *,unsigned line,float x);

/* ---- between the files of paint/ ---- */
typedef struct web_space_node {
    struct web_space_node *parent; uint8_t kind; const web_box_t *box; web_matrix_t own; float x0,y0,x1,y1,r[8]; /* clips: the rectangle and its corners */
    uint32_t serial; web_matrix_t m; web_clip_t clip;
    /* A move out of the plane. full: from its plane to the one of `parent`, which is around all of the 3D context; warp: `plane` (row by row, from x, y, 1)
       takes the place of own, and what is drawn in the plane is put on the parent as a picture; away: its back is seen and hidden. */
    uint8_t deep,warp,away; double *full,plane[9];
} web_space_node_t;
typedef struct web_layer {
    web_box_t *box; struct web_layer *up; /* the stacking context around */
    struct web_layer **kids; uint32_t kid_count,kid_capacity; web_space_node_t *space;
    int z; uint8_t stacking,effect,open,isolate,line,apart; float ink[4]; /* open: some content is drawn elsewhere, ink doesn't tell where; line: of an inline box; apart: has a depth of its own among the others in the 3D context of its parent */
} web_layer_t;
struct web_scene {
    web_tree_t *tree; const web_painter_t *painter; web_arena_t arena; web_layer_t *root; web_space_node_t *window,*page;
    web_space_node_t **nodes; size_t node_count,node_capacity; web_box_t *canvas; int outlines,filters; uint32_t next_order,serial; float width,height;
};
typedef struct {
    web_scene_t *s; const web_painter_t *p; const web_look_t *v; web_surface_t *to; web_space_node_t *base; web_clip_t base_clip;
    web_matrix_t m; web_clip_t clip; uint8_t **masks; size_t mask_count,mask_capacity; int op; /* m, clip: of the space in use; op: how backgrounds are put on */
} web_paint_t;
/* A rounded rectangle, in pixels when the space is not turned, else in CSS pixels with `m` to draw it. */
typedef struct { float x,y,w,h,r[8]; } web_round_t;
typedef struct { web_matrix_t m; float k; int straight; } web_frame_t; /* k: units of it in one CSS pixel */
web_frame_t web_frame_of(const web_paint_t *);
web_round_t web_round_of(const web_frame_t *,const web_paint_t *,const css_style_t *,float x,float y,float w,float h,int first,int last);
web_round_t web_round_inset(web_round_t,float top,float right,float bottom,float left);
void web_fill_round(web_paint_t *,const web_frame_t *,const web_round_t *,const web_brush_t *);
void web_draw_box(web_paint_t *,const web_box_t *,float x,float y,float w,float h,int first,int last,const web_path_t *text); /* shadows, background, border; first, last: has its left and right end */
int web_option_chosen(web_paint_t *,const lxb_dom_node_t *);
void web_draw_background(web_paint_t *,const web_box_t *,const css_style_t *,const web_round_t *outer,const web_frame_t *,const float edge[4],const float pad[4],const web_path_t *text,int canvas);
void web_draw_outline(web_paint_t *,const css_style_t *,float x,float y,float w,float h);
void web_draw_picture(web_paint_t *,const web_box_t *);
void web_draw_control(web_paint_t *,const web_box_t *);
void web_draw_text(web_paint_t *,const web_box_t *text,const web_frag_t *,float x,float y);
void web_draw_marker(web_paint_t *,const web_box_t *);
/* A gradient over a box of w x h at (x, y) in the space of `m`; table has WEB_TABLE_SIZE entries. */
web_brush_t web_gradient(const css_image_t *,float x,float y,float w,float h,float k,const web_matrix_t *m,uint32_t *table);
/* A drawing of its own from a file, or the one of an inline <svg>: made once with its styles, drawn at any size. */
typedef struct web_svg web_svg_t;
web_svg_t *web_svg_build(css_styler_t *,const lxb_dom_node_t *,const css_style_t *,web_arena_t *,const web_host_t *); /* for an element of the page; the children of it are styled here; host: NULL for a file, it takes nothing from others */
/* A <filter> of the document of `n`, for url(#id). box: of the element, in the units that the matrix turns into pixels. */
uint32_t web_scrollbar_color(const css_style_t *,int track,uint32_t otherwise);
typedef struct web_svg_clip web_svg_clip_t; /* clip-path: url(#id) of a box */
web_svg_clip_t *web_svg_clip_find(css_styler_t *,const lxb_dom_node_t *,const char *url,const css_style_t *,web_arena_t *);
void web_svg_clip_path(const web_svg_clip_t *,float x,float y,float w,float h,web_path_t *,int *even_odd); /* NULL clips everything */
typedef struct web_svg_filter web_svg_filter_t;
web_svg_filter_t *web_svg_filter_find(const lxb_dom_node_t *n,const char *url,web_arena_t *);
int web_svg_filter_region(const web_svg_filter_t *,const float box[4],const web_matrix_t *,web_clip_t *); /* narrows the clip to what has to be drawn; 0: nothing */
void web_svg_filter_apply(const web_svg_filter_t *,web_surface_t *,const web_matrix_t *,const float box[4]);
void web_filter(web_surface_t *,const css_filter_t *,float scale); /* the functions of CSS; url() is passed over */
void web_matrix_saturate(float m[20],float amount); void web_matrix_hue(float m[20],float degrees);
web_svg_t *web_svg_parse(const char *,size_t);
void web_svg_free(web_svg_t *); /* only what web_svg_parse() gave */
void web_svg_size(const web_svg_t *,float *w,float *h,float *ratio); /* 0: not said */
web_image_t *web_svg_render(const web_svg_t *,web_fonts_t *,int w,int h);
/* A shape, text or group of it: what it covers without strokes, and how that lies in the box of the drawing (w x h); 0: it isn't drawn */
int web_svg_bounds(const web_svg_t *,web_fonts_t *,const lxb_dom_node_t *,float w,float h,web_matrix_t *,float box[4]);
void web_svg_draw(web_paint_t *,const web_svg_t *,float w,float h,const web_matrix_t *);
#endif
