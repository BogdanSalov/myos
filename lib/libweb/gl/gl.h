#ifndef WEB_GL_H
#define WEB_GL_H
/* WebGL without a graphics card: the state, textures and drawing. Objects
 * have numbers as in OpenGL, the classes are in script/js/webgl.js, the
 * calls in script/webgl.c. draw.c: vertices to pixels, on several threads;
 * texture.c: pictures, their formats and sampling; state.c: the rest. */
#include "shader.h"
#include <stdbool.h>

enum { GL_KIND_BYTE, GL_KIND_FLOAT, GL_KIND_INT, GL_KIND_UINT, GL_KIND_DEPTH }; /* of a pixel: four bytes, floats or integers; a float of depth */
/* Row 0 is the lowest one, as everywhere in OpenGL. */
typedef struct { int w,h,d; void *px; uint8_t *stencil; } gl_image_t;
typedef struct { uint32_t internal; uint8_t kind,parts,srgb,draws,stencil; uint32_t format,type; } gl_format_t; /* parts: bits of r g b a that are there; draws: can be drawn to */
const gl_format_t *gl_format_of(uint32_t internal,uint32_t format,uint32_t type); /* NULL: no such combination */
typedef struct { uint32_t min,mag,wrap[3],compare,function; float lod_min,lod_max; } gl_filter_t;
#define GL_LEVELS 14
typedef struct gl_texture { uint32_t target; gl_image_t level[6][GL_LEVELS]; const gl_format_t *format; gl_filter_t filter; int base,most,fixed; } gl_texture_t; /* fixed: levels of texStorage, 0: none */
typedef struct gl_sampler_view { const gl_texture_t *t; const gl_filter_t *f; int last; } gl_sampler_view_t; /* last: the smallest level; t NULL: black */
typedef struct { uint8_t *data; size_t size; uint32_t usage,target; } gl_buffer_t;
typedef struct { const gl_format_t *format; gl_image_t image; uint32_t asked; } gl_render_t;
typedef struct { uint8_t kind; int face,level,layer; uint32_t id; } gl_attach_t; /* kind: 0 nothing, 1 a texture, 2 a renderbuffer */
typedef struct { gl_attach_t color[8],depth,stencil; uint32_t draw[8],read; int used; } gl_frame_t;
typedef struct { uint8_t on,whole,normal,size; uint32_t type,divisor,buffer; int stride; size_t offset; } gl_attribute_t;
typedef struct { gl_attribute_t a[16]; uint32_t elements; } gl_array_t;
typedef struct { uint32_t type; gl_shader_t *s; char *source; int compiled,gone; } gl_source_t;
typedef struct { const char *name; gl_type_t type; int size,parts,block,offset,stride,step,location,vertex,pixel; } gl_uniform_t; /* size: elements; parts: registers of one; offset, stride, step: in a block, between elements and columns; vertex, pixel: registers, -1: not there */
typedef struct { const char *name; int binding,size; uint8_t vertex,pixel; } gl_uniforms_t; /* a block */
typedef struct { int from,to,n; uint8_t flat; } gl_link_t;
typedef struct { const char *name; gl_type_t type; int location,reg; } gl_input_t;
typedef struct {
    web_arena_t arena; gl_source_t *vertex,*pixel; gl_source_t *attached[2]; char *log; int linked,gone; uint32_t links_done; /* vertex, pixel: of the last link */
    gl_shader_t *vs,*fs; gl_uniform_t *uniforms; int uniform_count; gl_uniforms_t *blocks; int block_count; gl_link_t *links; int link_count,varyings; gl_input_t *inputs; int input_count;
    struct { int uniform,element; } *places; int place_count; uint32_t *values; /* of the uniforms without a block: parts*size each, from `offset` */
    struct { char *name; int location; } bound[32]; int bound_count; struct { int reg,n,location; } outs[8]; int out_count;
    char *captured[32]; int capture_count,capture_apart; struct { int reg,n; } captures[32]; gl_type_t capture_types[32];
} gl_program_t;
typedef struct { uint8_t on; uint32_t rgb,alpha,src_rgb,dst_rgb,src_alpha,dst_alpha; } gl_blend_t;
typedef struct { uint32_t func,ref,read,write,fail,zfail,pass; } gl_stencil_t; /* of the front or the back */
typedef struct { void **v; uint32_t count; } gl_names_t;
typedef struct gl_pool gl_pool_t;
typedef struct web_gl {
    int refs,version,w,h; uint8_t alpha,has_depth,has_stencil,premultiplied,keep,lost,drawn,shown; /* keep: preserveDrawingBuffer; drawn: new since the last picture; shown: clear it before the next drawing */
    unsigned extensions; gl_image_t back,deep; uint32_t error;
    gl_names_t buffers,textures,renders,frames,arrays,shaders,programs,samplers,feedbacks;
    uint32_t frame_draw,frame_read,render,array,program,array_buffer,copy_read,copy_write,pack,unpack,uniform_buffer,feedback_buffer,feedback;
    struct { uint32_t buffer; size_t offset,size; } uniform_at[24],feedback_at[4]; uint32_t units[32][4],unit_sampler[32]; int unit; /* units: 2D, cube, 3D, array */
    gl_array_t first; float attribute[16][4]; uint8_t attribute_kind[16];
    uint8_t depth_test,stencil_test,cull,scissor,offset_fill,dither,discard,coverage,alpha_coverage,depth_write; uint8_t color_mask; uint32_t depth_func,cull_face,front; gl_blend_t blend; float blend_color[4];
    gl_stencil_t stencil[2]; int view[4],cut[4]; float near,far,factor,units_offset,line; float clear[4],clear_depth; int clear_stencil; uint32_t default_draw,default_read; gl_texture_t empty[4];
    int pack_align,pack_row,pack_rows,pack_columns,unpack_align,unpack_row,unpack_height,unpack_rows,unpack_columns,unpack_images,flip,multiply,convert;
    int feeding; uint32_t feed_mode; size_t fed; uint32_t written; uint64_t passed; gl_pool_t *pool; /* passed: pixels that were drawn, for queries */
} web_gl_t;
typedef struct { gl_image_t *image; const gl_format_t *format; int layer; } gl_target_t;

web_gl_t *web_gl_create(int version,int w,int h,int alpha,int depth,int stencil); void web_gl_free(web_gl_t *); /* when nobody else holds it: refs */
int web_gl_resize(web_gl_t *,int w,int h);
void web_gl_show(web_gl_t *,uint32_t *px,int w,int h,int stride,int done); /* premultiplied 0xAARRGGBB, from the top; done: on the screen, not only for somebody who reads */
void gl_fail(web_gl_t *,uint32_t error); /* keeps the first */
uint32_t gl_name(gl_names_t *,void *); void *gl_of(const gl_names_t *,uint32_t); void gl_forget(gl_names_t *,uint32_t);
size_t gl_pixel_size(const gl_format_t *); int gl_image_new(gl_image_t *,const gl_format_t *,int w,int h,int d); void gl_image_free(gl_image_t *);
/* ---- state.c ---- */
void gl_link(web_gl_t *,gl_program_t *); void gl_program_free(gl_program_t *);
void gl_uniform_set(web_gl_t *,int location,const void *,int count,int parts,int kind,int transpose); /* kind: GL_T_*; parts: components of one */
int gl_target_of(web_gl_t *,int draw,int index,gl_target_t *); /* index: 0.. colors, -1 depth, -2 stencil; 0: nothing there */
uint32_t gl_frame_status(web_gl_t *,uint32_t id);
/* ---- texture.c ---- */
gl_texture_t *gl_bound(web_gl_t *,uint32_t target,int *face); /* NULL and an error: no such target */
void gl_tex_image(web_gl_t *,uint32_t target,int level,uint32_t internal,int w,int h,int d,uint32_t format,uint32_t type,const uint8_t *data,size_t size,int from_picture); /* from_picture: rows from the top, tightly packed RGBA bytes, not multiplied by alpha */
void gl_tex_sub(web_gl_t *,uint32_t target,int level,int x,int y,int z,int w,int h,int d,uint32_t format,uint32_t type,const uint8_t *data,size_t size,int from_picture);
void gl_tex_storage(web_gl_t *,uint32_t target,int levels,uint32_t internal,int w,int h,int d);
void gl_tex_copy(web_gl_t *,uint32_t target,int level,uint32_t internal,int x,int y,int z,int sx,int sy,int w,int h,int whole);
void gl_mipmap(web_gl_t *,uint32_t target);
void gl_read(web_gl_t *,int x,int y,int w,int h,uint32_t format,uint32_t type,uint8_t *to,size_t size);
void gl_blit(web_gl_t *,const int from[4],const int to[4],uint32_t mask,int linear);
gl_sampler_view_t gl_view_of(web_gl_t *,int unit,int form);
/* ---- draw.c ---- */
void gl_draw(web_gl_t *,uint32_t mode,int first,int count,uint32_t index_type,size_t offset,int instances); /* index_type 0: without */
void gl_clear(web_gl_t *,unsigned mask); /* 1 color, 2 depth, 4 stencil */
void gl_fresh(web_gl_t *); /* after the picture was shown: an empty one, unless it has to stay */
void gl_clear_target(web_gl_t *,const gl_target_t *,const void *value,int kind); /* of one color */
void gl_pool_free(gl_pool_t *);
#endif
