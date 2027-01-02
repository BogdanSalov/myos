#ifndef WEB_RASTER_H
#define WEB_RASTER_H
/* Software drawing: shapes with smooth edges, gradients, pictures, blending
 * and filters over pixels in memory. Used by the painter of pages, by SVG and
 * by <canvas>; knows nothing about CSS or the DOM. */
#include <stddef.h>
#include <stdint.h>

/* 0xAARRGGBB, color multiplied by alpha. */
typedef struct { uint32_t *px; int width,height,stride,x,y; } web_surface_t; /* x, y: where its first pixel is in the coordinates of drawing */
int web_surface_init(web_surface_t *,int width,int height); /* transparent; 0 on failure */
void web_surface_free(web_surface_t *);
uint32_t web_premultiply(uint32_t argb);

/* x' = a*x + c*y + e, y' = b*x + d*y + f */
typedef struct { double a,b,c,d,e,f; } web_matrix_t;
#define WEB_IDENTITY ((web_matrix_t){1,0,0,1,0,0})
web_matrix_t web_matrix_mul(web_matrix_t outer,web_matrix_t inner); /* inner is applied first */
int web_matrix_invert(web_matrix_t,web_matrix_t *out); /* 0: it has no inverse */
static inline void web_matrix_point(const web_matrix_t *m,double x,double y,double *ox,double *oy){*ox=m->a*x+m->c*y+m->e;*oy=m->b*x+m->d*y+m->f;}
double web_matrix_scale(const web_matrix_t *); /* how much bigger lengths become, on average */

/* ---- paths ---- */
typedef struct { uint8_t *cmd; float *v; uint32_t count,cmd_cap,used,v_cap; float x,y,sx,sy; int failed,open; } web_path_t; /* cmd: M L Q C Z */
void web_path_free(web_path_t *);
void web_path_clear(web_path_t *);
void web_path_move(web_path_t *,float x,float y);
void web_path_line(web_path_t *,float x,float y);
void web_path_quad(web_path_t *,float x1,float y1,float x,float y);
void web_path_cubic(web_path_t *,float x1,float y1,float x2,float y2,float x,float y);
void web_path_close(web_path_t *);
/* Angles in radians from the x axis towards y. Joined to the last point by a line. */
void web_path_arc(web_path_t *,float cx,float cy,float rx,float ry,float rotation,float from,float to,int backwards);
void web_path_arc_to(web_path_t *,float rx,float ry,float rotation,int large,int sweep,float x,float y); /* the A command of SVG */
void web_path_rect(web_path_t *,float x,float y,float w,float h);
/* radii: x and y of the top left, top right, bottom right and bottom left corner; too big ones are scaled down. */
void web_path_round_rect(web_path_t *,float x,float y,float w,float h,const float radii[8]);
void web_path_add(web_path_t *,const web_path_t *,const web_matrix_t *); /* NULL: as it is */
int web_path_bounds(const web_path_t *,const web_matrix_t *,float box[4]); /* x0 y0 x1 y1; 0: empty */
int web_path_contains(const web_path_t *,const web_matrix_t *,float x,float y,int even_odd);
float web_path_length(const web_path_t *);
/* Straight pieces as x y pairs; an outline ends with NAN and 1 (closed) or 0. free(). */
float *web_path_points(const web_path_t *,const web_matrix_t *,uint32_t *count);
int web_path_parse(web_path_t *,const char *,size_t); /* the d attribute; 0: an error, what came before it stays */
enum { WEB_CAP_BUTT, WEB_CAP_ROUND, WEB_CAP_SQUARE };
enum { WEB_JOIN_MITER, WEB_JOIN_ROUND, WEB_JOIN_BEVEL };
typedef struct { float width,miter; uint8_t cap,join; const float *dash; unsigned dash_count; float dash_offset; } web_stroke_t;
/* The outline of a line along the path, to be filled. scale: the size it is drawn at, for round parts. */
void web_path_stroke(const web_path_t *,const web_stroke_t *,double scale,web_path_t *out);

/* ---- what to fill with ---- */
typedef struct web_image { int width,height; uint32_t *px; struct web_image *half; } web_image_t; /* premultiplied; half: the same at half the size, made when needed */
void web_image_free(web_image_t *); /* px and the smaller ones, not the structure */
web_image_t *web_image_from_rgba(const uint8_t *,int width,int height); /* a copy; free() after web_image_free() */
typedef struct { float at; uint32_t color; } web_stop_t; /* not premultiplied */
enum { WEB_BRUSH_COLOR, WEB_BRUSH_LINEAR, WEB_BRUSH_RADIAL, WEB_BRUSH_CONIC, WEB_BRUSH_IMAGE };
enum { WEB_SPREAD_PAD, WEB_SPREAD_REPEAT, WEB_SPREAD_REFLECT };
enum { WEB_TILE_CLAMP, WEB_TILE_REPEAT, WEB_TILE_NONE }; /* outside of the picture: its edge, again, nothing */
typedef struct {
    uint8_t type,spread,tile_x,tile_y,pixelated,straight; /* straight: stops are mixed before the color is multiplied by alpha, as in SVG and canvas */ float alpha;
    uint32_t color; /* not premultiplied */
    web_matrix_t to_brush; /* from pixels of the surface to the space of the gradient or picture */
    float v[6]; /* LINEAR x0 y0 x1 y1; RADIAL x0 y0 r0 x1 y1 r1; CONIC x y angle */
    uint32_t *table; web_image_t *image;
} web_brush_t;
#define WEB_TABLE_SIZE 1024
static inline web_brush_t web_brush_color(uint32_t argb){return (web_brush_t){.color=argb,.alpha=1};}
/* table: WEB_TABLE_SIZE entries owned by the caller. Stops are in order of `at`. */
void web_brush_stops(web_brush_t *,uint32_t *table,const web_stop_t *,unsigned count);

/* ---- drawing ---- */
/* The mask covers exactly the rectangle; NULL: all of it. */
typedef struct { int x0,y0,x1,y1; const uint8_t *mask; int mask_stride; } web_clip_t;
static inline int web_clip_empty(const web_clip_t *c){return c->x0>=c->x1||c->y0>=c->y1;}
web_clip_t web_clip_rect(web_clip_t,int x0,int y0,int x1,int y1);
/* Narrows the clip to a path; the new mask is malloc'ed into *owned. */
web_clip_t web_clip_path(web_clip_t,const web_path_t *,const web_matrix_t *,int even_odd,uint8_t **owned);
enum { WEB_OP_OVER, WEB_OP_MULTIPLY, WEB_OP_SCREEN, WEB_OP_OVERLAY, WEB_OP_DARKEN, WEB_OP_LIGHTEN, WEB_OP_DODGE, WEB_OP_BURN, WEB_OP_HARD_LIGHT, WEB_OP_SOFT_LIGHT, WEB_OP_DIFFERENCE, WEB_OP_EXCLUSION, WEB_OP_HUE, WEB_OP_SATURATION, WEB_OP_COLOR, WEB_OP_LUMINOSITY, WEB_OP_LIGHTER,
    WEB_OP_COPY, WEB_OP_IN, WEB_OP_OUT, WEB_OP_ATOP, WEB_OP_DEST_OVER, WEB_OP_DEST_IN, WEB_OP_DEST_OUT, WEB_OP_DEST_ATOP, WEB_OP_XOR }; /* the first ones are mix-blend-mode in order.
    COPY, IN, OUT, DEST_IN and DEST_ATOP change also what is around the shape: draw it into a surface and that over everything. */
void web_fill_path(web_surface_t *,const web_clip_t *,const web_path_t *,const web_matrix_t *,int even_odd,const web_brush_t *,int op);
void web_fill_rect(web_surface_t *,const web_clip_t *,int x0,int y0,int x1,int y1,const web_brush_t *,int op);
void web_fill_mask(web_surface_t *,const web_clip_t *,int x,int y,int w,int h,const uint8_t *mask,int stride,const web_brush_t *,int op);
/* Draws a whole surface with its top left corner at x, y. */
void web_fill_surface(web_surface_t *,const web_clip_t *,int x,int y,const web_surface_t *,float alpha,int op); /* x and y of the surface itself are not used */
/* Coverage of a path inside of a rectangle, one byte for each pixel; malloc. */
uint8_t *web_path_mask(const web_path_t *,const web_matrix_t *,int even_odd,int x0,int y0,int x1,int y1);

/* ---- filters ---- */
void web_blur_mask(uint8_t *,int w,int h,int stride,float sigma);
void web_blur(web_surface_t *,float sigma_x,float sigma_y);
void web_color_matrix(web_surface_t *,const float m[20]); /* rows r g b a of r g b a 1, colors 0..1 */
#endif
