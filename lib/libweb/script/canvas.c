/* The drawing context of <canvas> and OffscreenCanvas over paint/raster.h:
 * state, paths, text, pictures, pixels and PNG. What only wraps arguments is
 * js/canvas.js. Interface: core.h. */
#include "core.h"
#include "../gl/gl.h"
#include <gd_rgba.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define FN(name) static WEB_FN(name)
#define GET(name) static JSValue name(JSContext *c,JSValueConst self)
#define NUM(x) JS_NewFloat64(c,(double)(x))
#define PI 3.14159265358979323846
#define MOST_SIDE 16384
typedef struct { int refs; uint8_t *mask; web_clip_t c; } clip_t;
typedef struct font { struct font *next; char *text; css_style_t style; web_arena_t arena; } font_t;
typedef struct { int type,tx,ty; float v[6]; web_stop_t *stops; size_t count,capacity; web_image_t *image; web_matrix_t m; int tainted; } paint_t; /* a gradient or a pattern */
typedef struct {
    web_matrix_t m; uint32_t fill,stroke,shadow; JSValue fill_with,stroke_with; float alpha,width,miter,dash_offset,blur,sx,sy,spacing; float *dash; unsigned dashes; clip_t *clip;
    uint8_t cap,join,op,smooth,align,baseline,rtl; const font_t *font; char *filter;
} state_t;
typedef struct { web_page_t *page; web_node_t *node; web_surface_t own,*to; web_path_t path; state_t *stack; size_t depth,capacity; font_t *fonts; int tainted,opaque,watched; web_gl_t *gl; } canvas_t; /* node NULL: an OffscreenCanvas or ImageBitmap with `own` */
typedef struct { web_path_t p; } outline_t; /* Path2D */
static JSClassID canvas_class,paint_class,path_class;
#define S (&x->stack[x->depth-1])
static void clip_drop(clip_t *k){if(k&&!--k->refs){free(k->mask);free(k);}}
static void state_free(JSRuntime *rt,state_t *s){JS_FreeValueRT(rt,s->fill_with);JS_FreeValueRT(rt,s->stroke_with);clip_drop(s->clip);free(s->dash);free(s->filter);}
static void canvas_gone(JSRuntime *rt,JSValue v){canvas_t *x=JS_GetOpaque(v,canvas_class);if(!x)return;while(x->depth)state_free(rt,&x->stack[--x->depth]);free(x->stack);web_path_free(&x->path);web_surface_free(&x->own);web_gl_free(x->gl);for(font_t *f=x->fonts,*n;f;f=n){n=f->next;web_arena_free(&f->arena);free(f->text);free(f);}free(x);}
static void canvas_mark(JSRuntime *rt,JSValueConst v,JS_MarkFunc *f){canvas_t *x=JS_GetOpaque(v,canvas_class);if(x)for(size_t i=0;i<x->depth;i++){JS_MarkValue(rt,x->stack[i].fill_with,f);JS_MarkValue(rt,x->stack[i].stroke_with,f);}}
static void paint_gone(JSRuntime *rt,JSValue v){(void)rt;paint_t *k=JS_GetOpaque(v,paint_class);if(!k)return;if(k->image){web_image_free(k->image);free(k->image);}free(k->stops);free(k);}
static void path_gone(JSRuntime *rt,JSValue v){(void)rt;outline_t *k=JS_GetOpaque(v,path_class);if(k){web_path_free(&k->p);free(k);}}
int web_font_style(web_page_t *page,web_arena_t *a,const char *t,css_style_t *o){
    css_style_t *initial=WEB_NEW(a,css_style_t);css_decls_t d={.arena=a};css_env_t e={.em=10,.rem=16,.vw=page->width,.vh=page->height,.line_height=12,.arena=a};if(!initial)return 0;
    css_style_initial(initial);*o=*initial;o->font_size=10;int ok=css_parse_declaration(&d,"font",4,t,strlen(t),0)&&d.count>1;
    for(size_t i=0;i<d.count&&ok;i++){if(d.list[i].v.t==CSS_V_INHERIT||d.list[i].v.t==CSS_V_VAR||d.list[i].prop>=CSS_LONGHANDS)ok=0;else css_apply(o,d.list[i].prop,&d.list[i].v,initial,initial,&e);}
    free(d.list);return ok;
}
static const font_t *font_get(canvas_t *x,const char *t){ /* NULL: not valid */
    for(font_t *f=x->fonts;f;f=f->next)if(!strcmp(f->text,t))return f;
    font_t *f=calloc(1,sizeof(*f));if(!f)return NULL;
    if(!web_font_style(x->page,&f->arena,t,&f->style)||!(f->text=strdup(t))){web_arena_free(&f->arena);free(f);return NULL;}
    f->next=x->fonts;x->fonts=f;return f;
}static void state_start(canvas_t *x){x->stack[0]=(state_t){.m=WEB_IDENTITY,.fill=0xff000000u,.stroke=0xff000000u,.fill_with=JS_UNDEFINED,.stroke_with=JS_UNDEFINED,.alpha=1,.width=1,.miter=10,.op=WEB_OP_OVER,.smooth=1,.font=font_get(x,"10px sans-serif")};x->depth=1;}
static int resize(canvas_t *x,int w,int h){if(w<1)w=1;if(h<1)h=1;if(w>MOST_SIDE)w=MOST_SIDE;if(h>MOST_SIDE)h=MOST_SIDE;web_surface_free(x->to);return web_surface_init(x->to,w,h);}
static canvas_t *canvas_make(web_page_t *p,web_surface_t *to,int w,int h){
    canvas_t *x=calloc(1,sizeof(*x));if(!x)return NULL;
    x->page=p;x->to=to?to:&x->own;if(WEB_GROW(x->stack,x->capacity,4)||(!x->to->px&&!resize(x,w,h))){free(x->stack);free(x);return NULL;}
    state_start(x);return x;
}
static void restart(JSContext *c,canvas_t *x){while(x->depth)state_free(JS_GetRuntime(c),&x->stack[--x->depth]);state_start(x);web_path_clear(&x->path);x->tainted=0;if(x->opaque&&x->to->px)for(int i=0;i<x->to->stride*x->to->height;i++)x->to->px[i]=0xff000000u;if(x->gl)web_gl_resize(x->gl,x->to->width,x->to->height);}
static void fresh(const canvas_t *x,int done){const web_surface_t *s=x->to;if(x->gl&&x->gl->drawn&&s->px)web_gl_show(x->gl,s->px,s->width,s->height,s->stride,done);} /* what WebGL has drawn */
static canvas_t *canvas_of(JSContext *c,JSValueConst v){canvas_t *x=JS_GetOpaque(v,canvas_class);if(!x){JS_ThrowTypeError(c,"Illegal invocation");return NULL;}if(!web_page_alive(x->page)){JS_ThrowTypeError(c,"The page is gone");return NULL;}web_extra_t *e=web_extra_of(x->node);if(e&&e->canvas_reset){e->canvas_reset=0;restart(c,x);}return x;}
#define ME canvas_t *x=canvas_of(c,self);if(!x)return JS_EXCEPTION
static void touched(canvas_t *x){if(x->node)web_page_dirty(x->page,WEB_DIRTY_PAINT);else if(x->watched==1){x->watched=2;if(x->page->script)x->page->script->wants_frame=1;}}
static int numbers(JSContext *c,int n,JSValueConst *a,int count,double *v){for(int i=0;i<count;i++){if(i>=n||JS_ToFloat64(c,&v[i],a[i])){if(i<n)JS_FreeValue(c,JS_GetException(c));return 0;}if(!isfinite(v[i]))return 0;}return 1;}
#define TAKE(count) double v[count];if(!numbers(c,n,a,count,v))return JS_UNDEFINED
/* ---- state ---- */
FN(save){ME;if(x->depth>4096||WEB_GROW(x->stack,x->capacity,x->depth+1))return JS_UNDEFINED;state_t *s=&x->stack[x->depth];*s=x->stack[x->depth-1];JS_DupValue(c,s->fill_with);JS_DupValue(c,s->stroke_with);if(s->clip)s->clip->refs++;if(s->dash){float *d=malloc(s->dashes*sizeof(*d));if(d)memcpy(d,s->dash,s->dashes*sizeof(*d));else s->dashes=0;s->dash=d;}if(s->filter)s->filter=strdup(s->filter);x->depth++;return JS_UNDEFINED;}
FN(restore){ME;if(x->depth>1)state_free(JS_GetRuntime(c),&x->stack[--x->depth]);return JS_UNDEFINED;}
FN(reset){ME;if(x->to->px)for(int y=0;y<x->to->height;y++)memset(x->to->px+(size_t)y*(size_t)x->to->stride,0,(size_t)x->to->width*4);restart(c,x);touched(x);return JS_UNDEFINED;}
FN(size){ME;int32_t w=0,h=0;JS_ToInt32(c,&w,ARG(0));JS_ToInt32(c,&h,ARG(1));resize(x,w,h);return reset(c,self,0,NULL);}
FN(translate){ME;TAKE(2);S->m=web_matrix_mul(S->m,(web_matrix_t){1,0,0,1,v[0],v[1]});return JS_UNDEFINED;}
FN(scale){ME;TAKE(2);S->m=web_matrix_mul(S->m,(web_matrix_t){v[0],0,0,v[1],0,0});return JS_UNDEFINED;}
FN(rotate){ME;TAKE(1);double k=cos(v[0]),s=sin(v[0]);S->m=web_matrix_mul(S->m,(web_matrix_t){k,s,-s,k,0,0});return JS_UNDEFINED;}
static JSValue matrix(JSContext *c,JSValueConst self,int n,JSValueConst *a,int set){ME;TAKE(6);web_matrix_t m={v[0],v[1],v[2],v[3],v[4],v[5]};S->m=set?m:web_matrix_mul(S->m,m);return JS_UNDEFINED;}
FN(matrix_now){ME;const web_matrix_t *m=&S->m;double v[6]={m->a,m->b,m->c,m->d,m->e,m->f};JSValue r=JS_NewArray(c);for(uint32_t i=0;i<6;i++)JS_SetPropertyUint32(c,r,i,NUM(v[i]));return r;}
enum { V_ALPHA, V_WIDTH, V_MITER, V_DASH, V_BLUR, V_SX, V_SY, V_CAP, V_JOIN, V_OP, V_SMOOTH, V_ALIGN, V_BASE, V_DIR, V_SHADOW, V_FILL, V_STROKE, V_FONT, V_SPACING, V_FILTER, V_QUALITY };
static const char *const caps[]={"butt","round","square",NULL},*const joins[]={"miter","round","bevel",NULL},*const aligns[]={"start","end","left","right","center",NULL},*const bases[]={"alphabetic","top","hanging","middle","ideographic","bottom",NULL};
static const struct { const char *name; uint8_t op; } ops[]={{"source-over",WEB_OP_OVER},{"source-in",WEB_OP_IN},{"source-out",WEB_OP_OUT},{"source-atop",WEB_OP_ATOP},{"destination-over",WEB_OP_DEST_OVER},{"destination-in",WEB_OP_DEST_IN},{"destination-out",WEB_OP_DEST_OUT},{"destination-atop",WEB_OP_DEST_ATOP},{"lighter",WEB_OP_LIGHTER},{"copy",WEB_OP_COPY},{"xor",WEB_OP_XOR},
    {"multiply",WEB_OP_MULTIPLY},{"screen",WEB_OP_SCREEN},{"overlay",WEB_OP_OVERLAY},{"darken",WEB_OP_DARKEN},{"lighten",WEB_OP_LIGHTEN},{"color-dodge",WEB_OP_DODGE},{"color-burn",WEB_OP_BURN},{"hard-light",WEB_OP_HARD_LIGHT},{"soft-light",WEB_OP_SOFT_LIGHT},{"difference",WEB_OP_DIFFERENCE},{"exclusion",WEB_OP_EXCLUSION},{"hue",WEB_OP_HUE},{"saturation",WEB_OP_SATURATION},{"color",WEB_OP_COLOR},{"luminosity",WEB_OP_LUMINOSITY}};
static JSValue color_text(JSContext *c,uint32_t k){char b[64];if(k>>24==255)snprintf(b,sizeof(b),"#%06x",k&0xffffff);else{double t=round((k>>24)/255.0*100)/100;if((uint32_t)lrint(t*255)!=k>>24)t=round((k>>24)/255.0*1000)/1000;snprintf(b,sizeof(b),"rgba(%u, %u, %u, %.3g)",k>>16&255,k>>8&255,k&255,t);}return JS_NewString(c,b);}
static JSValue get(JSContext *c,JSValueConst self,int what){
    ME;const state_t *s=S;
    switch(what){
    case V_ALPHA:return NUM(s->alpha);case V_WIDTH:return NUM(s->width);case V_MITER:return NUM(s->miter);case V_DASH:return NUM(s->dash_offset);case V_BLUR:return NUM(s->blur);case V_SX:return NUM(s->sx);case V_SY:return NUM(s->sy);
    case V_CAP:return JS_NewString(c,caps[s->cap]);case V_JOIN:return JS_NewString(c,joins[s->join]);case V_ALIGN:return JS_NewString(c,aligns[s->align]);case V_BASE:return JS_NewString(c,bases[s->baseline]);
    case V_OP:for(size_t i=0;i<sizeof(ops)/sizeof(*ops);i++)if(ops[i].op==s->op)return JS_NewString(c,ops[i].name);return JS_UNDEFINED;
    case V_SMOOTH:return JS_NewBool(c,s->smooth&1);case V_QUALITY:return JS_NewString(c,s->smooth&4?"high":s->smooth&2?"medium":"low");case V_DIR:return JS_NewString(c,s->rtl?"rtl":"ltr");case V_SHADOW:return color_text(c,s->shadow);
    case V_FILL:return JS_IsUndefined(s->fill_with)?color_text(c,s->fill):JS_DupValue(c,s->fill_with);case V_STROKE:return JS_IsUndefined(s->stroke_with)?color_text(c,s->stroke):JS_DupValue(c,s->stroke_with);
    case V_SPACING:{char b[32];snprintf(b,sizeof(b),"%gpx",(double)s->spacing);return JS_NewString(c,b);}
    case V_FILTER:return JS_NewString(c,s->filter?s->filter:"none");
    case V_FONT:{const css_style_t *f=&s->font->style;char b[600],w[16]="";if(f->font_weight!=400)snprintf(w,sizeof(w),f->font_weight==700?"bold ":"%d ",f->font_weight);snprintf(b,sizeof(b),"%s%s%s%gpx %.500s",f->font_style?"italic ":"",f->font_caps?"small-caps ":"",w,(double)f->font_size,f->font_family?f->font_family:"sans-serif");return JS_NewString(c,b);}
    default:return JS_UNDEFINED;
    }
}
static int word(const char *const *list,const char *t){for(int i=0;list[i];i++)if(!strcmp(list[i],t))return i;return -1;}
static JSValue set(JSContext *c,JSValueConst self,JSValueConst v,int what){
    ME;state_t *s=S;double d=0;
    if(what<=V_SY){if(JS_ToFloat64(c,&d,v))return JS_EXCEPTION;if(!isfinite(d))return JS_UNDEFINED;switch(what){case V_ALPHA:if(d>=0&&d<=1)s->alpha=(float)d;break;case V_WIDTH:if(d>0)s->width=(float)d;break;case V_MITER:if(d>0)s->miter=(float)d;break;case V_DASH:s->dash_offset=(float)d;break;case V_BLUR:if(d>=0)s->blur=(float)d;break;case V_SX:s->sx=(float)d;break;default:s->sy=(float)d;break;}return JS_UNDEFINED;}
    if(what==V_SMOOTH){s->smooth=(uint8_t)((s->smooth&~1)|(JS_ToBool(c,v)>0));return JS_UNDEFINED;}
    if((what==V_FILL||what==V_STROKE)&&JS_GetOpaque(v,paint_class)){JSValue *at=what==V_FILL?&s->fill_with:&s->stroke_with;JS_FreeValue(c,*at);*at=JS_DupValue(c,v);return JS_UNDEFINED;}
    size_t k;const char *t=web_str(c,v,&k);if(!t)return JS_EXCEPTION;
    int i;
    switch(what){
    case V_CAP:if((i=word(caps,t))>=0)s->cap=(uint8_t)i;break;
    case V_JOIN:if((i=word(joins,t))>=0)s->join=(uint8_t)i;break;
    case V_ALIGN:if((i=word(aligns,t))>=0)s->align=(uint8_t)i;break;
    case V_BASE:if((i=word(bases,t))>=0)s->baseline=(uint8_t)i;break;
    case V_OP:for(size_t j=0;j<sizeof(ops)/sizeof(*ops);j++)if(!strcmp(ops[j].name,t))s->op=ops[j].op;break;
    case V_QUALITY:s->smooth=(uint8_t)((s->smooth&1)|(!strcmp(t,"high")?4:!strcmp(t,"medium")?2:0));break;
    case V_DIR:if(!strcmp(t,"rtl"))s->rtl=1;else if(!strcmp(t,"ltr")||!strcmp(t,"inherit"))s->rtl=0;break;
    case V_FONT:{const font_t *f=font_get(x,t);if(f)s->font=f;break;}
    case V_SPACING:{css_len_t l;css_env_t e={.em=s->font->style.font_size,.rem=16};if(css_parse_length(t,k,&e,&l))s->spacing=css_len(&l,0);break;}
    case V_FILTER:if(!strcmp(t,"none")||css_supports("filter",6,t,k)){free(s->filter);s->filter=strcmp(t,"none")?strdup(t):NULL;}break;
    default:{css_env_t e={.current=0xff000000u};css_color_t o;if(!css_parse_color(t,k,&e,&o))break;if(what==V_SHADOW)s->shadow=o;else if(what==V_FILL){s->fill=o;JS_FreeValue(c,s->fill_with);s->fill_with=JS_UNDEFINED;}else{s->stroke=o;JS_FreeValue(c,s->stroke_with);s->stroke_with=JS_UNDEFINED;}}
    }
    JS_FreeCString(c,t);return JS_UNDEFINED;
}
FN(set_dash){
    ME;uint32_t k=0;JSValue l=JS_GetPropertyStr(c,ARG(0),"length");JS_ToUint32(c,&k,l);if(k>1024)k=1024;
    float *d=malloc((k*2+1)*sizeof(*d));if(!d)return JS_UNDEFINED;
    for(uint32_t i=0;i<k;i++){JSValue v=JS_GetPropertyUint32(c,a[0],i);double q=web_num(c,v,-1);JS_FreeValue(c,v);if(q<0||!isfinite(q)){free(d);return JS_UNDEFINED;}d[i]=(float)q;}
    if(k&1){memcpy(d+k,d,k*sizeof(*d));k*=2;}free(S->dash);S->dash=d;S->dashes=k;return JS_UNDEFINED;
}
FN(get_dash){ME;JSValue r=JS_NewArray(c);for(unsigned i=0;i<S->dashes;i++)JS_SetPropertyUint32(c,r,i,NUM(S->dash[i]));return r;}
/* ---- paths: of a context in pixels, of a Path2D in its own units ---- */
typedef struct { web_path_t *to; const web_matrix_t *m; } into_t;
static int into(JSContext *c,JSValueConst self,into_t *o){canvas_t *x=JS_GetOpaque(self,canvas_class);if(x){*o=(into_t){&x->path,&S->m};return 1;}outline_t *k=JS_GetOpaque(self,path_class);if(k){*o=(into_t){&k->p,NULL};return 1;}JS_ThrowTypeError(c,"Illegal invocation");return 0;}
#define TO into_t o;if(!into(c,self,&o))return JS_EXCEPTION
static void at(const into_t *o,double x,double y,float *px,float *py){double a=x,b=y;if(o->m)web_matrix_point(o->m,x,y,&a,&b);*px=(float)a;*py=(float)b;}
static void append(const into_t *o,const web_path_t *p){ /* a piece made in the units of the script, joined to what is there */
    const float *v=p->v;for(uint32_t i=0;i<p->count;i++){
        float q[6];int k=p->cmd[i]=='Z'?0:p->cmd[i]=='C'?3:p->cmd[i]=='Q'?2:1;for(int j=0;j<k;j++)at(o,v[j*2],v[j*2+1],&q[j*2],&q[j*2+1]);
        v+=k*2;switch(p->cmd[i]){case 'M':if(!i&&o->to->open)web_path_line(o->to,q[0],q[1]);else web_path_move(o->to,q[0],q[1]);break;case 'L':web_path_line(o->to,q[0],q[1]);break;case 'Q':web_path_quad(o->to,q[0],q[1],q[2],q[3]);break;case 'C':web_path_cubic(o->to,q[0],q[1],q[2],q[3],q[4],q[5]);break;default:web_path_close(o->to);break;}
    }
}
static void join(const into_t *o){if(o->to->count&&!o->to->open)web_path_move(o->to,o->to->sx,o->to->sy);} /* an arc after closePath() goes on from where that part began */
FN(begin_path){ME;web_path_clear(&x->path);return JS_UNDEFINED;}
FN(close_path){TO;web_path_close(o.to);return JS_UNDEFINED;}
FN(move_to){TO;TAKE(2);float q[2];at(&o,v[0],v[1],q,q+1);web_path_move(o.to,q[0],q[1]);return JS_UNDEFINED;}
FN(line_to){TO;TAKE(2);float q[2];at(&o,v[0],v[1],q,q+1);web_path_line(o.to,q[0],q[1]);return JS_UNDEFINED;}
FN(quad_to){TO;TAKE(4);float q[4];at(&o,v[0],v[1],q,q+1);at(&o,v[2],v[3],q+2,q+3);web_path_quad(o.to,q[0],q[1],q[2],q[3]);return JS_UNDEFINED;}
FN(cubic_to){TO;TAKE(6);float q[6];for(int i=0;i<6;i+=2)at(&o,v[i],v[i+1],q+i,q+i+1);web_path_cubic(o.to,q[0],q[1],q[2],q[3],q[4],q[5]);return JS_UNDEFINED;}
FN(rect){TO;TAKE(4);web_path_t p={0};web_path_rect(&p,(float)v[0],(float)v[1],(float)v[2],(float)v[3]);o.to->open=0;into_t k=o;append(&k,&p);float q[2];at(&o,v[0],v[1],q,q+1);web_path_move(o.to,q[0],q[1]);web_path_free(&p);return JS_UNDEFINED;}
FN(round_rect){TO;TAKE(12);float r[8];for(int i=0;i<8;i++)r[i]=(float)v[4+i];web_path_t p={0};web_path_round_rect(&p,(float)v[0],(float)v[1],(float)v[2],(float)v[3],r);o.to->open=0;append(&o,&p);float q[2];at(&o,v[0],v[1],q,q+1);web_path_move(o.to,q[0],q[1]);web_path_free(&p);return JS_UNDEFINED;} /* x y w h, then x and y of the four corners */
static JSValue arc(JSContext *c,JSValueConst self,int n,JSValueConst *a,int ellipse){
    TO;TAKE(ellipse?7:5);double rx=v[2],ry=ellipse?v[3]:rx,rot=ellipse?v[4]:0,from=v[ellipse?5:3],to=v[ellipse?6:4];int back=JS_ToBool(c,ARG(ellipse?7:5))>0;if(rx<0||ry<0)return web_dom_error(c,"IndexSizeError","The radius is negative");
    web_path_t p={0};web_path_arc(&p,(float)v[0],(float)v[1],(float)rx,(float)ry,(float)rot,(float)from,(float)to,back);join(&o);append(&o,&p);web_path_free(&p);return JS_UNDEFINED;
}
FN(arc_to){
    TO;TAKE(5);if(v[4]<0)return web_dom_error(c,"IndexSizeError","The radius is negative");
    double x0=o.to->x,y0=o.to->y;web_matrix_t back;if(o.m){if(!web_matrix_invert(*o.m,&back))return JS_UNDEFINED;web_matrix_point(&back,x0,y0,&x0,&y0);}
    if(!o.to->open&&!o.to->count){x0=v[0];y0=v[1];}
    double ax=x0-v[0],ay=y0-v[1],bx=v[2]-v[0],by=v[3]-v[1],la=hypot(ax,ay),lb=hypot(bx,by),cross=ax*by-ay*bx;float q[2];
    if(la<1e-9||lb<1e-9||v[4]==0||fabs(cross)<1e-9*la*lb){at(&o,v[0],v[1],q,q+1);web_path_line(o.to,q[0],q[1]);return JS_UNDEFINED;}
    ax/=la;ay/=la;bx/=lb;by/=lb;double half=acos(fmax(-1,fmin(1,ax*bx+ay*by)))/2,d=v[4]/tan(half),h=v[4]/sin(half),mx=ax+bx,my=ay+by,lm=hypot(mx,my),cx=v[0]+mx/lm*h,cy=v[1]+my/lm*h;
    web_path_t p={0};web_path_arc(&p,(float)cx,(float)cy,(float)v[4],(float)v[4],0,(float)atan2(v[1]+ay*d-cy,v[0]+ax*d-cx),(float)atan2(v[1]+by*d-cy,v[0]+bx*d-cx),cross>0);join(&o);append(&o,&p);web_path_free(&p);return JS_UNDEFINED;
}
FN(path_new){ /* (prototype, text or Path2D) */
    (void)self;JSValue r=JS_NewObjectProtoClass(c,ARG(0),path_class);outline_t *k=calloc(1,sizeof(*k));if(!k||JS_IsException(r)){free(k);return r;}
    JS_SetOpaque(r,k);outline_t *from=JS_GetOpaque(ARG(1),path_class);if(from)web_path_add(&k->p,&from->p,NULL);else if(JS_IsString(ARG(1))){size_t z;const char *t=web_str(c,a[1],&z);if(t)web_path_parse(&k->p,t,z);JS_FreeCString(c,t);}
    return r;
}
FN(add_path){outline_t *k=JS_GetOpaque(self,path_class),*from=JS_GetOpaque(ARG(0),path_class);if(!k||!from)return JS_ThrowTypeError(c,"The argument is not a Path2D");double v[6];int has=n>6&&numbers(c,n-1,a+1,6,v);web_matrix_t m=has?(web_matrix_t){v[0],v[1],v[2],v[3],v[4],v[5]}:WEB_IDENTITY;web_path_add(&k->p,&from->p,has?&m:NULL);return JS_UNDEFINED;}
/* ---- drawing ---- */
typedef struct { const web_path_t *path; const web_matrix_t *m; int even_odd; web_brush_t b; const css_style_t *style; const char *text; size_t length; float x,y; web_fonts_t *fonts; } shape_t; /* text NULL: a path */
static void draw_to(const shape_t *q,web_surface_t *to,const web_clip_t *clip,int op){
    if(q->text){web_run_t r={0};web_font_draw(q->fonts,to,clip,q->m,q->style,q->text,q->length,q->x,q->y,&r,&q->b,op);}
    else web_fill_path(to,clip,q->path,q->m,q->even_odd,&q->b,op);
}
static void draw(canvas_t *x,const shape_t *q){
    web_surface_t *to=x->to;const state_t *s=S;if(!to->px)return;
    web_clip_t clip=s->clip?s->clip->c:(web_clip_t){0,0,to->width,to->height,NULL,0};int around=s->op==WEB_OP_COPY||s->op==WEB_OP_IN||s->op==WEB_OP_OUT||s->op==WEB_OP_DEST_IN||s->op==WEB_OP_DEST_ATOP,shadow=s->shadow>>24&&(s->blur>0||s->sx!=0||s->sy!=0);
    if(!around&&!shadow&&!s->filter){draw_to(q,to,&clip,s->op);touched(x);return;}
    float box[4]={0,0,(float)to->width,(float)to->height};
    if(!q->text){if(!web_path_bounds(q->path,q->m,box))memset(box,0,sizeof(box));}
    int grow=(int)ceilf(s->blur*1.5f)+2+(s->filter?64:0),x0=(int)floorf(fmaxf(box[0],-4096)-fabsf(s->sx))-grow,y0=(int)floorf(fmaxf(box[1],-4096)-fabsf(s->sy))-grow,x1=(int)ceilf(fminf(box[2],(float)to->width+4096)+fabsf(s->sx))+grow,y1=(int)ceilf(fminf(box[3],(float)to->height+4096)+fabsf(s->sy))+grow;
    if(x0<-512)x0=-512;
    if(y0<-512)y0=-512;
    if(x1>to->width+512)x1=to->width+512;
    if(y1>to->height+512)y1=to->height+512;
    web_surface_t one;if(x1<=x0||y1<=y0){if(!around)return;x0=y0=0;x1=y1=1;}
    if(!web_surface_init(&one,x1-x0,y1-y0))return;
    one.x=x0;one.y=y0;web_clip_t all={x0,y0,x1,y1,NULL,0};draw_to(q,&one,&all,WEB_OP_OVER);
    if(s->filter){web_arena_t m={0};css_style_t *i=WEB_NEW(&m,css_style_t),*o=WEB_NEW(&m,css_style_t);css_decls_t d={.arena=&m};css_env_t e={.em=10,.rem=16,.arena=&m};if(i&&o){css_style_initial(i);css_style_initial(o);css_parse_declaration(&d,"filter",6,s->filter,strlen(s->filter),0);for(size_t k=0;k<d.count;k++)css_apply(o,d.list[k].prop,&d.list[k].v,i,i,&e);if(o->filter)web_filter(&one,o->filter,1);}free(d.list);web_arena_free(&m);}
    web_surface_t whole={0},*out=to;web_clip_t oc=clip;int op=s->op;
    if(around){if(!web_surface_init(&whole,to->width,to->height)){web_surface_free(&one);return;}out=&whole;oc=(web_clip_t){0,0,to->width,to->height,NULL,0};op=WEB_OP_OVER;}
    if(shadow){
        web_surface_t k;if(web_surface_init(&k,one.width,one.height)){
            uint32_t sc=s->shadow;for(int i=0;i<one.width*one.height;i++){uint32_t t=(one.px[i]>>24)*(sc>>24);t=(t+128+((t+128)>>8))>>8;k.px[i]=web_premultiply(t<<24|(sc&0xffffff));}
            if(s->blur>0)web_blur(&k,s->blur/2,s->blur/2);
            web_fill_surface(out,&oc,x0+(int)lrintf(s->sx),y0+(int)lrintf(s->sy),&k,1,op);web_surface_free(&k);
        }
    }
    web_fill_surface(out,&oc,x0,y0,&one,1,op);if(around){web_fill_surface(to,&clip,0,0,&whole,1,s->op);web_surface_free(&whole);}
    web_surface_free(&one);touched(x);
}
static int brush(JSContext *c,canvas_t *x,int stroke,web_brush_t *b,uint32_t *table){ /* 0: nothing to draw with */
    (void)c;const state_t *s=S;const paint_t *k=JS_GetOpaque(stroke?s->stroke_with:s->fill_with,paint_class);
    if(!k){*b=web_brush_color(stroke?s->stroke:s->fill);b->alpha=s->alpha;return 1;}
    web_matrix_t inv;if(!web_matrix_invert(k->image?web_matrix_mul(s->m,k->m):s->m,&inv))return 0;
    *b=(web_brush_t){.type=(uint8_t)k->type,.alpha=s->alpha,.to_brush=inv,.straight=1};memcpy(b->v,k->v,sizeof(b->v));
    if(k->image){b->image=k->image;b->tile_x=(uint8_t)k->tx;b->tile_y=(uint8_t)k->ty;b->pixelated=!(s->smooth&1);if(k->tainted)x->tainted=1;return 1;}
    if(!k->count||(k->type==WEB_BRUSH_LINEAR&&k->v[0]==k->v[2]&&k->v[1]==k->v[3]))return 0;
    web_brush_stops(b,table,k->stops,(unsigned)k->count);return 1;
}
static const web_matrix_t same=WEB_IDENTITY;
static void fill_path(JSContext *c,canvas_t *x,const web_path_t *p,const web_matrix_t *m,int eo,int stroke){uint32_t *table=malloc(WEB_TABLE_SIZE*sizeof(*table));shape_t q={.path=p,.m=m,.even_odd=eo};if(table&&brush(c,x,stroke,&q.b,table))draw(x,&q);free(table);}
static void stroke_path(JSContext *c,canvas_t *x,const web_path_t *p,const web_matrix_t *m){ /* m: from the path to the units of the script */
    const state_t *s=S;web_path_t own={0},line={0};const web_path_t *from=p;if(m){web_path_add(&own,p,m);from=&own;}
    web_stroke_t k={.width=s->width,.miter=s->miter,.cap=s->cap,.join=s->join,.dash=s->dash,.dash_count=s->dashes,.dash_offset=s->dash_offset};web_path_stroke(from,&k,web_matrix_scale(&s->m),&line);
    fill_path(c,x,&line,&s->m,0,1);web_path_free(&own);web_path_free(&line);
}
static const web_path_t *chosen(canvas_t *x,int *n,JSValueConst **a,const web_matrix_t **m){outline_t *k=*n?JS_GetOpaque(**a,path_class):NULL;if(k){--*n;++*a;*m=&S->m;return &k->p;}*m=&same;return &x->path;}
static int odd(JSContext *c,int n,JSValueConst *a){if(!n)return 0;const char *t=JS_ToCString(c,*a);int o=t&&!strcmp(t,"evenodd");JS_FreeCString(c,t);return o;}
FN(fill){ME;const web_matrix_t *m;const web_path_t *p=chosen(x,&n,&a,&m);fill_path(c,x,p,m,odd(c,n,a),0);return JS_UNDEFINED;}
FN(stroke){ME;const web_matrix_t *m;const web_path_t *p=chosen(x,&n,&a,&m);web_matrix_t inv;if(m==&S->m)stroke_path(c,x,p,NULL);else if(web_matrix_invert(S->m,&inv))stroke_path(c,x,p,&inv);return JS_UNDEFINED;}
FN(clip){
    ME;const web_matrix_t *m;const web_path_t *p=chosen(x,&n,&a,&m);int eo=odd(c,n,a);clip_t *k=calloc(1,sizeof(*k));if(!k)return JS_UNDEFINED;
    k->refs=1;k->c=web_clip_path(S->clip?S->clip->c:(web_clip_t){0,0,x->to->width,x->to->height,NULL,0},p,m,eo,&k->mask);clip_drop(S->clip);S->clip=k;return JS_UNDEFINED;
}
FN(in_path){ME;const web_matrix_t *m;const web_path_t *p=chosen(x,&n,&a,&m);double v[2];if(!numbers(c,n,a,2,v))return JS_FALSE;return JS_NewBool(c,web_path_contains(p,m,(float)v[0],(float)v[1],odd(c,n-2,a+2)));}
FN(in_stroke){
    ME;const web_matrix_t *m;const web_path_t *p=chosen(x,&n,&a,&m);double v[2];if(!numbers(c,n,a,2,v))return JS_FALSE;
    web_path_t own={0},line={0};web_matrix_t inv;if(m!=&S->m){if(!web_matrix_invert(S->m,&inv))return JS_FALSE;web_path_add(&own,p,&inv);p=&own;}
    web_stroke_t k={.width=S->width,.miter=S->miter,.cap=S->cap,.join=S->join,.dash=S->dash,.dash_count=S->dashes,.dash_offset=S->dash_offset};web_path_stroke(p,&k,web_matrix_scale(&S->m),&line);int in=web_path_contains(&line,&S->m,(float)v[0],(float)v[1],0);web_path_free(&own);web_path_free(&line);return JS_NewBool(c,in);
}
static JSValue some_rect(JSContext *c,JSValueConst self,int n,JSValueConst *a,int what){ /* 0 fill, 1 stroke, 2 clear */
    ME;TAKE(4);web_path_t p={0};if(what!=1&&(v[2]==0||v[3]==0))return JS_UNDEFINED;
    web_path_rect(&p,(float)v[0],(float)v[1],(float)v[2],(float)v[3]);
    if(what==0)fill_path(c,x,&p,&S->m,0,0);else if(what==1)stroke_path(c,x,&p,NULL);
    else if(x->to->px){web_clip_t k=S->clip?S->clip->c:(web_clip_t){0,0,x->to->width,x->to->height,NULL,0};web_brush_t b=web_brush_color(x->opaque?0xff000000u:0xffffffffu);web_fill_path(x->to,&k,&p,&S->m,0,&b,x->opaque?WEB_OP_OVER:WEB_OP_DEST_OUT);touched(x);}
    web_path_free(&p);return JS_UNDEFINED;
}
/* ---- text ---- */
static char *line_of(JSContext *c,JSValueConst v,size_t *n){const char *t=web_str(c,v,n);if(!t)return NULL;char *o=malloc(*n+1);if(o){memcpy(o,t,*n);o[*n]=0;for(size_t i=0;i<*n;i++)if(o[i]=='\n'||o[i]=='\t'||o[i]=='\r'||o[i]=='\f'||o[i]=='\v')o[i]=' ';}JS_FreeCString(c,t);return o;}
static float text_width(canvas_t *x,const css_style_t *s,const char *t,size_t n){size_t k=0;for(size_t i=0;i<n;i++)if(((unsigned char)t[i]&0xc0)!=0x80)k++;return web_font_width(x->page->fonts,s,t,n)+(float)k*s->letter_spacing;}
static float left_of(const state_t *s,float w){switch(s->align){case 1:return s->rtl?0:-w;case 3:return -w;case 4:return -w/2;case 2:return 0;default:return s->rtl?-w:0;}}
static float base_of(const state_t *s,float up,float down){switch(s->baseline){case 1:return up;case 2:return up*0.8f;case 3:return (up-down)/2;case 4:case 5:return -down;default:return 0;}}
static JSValue some_text(JSContext *c,JSValueConst self,int n,JSValueConst *a,int stroke){
    ME;double v[2],most=-1;if(!numbers(c,n-1,a+1,2,v))return JS_UNDEFINED;
    if(n>3&&!JS_IsUndefined(a[3])){most=web_num(c,a[3],0);if(most<=0)return JS_UNDEFINED;}
    size_t k;char *t=line_of(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    css_style_t s=S->font->style;s.letter_spacing=S->spacing;float up,down,line,xh,w=text_width(x,&s,t,k);web_font_metrics(x->page->fonts,&s,&up,&down,&line,&xh);
    double squeeze=most>0&&(double)w>most?most/(double)w:1;web_matrix_t m=squeeze<1?web_matrix_mul(S->m,(web_matrix_t){squeeze,0,0,1,v[0]*(1-squeeze),0}):S->m;float px=(float)v[0]+left_of(S,w),py=(float)v[1]+base_of(S,up,down);
    if(stroke){web_path_t p={0};web_run_t r={0};web_font_path(x->page->fonts,&s,t,k,px,py,&r,&p);web_matrix_t keep=S->m;S->m=m;stroke_path(c,x,&p,NULL);S->m=keep;web_path_free(&p);}
    else{uint32_t *table=malloc(WEB_TABLE_SIZE*sizeof(*table));shape_t q={.m=&m,.style=&s,.text=t,.length=k,.x=px,.y=py,.fonts=x->page->fonts};if(table&&brush(c,x,0,&q.b,table))draw(x,&q);free(table);}
    free(t);return JS_UNDEFINED;
}
FN(measure){ /* -> width, left, right, ascent, descent of the letters, ascent, descent of the font, x height */
    ME;size_t k;char *t=line_of(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    css_style_t s=S->font->style;s.letter_spacing=S->spacing;float up,down,line,xh,w=text_width(x,&s,t,k),box[4];web_font_metrics(x->page->fonts,&s,&up,&down,&line,&xh);float l=left_of(S,w),b=base_of(S,up,down);
    web_font_box(x->page->fonts,&s,t,k,box);for(int i=0;i<4;i++)box[i]+=i&1?b:l;
    free(t);double v[8]={w,-box[0],box[2],-box[1],box[3],up-b,down+b,xh};JSValue o=JS_NewArray(c);for(uint32_t i=0;i<8;i++)JS_SetPropertyUint32(c,o,i,NUM(v[i]));return o;
}
/* ---- pictures ---- */
web_image_t *web_canvas_source(JSContext *c,web_page_t *p,JSValueConst v,web_image_t *hold,int *bad){ /* an element or a context; NULL: nothing there. bad: what the page may not read */
    canvas_t *o=JS_GetOpaque(v,canvas_class);web_surface_t *s=NULL;*bad=0;(void)c;
    web_node_t *k=web_node_of(v);web_extra_t *e=web_extra_of(k);
    if(o){if(o->node&&!web_page_alive(o->page))return NULL;fresh(o,0);s=o->to;*bad=o->tainted;}
    else if(k&&web_is(k,LXB_TAG_CANVAS)){s=e?e->canvas:NULL;if(s&&s->px&&e->gl&&e->gl->drawn)web_gl_show(e->gl,s->px,s->width,s->height,s->stride,0);}
    else if(k&&web_is(k,LXB_TAG_VIDEO)){if(!e||!e->video)return NULL;s=web_video_whole(e->video);*bad=!web_video_readable(e->video);}
    else if(k){
        const char *url=web_img_url(p,k);web_picture_t *q=p->pictures;while(q&&url&&strcmp(q->url,url))q=q->next;
        if(!url||!q||q->state!=1)return NULL;
        *bad=!q->readable;if(q->image)return q->image;
        float w=0,h=0,r=0;web_svg_size(q->svg,&w,&h,&r);if(w<=0)w=h>0&&r>0?h*r:300;if(h<=0)h=r>0?w/r:150;
        if(!q->drawn||q->drawn_w!=(int)w||q->drawn_h!=(int)h){if(q->drawn){web_image_free(q->drawn);free(q->drawn);}q->drawn=web_svg_render(q->svg,p->fonts,(int)w,(int)h);q->drawn_w=(int)w;q->drawn_h=(int)h;}
        return q->drawn;
    }
    if(!s||!s->px||s->stride!=s->width)return NULL;
    *hold=(web_image_t){.width=s->width,.height=s->height,.px=s->px};return hold;
}
/* ---- for webgl.c ---- */
int web_canvas_gl(JSContext *c,JSValueConst v,web_gl_t *g){ /* this canvas shows g */
    canvas_t *x=canvas_of(c,v);if(!x||x->gl)return 0;
    x->gl=g;g->refs++;if(x->node){web_extra_t *e=web_extra(x->node);if(e&&!e->gl){e->gl=g;g->refs++;}}
    return 1;
}
int web_canvas_ready(JSContext *c,JSValueConst v,int drawing){canvas_t *x=canvas_of(c,v);if(!x)return 0;if(drawing)touched(x);return 1;}
static web_image_t *copy_image(const web_image_t *i){web_image_t *o=calloc(1,sizeof(*o));size_t n=(size_t)i->width*(size_t)i->height*4;if(!o||!(o->px=malloc(n+4))){free(o);return NULL;}memcpy(o->px,i->px,n);o->width=i->width;o->height=i->height;return o;}
static void hold_done(web_image_t *h){if(h->half){web_image_free(h->half);free(h->half);}}
FN(image_size){WEB_SCRIPT(c);web_image_t h={0};int bad;web_image_t *i=web_canvas_source(c,p,ARG(0),&h,&bad);if(!i)return JS_NULL;JSValue r=JS_NewArray(c);JS_SetPropertyUint32(c,r,0,JS_NewInt32(c,i->width));JS_SetPropertyUint32(c,r,1,JS_NewInt32(c,i->height));return r;}
FN(draw_image){
    ME;web_image_t h={0},*i;int bad;if(!(i=web_canvas_source(c,x->page,ARG(0),&h,&bad)))return JS_UNDEFINED;
    double v[8],sx=0,sy=0,sw=i->width,sh=i->height,dx,dy,dw=sw,dh=sh;int k=n-1>=8?8:n-1>=4?4:2;if(!numbers(c,n-1,a+1,k,v))return JS_UNDEFINED;
    if(k==8){sx=v[0];sy=v[1];sw=v[2];sh=v[3];dx=v[4];dy=v[5];dw=v[6];dh=v[7];}else{dx=v[0];dy=v[1];if(k==4){dw=v[2];dh=v[3];}}
    if(sw==0||sh==0)return JS_UNDEFINED;
    if(sw<0){sx+=sw;sw=-sw;}if(sh<0){sy+=sh;sh=-sh;}
    /* What lies outside of the picture is not drawn. */
    double fx=dw/sw,fy=dh/sh;if(sx<0){dx-=sx*fx;dw+=sx*fx;sw+=sx;sx=0;}if(sy<0){dy-=sy*fy;dh+=sy*fy;sh+=sy;sy=0;}if(sx+sw>i->width){double d=sx+sw-i->width;sw-=d;dw-=d*fx;}if(sy+sh>i->height){double d=sy+sh-i->height;sh-=d;dh-=d*fy;}
    web_matrix_t inv;if(sw<=0||sh<=0||dw==0||dh==0||!web_matrix_invert(web_matrix_mul(S->m,(web_matrix_t){dw/sw,0,0,dh/sh,dx-sx*dw/sw,dy-sy*dh/sh}),&inv)){hold_done(&h);return JS_UNDEFINED;}
    web_image_t *own=i->px==x->to->px?copy_image(i):NULL;if(own)i=own; /* onto itself */
    if(bad)x->tainted=1;
    web_path_t p={0};web_path_rect(&p,(float)dx,(float)dy,(float)dw,(float)dh);shape_t q={.path=&p,.m=&S->m,.b={.type=WEB_BRUSH_IMAGE,.alpha=S->alpha,.to_brush=inv,.image=i,.tile_x=WEB_TILE_CLAMP,.tile_y=WEB_TILE_CLAMP,.pixelated=!(S->smooth&1)}};draw(x,&q);web_path_free(&p);
    hold_done(&h);if(own){web_image_free(own);free(own);}return JS_UNDEFINED;
}
FN(gradient){ /* (prototype, type 1 linear 2 radial 3 conic, numbers) */
    (void)self;int32_t type=0;JS_ToInt32(c,&type,ARG(1));double v[6]={0};int k=type==1?4:type==2?6:3;if(!numbers(c,n-2,a+2,k,v))return JS_ThrowTypeError(c,"The numbers of a gradient must be finite");
    if(type==2&&(v[2]<0||v[5]<0))return web_dom_error(c,"IndexSizeError","The radius is negative");
    JSValue r=JS_NewObjectProtoClass(c,ARG(0),paint_class);paint_t *o=calloc(1,sizeof(*o));if(!o||JS_IsException(r)){free(o);return r;}
    o->type=type==1?WEB_BRUSH_LINEAR:type==2?WEB_BRUSH_RADIAL:WEB_BRUSH_CONIC;for(int i=0;i<k;i++)o->v[i]=(float)v[i];if(type==3)o->v[2]=(float)(v[2]+PI/2);o->m=WEB_IDENTITY;JS_SetOpaque(r,o);return r; /* of a cone in CSS the start is at the top */
}
FN(add_stop){
    paint_t *k=JS_GetOpaque(self,paint_class);if(!k)return JS_ThrowTypeError(c,"Illegal invocation");double t=web_num(c,ARG(0),NAN);if(!(t>=0&&t<=1))return web_dom_error(c,"IndexSizeError","The offset is not between 0 and 1");
    size_t z;const char *s=web_str(c,ARG(1),&z);if(!s)return JS_EXCEPTION;css_env_t e={.current=0xff000000u};css_color_t o;int ok=css_parse_color(s,z,&e,&o);if(!ok){JSValue r=web_dom_error(c,"SyntaxError","'%.60s' is not a color",s);JS_FreeCString(c,s);return r;}JS_FreeCString(c,s);
    if(WEB_GROW(k->stops,k->capacity,k->count+1))return JS_ThrowOutOfMemory(c);
    size_t i=k->count++;while(i&&(double)k->stops[i-1].at>t){k->stops[i]=k->stops[i-1];i--;}
    k->stops[i]=(web_stop_t){(float)t,o};return JS_UNDEFINED;
}
FN(pattern){ /* (prototype, source, repeat) */
    WEB_SCRIPT(c);web_image_t h={0};int bad;web_image_t *i=web_canvas_source(c,p,ARG(1),&h,&bad);if(!i)return JS_NULL;
    const char *t=JS_ToCString(c,ARG(2));int tx=1,ty=1;if(t&&!strcmp(t,"repeat-x"))ty=0;else if(t&&!strcmp(t,"repeat-y"))tx=0;else if(t&&!strcmp(t,"no-repeat"))tx=ty=0;else if(t&&*t&&strcmp(t,"repeat")&&strcmp(t,"null")){JS_FreeCString(c,t);return web_dom_error(c,"SyntaxError","Not a kind of repetition");}JS_FreeCString(c,t);
    JSValue r=JS_NewObjectProtoClass(c,ARG(0),paint_class);paint_t *o=calloc(1,sizeof(*o));if(!o||JS_IsException(r)||!(o->image=copy_image(i))){free(o);return r;}
    o->type=WEB_BRUSH_IMAGE;o->tx=tx?WEB_TILE_REPEAT:WEB_TILE_NONE;o->ty=ty?WEB_TILE_REPEAT:WEB_TILE_NONE;o->m=WEB_IDENTITY;o->tainted=bad;JS_SetOpaque(r,o);return r;
}
FN(pattern_matrix){paint_t *k=JS_GetOpaque(self,paint_class);double v[6];if(k&&numbers(c,n,a,6,v))k->m=(web_matrix_t){v[0],v[1],v[2],v[3],v[4],v[5]};return JS_UNDEFINED;}
/* ---- pixels ---- */
static JSValue no_read(JSContext *c){return web_dom_error(c,"SecurityError","The canvas has a picture of another origin in it");}
static void pixel_out(uint32_t v,uint8_t *o){uint32_t a=v>>24;if(!a){o[0]=o[1]=o[2]=o[3]=0;return;}for(int i=0;i<3;i++){uint32_t k=v>>(16-i*8)&255;o[i]=(uint8_t)(a==255?k:k>=a?255:(k*255+a/2)/a);}o[3]=(uint8_t)a;}
FN(pixels){ /* (x, y, w, h) -> the bytes r g b a */
    ME;if(x->tainted)return no_read(c);fresh(x,0);double v[4];if(!numbers(c,n,a,4,v)||v[2]<1||v[3]<1||v[2]*v[3]>268435456.0)return JS_NULL;
    int px=(int)v[0],py=(int)v[1],w=(int)v[2],h=(int)v[3];size_t z=(size_t)w*(size_t)h*4;uint8_t *o=calloc(1,z);if(!o)return JS_ThrowOutOfMemory(c);
    const web_surface_t *s=x->to;if(s->px)for(int y=0;y<h;y++){int k=y+py;if(k<0||k>=s->height)continue;for(int i=px<0?-px:0;i<w&&i+px<s->width;i++)pixel_out(s->px[(size_t)k*(size_t)s->stride+(size_t)(i+px)],o+((size_t)y*(size_t)w+(size_t)i)*4);}
    JSValue r=web_buffer(c,o,z);free(o);return r;
}
FN(put_pixels){ /* (bytes, w, h, x, y, part: x y w h) */
    ME;size_t z;uint8_t *b=web_bytes(c,ARG(0),&z);double v[8];if(!b||!numbers(c,n-1,a+1,8,v)||!x->to->px)return JS_UNDEFINED;
    int w=(int)v[0],h=(int)v[1],dx=(int)v[2],dy=(int)v[3];double x0=v[4],y0=v[5],x1=v[4]+v[6],y1=v[5]+v[7];if(x1<x0){double t=x0;x0=x1;x1=t;}if(y1<y0){double t=y0;y0=y1;y1=t;}
    if(x0<0)x0=0;if(y0<0)y0=0;if(x1>w)x1=w;if(y1>h)y1=h;
    if(w<1||h<1||z<(size_t)w*(size_t)h*4)return JS_UNDEFINED;
    web_surface_t *s=x->to;for(int y=(int)y0;y<(int)y1;y++){int k=y+dy;if(k<0||k>=s->height)continue;for(int i=(int)x0;i<(int)x1;i++){int j=i+dx;if(j<0||j>=s->width)continue;const uint8_t *q=b+((size_t)y*(size_t)w+(size_t)i)*4;s->px[(size_t)k*(size_t)s->stride+(size_t)j]=web_premultiply((uint32_t)(x->opaque?255:q[3])<<24|(uint32_t)q[0]<<16|(uint32_t)q[1]<<8|q[2]);}}
    touched(x);return JS_UNDEFINED;
}
static void chunk(uint8_t **o,size_t *u,const char *type,const uint8_t *d,size_t n){uint8_t *q=*o+*u;q[0]=(uint8_t)(n>>24);q[1]=(uint8_t)(n>>16);q[2]=(uint8_t)(n>>8);q[3]=(uint8_t)n;memcpy(q+4,type,4);if(n)memcpy(q+8,d,n);uLong k=crc32(0,q+4,(uInt)n+4);q+=8+n;q[0]=(uint8_t)(k>>24);q[1]=(uint8_t)(k>>16);q[2]=(uint8_t)(k>>8);q[3]=(uint8_t)k;*u+=n+12;}
FN(png){
    ME;if(x->tainted)return no_read(c);fresh(x,0);const web_surface_t *s=x->to;if(!s->px)return JS_NULL;
    size_t row=(size_t)s->width*4+1,raw=row*(size_t)s->height;uLong most=compressBound((uLong)raw);uint8_t *b=malloc(raw),*z=malloc(most),*o=malloc(most+128);JSValue r=JS_NULL;
    if(b&&z&&o){
        for(int y=0;y<s->height;y++){uint8_t *q=b+(size_t)y*row;*q++=0;const uint32_t *px=s->px+(size_t)y*(size_t)s->stride;for(int i=0;i<s->width;i++,q+=4)pixel_out(px[i],q);if(y||1){uint8_t *l=b+(size_t)y*row;*l=1;for(size_t i=row-1;i>4;i--)l[i]=(uint8_t)(l[i]-l[i-4]);}}
        if(compress2(z,&most,b,(uLong)raw,4)==Z_OK){
            static const uint8_t sign[8]={0x89,'P','N','G','\r','\n',0x1a,'\n'};uint8_t head[13]={(uint8_t)(s->width>>24),(uint8_t)(s->width>>16),(uint8_t)(s->width>>8),(uint8_t)s->width,(uint8_t)(s->height>>24),(uint8_t)(s->height>>16),(uint8_t)(s->height>>8),(uint8_t)s->height,8,6,0,0,0};
            size_t u=8;memcpy(o,sign,8);chunk(&o,&u,"IHDR",head,13);chunk(&o,&u,"IDAT",z,most);chunk(&o,&u,"IEND",NULL,0);r=web_buffer(c,o,u);
        }
    }
    free(b);free(z);free(o);return r;
}
FN(encoded){ /* (type, quality 0..100) -> the file */
    ME;if(x->tainted)return no_read(c);fresh(x,0);const web_surface_t *s=x->to;if(!s->px)return JS_NULL;
    gd_rgba_t g={(uint32_t)s->width,(uint32_t)s->height,malloc((size_t)s->width*(size_t)s->height*4)};size_t size=0;const char *t=JS_ToCString(c,ARG(0));void *o=NULL;
    if(g.rgba&&t){uint8_t *q=g.rgba;for(int y=0;y<s->height;y++)for(int i=0;i<s->width;i++,q+=4)pixel_out(s->px[(size_t)y*(size_t)s->stride+(size_t)i],q);o=gd_rgba_encode(&g,t,(int)web_num(c,ARG(1),80),&size);}
    JSValue r=!t?JS_EXCEPTION:o?web_buffer(c,o,size):JS_NULL;JS_FreeCString(c,t);free(o);free(g.rgba);return r;
}
FN(canvas_new){ /* (prototype, element or null, width, height, opaque) */
    WEB_SCRIPT(c);int32_t w=0,h=0;JS_ToInt32(c,&w,ARG(2));JS_ToInt32(c,&h,ARG(3));web_node_t *k=web_node_of(ARG(1));web_surface_t *to=NULL;
    if(k){web_extra_t *e=web_extra(k);if(!e)return JS_ThrowOutOfMemory(c);p=k->owner_document->user;if(!e->canvas)e->canvas=calloc(1,sizeof(*e->canvas));to=e->canvas;if(!to)return JS_ThrowOutOfMemory(c);}
    JSValue r=JS_NewObjectProtoClass(c,ARG(0),canvas_class);canvas_t *x=canvas_make(p,to,w,h);if(!x||JS_IsException(r)){JS_FreeValue(c,r);free(x);return JS_ThrowOutOfMemory(c);}
    x->node=k;x->opaque=JS_ToBool(c,ARG(4))>0;if(x->opaque)for(int i=0;i<x->to->stride*x->to->height;i++)x->to->px[i]=0xff000000u;JS_SetOpaque(r,x);if(k)web_page_dirty(p,WEB_DIRTY_BOXES);return r;
}
FN(decode){ /* (prototype, bytes of a file, type) -> a context with the picture, null: it can't be read */
    WEB_SCRIPT(c);size_t z;uint8_t *b=web_bytes(c,ARG(1),&z);if(!b||!z)return JS_NULL;
    web_image_t *i=NULL;size_t q=0;while(q<z&&b[q]<=' ')q++;
    if(q<z&&b[q]=='<'){web_svg_t *g=web_svg_parse((const char *)b,z);if(g){float w=0,h=0,r=0;web_svg_size(g,&w,&h,&r);if(w<=0)w=300;if(h<=0)h=r>0?w/r:150;i=web_svg_render(g,p->fonts,(int)w,(int)h);web_svg_free(g);}}
    else{gd_rgba_t g={0};if(!gd_rgba_decode_limit(b,z,40u*1000u*1000u,&g)&&g.rgba)i=web_image_from_rgba(g.rgba,(int)g.width,(int)g.height);gd_rgba_free(&g);if(i)web_moves_free(web_moves_start(b,z,i,NULL));}
    if(!i)return JS_NULL;
    JSValue r=JS_NewObjectProtoClass(c,ARG(0),canvas_class);canvas_t *x=canvas_make(p,NULL,i->width,i->height);if(x&&!JS_IsException(r)){memcpy(x->own.px,i->px,(size_t)i->width*(size_t)i->height*4);JS_SetOpaque(r,x);}
    web_image_free(i);free(i);return r;
}
FN(tainted){ME;if(n)x->tainted=x->tainted||JS_ToBool(c,a[0])>0;return JS_NewBool(c,x->tainted);}
#define VALUE(name,id) JS_CGETSET_MAGIC_DEF(name,get,set,id)
static const JSCFunctionListEntry context_list[]={
    JS_CFUNC_DEF("save",0,save),JS_CFUNC_DEF("restore",0,restore),JS_CFUNC_DEF("reset",0,reset),JS_CFUNC_DEF("translate",2,translate),JS_CFUNC_DEF("scale",2,scale),JS_CFUNC_DEF("rotate",1,rotate),
    VALUE("globalAlpha",V_ALPHA),VALUE("lineWidth",V_WIDTH),VALUE("miterLimit",V_MITER),VALUE("lineDashOffset",V_DASH),VALUE("shadowBlur",V_BLUR),VALUE("shadowOffsetX",V_SX),VALUE("shadowOffsetY",V_SY),VALUE("lineCap",V_CAP),VALUE("lineJoin",V_JOIN),VALUE("globalCompositeOperation",V_OP),VALUE("imageSmoothingEnabled",V_SMOOTH),VALUE("imageSmoothingQuality",V_QUALITY),
    VALUE("textAlign",V_ALIGN),VALUE("textBaseline",V_BASE),VALUE("direction",V_DIR),VALUE("shadowColor",V_SHADOW),VALUE("fillStyle",V_FILL),VALUE("strokeStyle",V_STROKE),VALUE("font",V_FONT),VALUE("letterSpacing",V_SPACING),VALUE("filter",V_FILTER),
    JS_CFUNC_DEF("setLineDash",1,set_dash),JS_CFUNC_DEF("getLineDash",0,get_dash),JS_CFUNC_DEF("beginPath",0,begin_path),JS_CFUNC_DEF("fill",0,fill),JS_CFUNC_DEF("stroke",0,stroke),JS_CFUNC_DEF("clip",0,clip),JS_CFUNC_DEF("isPointInPath",2,in_path),JS_CFUNC_DEF("isPointInStroke",2,in_stroke),
    JS_CFUNC_MAGIC_DEF("fillRect",4,some_rect,0),JS_CFUNC_MAGIC_DEF("strokeRect",4,some_rect,1),JS_CFUNC_MAGIC_DEF("clearRect",4,some_rect,2),JS_CFUNC_MAGIC_DEF("fillText",3,some_text,0),JS_CFUNC_MAGIC_DEF("strokeText",3,some_text,1)};
static const JSCFunctionListEntry path_list[]={JS_CFUNC_DEF("closePath",0,close_path),JS_CFUNC_DEF("moveTo",2,move_to),JS_CFUNC_DEF("lineTo",2,line_to),JS_CFUNC_DEF("quadraticCurveTo",4,quad_to),JS_CFUNC_DEF("bezierCurveTo",6,cubic_to),JS_CFUNC_DEF("arcTo",5,arc_to),JS_CFUNC_DEF("rect",4,rect),JS_CFUNC_MAGIC_DEF("arc",5,arc,0),JS_CFUNC_MAGIC_DEF("ellipse",7,arc,1)};
/* For js/canvas.js, to be called with a context. */
FN(drawn){ME;int was=x->watched==2;if(was)fresh(x,1);x->watched=1;return JS_NewBool(c,was);} /* since the last call; from now on drawing asks for the next picture */
static const JSCFunctionListEntry inside_list[]={JS_CFUNC_DEF("drawn",0,drawn),JS_CFUNC_MAGIC_DEF("setMatrix",6,matrix,1),JS_CFUNC_MAGIC_DEF("addMatrix",6,matrix,0),JS_CFUNC_DEF("matrix",0,matrix_now),JS_CFUNC_DEF("roundRect",12,round_rect),JS_CFUNC_DEF("measure",1,measure),JS_CFUNC_DEF("draw",3,draw_image),JS_CFUNC_DEF("pixels",4,pixels),JS_CFUNC_DEF("putPixels",9,put_pixels),JS_CFUNC_DEF("encoded",2,encoded),JS_CFUNC_DEF("png",0,png),JS_CFUNC_DEF("size",2,size),JS_CFUNC_DEF("tainted",1,tainted),JS_CFUNC_DEF("addPath",7,add_path),JS_CFUNC_DEF("addStop",2,add_stop),JS_CFUNC_DEF("setPattern",6,pattern_matrix)};
/* ---- shapes of SVG by the text of their path ---- */
static int outline(JSContext *c,JSValueConst v,web_path_t *o){size_t k;const char *t=web_str(c,v,&k);if(!t)return 0;web_path_parse(o,t,k);JS_FreeCString(c,t);return 1;}
FN(path_length){(void)self;web_path_t o={0};if(!outline(c,ARG(0),&o))return JS_EXCEPTION;double d=web_path_length(&o);web_path_free(&o);return NUM(d);}
FN(path_point){ /* (d, distance) -> [x, y] */
    (void)self;web_path_t o={0};if(!outline(c,ARG(0),&o))return JS_EXCEPTION;
    double left=web_num(c,ARG(1),0),x=0,y=0;uint32_t count=0;float *q=web_path_points(&o,NULL,&count);if(count){x=q[0];y=q[1];}
    for(uint32_t i=0;q&&i+3<count;i+=2){const float *k=q+i;if(isnan(k[0])||isnan(k[2]))continue;double dx=k[2]-k[0],dy=k[3]-k[1],d=hypot(dx,dy);if(left<=d){double t=d>0?fmax(left,0)/d:0;x=k[0]+dx*t;y=k[1]+dy*t;break;}left-=d;x=k[2];y=k[3];}
    free(q);web_path_free(&o);JSValue r=JS_NewArray(c);JS_SetPropertyUint32(c,r,0,NUM(x));JS_SetPropertyUint32(c,r,1,NUM(y));return r;
}
FN(path_test){(void)self;web_path_t o={0};if(!outline(c,ARG(0),&o))return JS_EXCEPTION;int in=web_path_contains(&o,NULL,(float)web_num(c,ARG(1),0),(float)web_num(c,ARG(2),0),0);web_path_free(&o);return JS_NewBool(c,in);}
static const JSCFunctionListEntry own[]={JS_CFUNC_DEF("pathLength",1,path_length),JS_CFUNC_DEF("pathPoint",2,path_point),JS_CFUNC_DEF("canvasTest",3,path_test),JS_CFUNC_DEF("canvas",5,canvas_new),JS_CFUNC_DEF("path2d",2,path_new),JS_CFUNC_DEF("gradient",8,gradient),JS_CFUNC_DEF("pattern",3,pattern),JS_CFUNC_DEF("decodeImage",3,decode),JS_CFUNC_DEF("imageSize",1,image_size)};
static void ids(void){JS_NewClassID(&canvas_class);JS_NewClassID(&paint_class);JS_NewClassID(&path_class);}
void web_add_canvas(JSContext *c,JSValue to){
    static pthread_once_t once=PTHREAD_ONCE_INIT;pthread_once(&once,ids);JSRuntime *rt=JS_GetRuntime(c);
    if(!JS_IsRegisteredClass(rt,canvas_class)){JSClassDef x={"CanvasRenderingContext2D",canvas_gone,canvas_mark,NULL,NULL},y={"CanvasGradient",paint_gone,NULL,NULL,NULL},z={"Path2D",path_gone,NULL,NULL,NULL};JS_NewClass(rt,canvas_class,&x);JS_NewClass(rt,paint_class,&y);JS_NewClass(rt,path_class,&z);}
    WEB_LIST(c,to,own);
#define PART(name,list) do{JSValue o=JS_NewObject(c);WEB_LIST(c,o,list);JS_SetPropertyStr(c,to,name,o);}while(0)
    PART("Context",context_list);PART("Path",path_list);PART("Inside",inside_list);
}
