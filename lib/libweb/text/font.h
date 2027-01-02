#ifndef WEB_FONT_H
#define WEB_FONT_H
/* Fonts of pages: which file draws a character, how wide text is and its
 * pixels. One web_fonts_t holds the installed fonts and those of a page; it
 * may be used by one thread at a time. Sizes are not rounded to pixels. */
#include "../style/css.h"
#include "../paint/raster.h"

typedef struct web_fonts web_fonts_t;
web_fonts_t *web_fonts_create(void);
void web_fonts_free(web_fonts_t *);
/* An installed font. The bytes must outlive the fonts. 0: FreeType can't read it. */
int web_fonts_install(web_fonts_t *,const void *data,size_t size);
/* @font-face. The bytes come later, when the page needs them; until then another font is used. */
int web_fonts_declare(web_fonts_t *,const char *family,int weight_min,int weight_max,int italic,const char *range,void *tag); /* returns its number, <0: no memory */
int web_fonts_load(web_fonts_t *,int face,const void *data,size_t size); /* copies the bytes; 0: no font (it is not asked for again) */
int web_fonts_load_local(web_fonts_t *,int face,const char *name); /* local(): a full or family name of an installed font */
/* For document.fonts: what a web font was declared with; and the web fonts that `text` in this style uses, up to `max`. */
typedef struct { const char *family; int weight_min,weight_max,italic,ready,failed,wanted; } web_face_info_t;
int web_fonts_info(const web_fonts_t *,int face,web_face_info_t *);
unsigned web_fonts_used(web_fonts_t *,const css_style_t *,const char *text,size_t,int *faces,unsigned max);
void web_fonts_want(web_fonts_t *,int face);
int web_fonts_try(web_fonts_t *,const char *local,const void *data,size_t size); /* would a font installed under this name, or (local NULL) these bytes, work */
void *web_fonts_wanted(web_fonts_t *,int *face); /* the tag of a face text asked for, once for each; NULL: none */
unsigned web_fonts_generation(const web_fonts_t *); /* changes when text may have another width */
void web_fonts_kerning(web_fonts_t *,int on);

/* Without letter spacing (layout adds it). */
float web_font_width(web_fonts_t *,const css_style_t *,const char *,size_t);
void web_font_metrics(web_fonts_t *,const css_style_t *,float *ascent,float *descent,float *line,float *x_height);
/* Thickness and place (below the baseline) of an underline, place of a strike-through above it. */
void web_font_letters(web_fonts_t *,const css_style_t *,float *average,float *widest); /* of its letters, as form fields count with them */
void web_font_lines(web_fonts_t *,const css_style_t *,float *under,float *thick,float *through);
typedef struct { float space; uint8_t reversed; } web_run_t; /* space: added to each space; reversed: right to left */
/* (x, y): the start of the baseline, in the space of the matrix. */
void web_font_draw(web_fonts_t *,web_surface_t *,const web_clip_t *,const web_matrix_t *,const css_style_t *,const char *,size_t,float x,float y,const web_run_t *,const web_brush_t *,int op);
void web_font_box(web_fonts_t *,const css_style_t *,const char *,size_t,float out[4]); /* left, top, right, bottom of the ink from the start of the base line; every letter in whole pixels */
void web_font_path(web_fonts_t *,const css_style_t *,const char *,size_t,float x,float y,const web_run_t *,web_path_t *out);
/* Where letters cross the band from y0 to y1 (below the baseline): pairs of x from the start of the text, in order. */
unsigned web_font_gaps(web_fonts_t *,const css_style_t *,const char *,size_t,const web_run_t *,float scale,float y0,float y1,float *out,unsigned max);
int web_font_has(web_fonts_t *,const css_style_t *,uint32_t codepoint); /* some font has it */
#endif
