/* The calls of WebGL 1 and 2 for JavaScript over gl/gl.h. Objects of OpenGL
 * are numbers there and instances of one class here. Classes, constants and
 * what only wraps arguments: js/webgl.js. Interface: core.h. */
#include "core.h"
#include "../gl/gl.h"
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum { O_BUFFER, O_TEXTURE, O_RENDER, O_FRAME, O_ARRAY, O_SHADER, O_PROGRAM, O_SAMPLER, O_FEEDBACK, O_PLACE, O_COUNT }; /* the order of the prototypes */
typedef struct { int refs; web_gl_t *g; JSValue canvas,proto[O_COUNT]; struct { JSValue *v; uint32_t count; } all[O_PLACE]; } gl_t; /* all: the instances, until they are deleted */
typedef struct { gl_t *x; uint32_t id; int place; uint32_t link; uint8_t kind,gone; } thing_t; /* place, link: where a uniform is, in which link of the program */
static JSClassID gl_class,thing_class,list_class[3]; /* lists: Float32Array, Int32Array, Uint32Array */
static void let_go(gl_t *x){if(--x->refs)return;web_gl_free(x->g);free(x);}
static void thing_gone(JSRuntime *rt,JSValue v){(void)rt;thing_t *t=JS_GetOpaque(v,thing_class);if(t){let_go(t->x);free(t);}}
static void gl_gone(JSRuntime *rt,JSValue v){
    gl_t *x=JS_GetOpaque(v,gl_class);if(!x)return;
    JS_FreeValueRT(rt,x->canvas);for(int i=0;i<O_COUNT;i++)JS_FreeValueRT(rt,x->proto[i]);
    for(int i=0;i<O_PLACE;i++){for(uint32_t k=0;k<x->all[i].count;k++)JS_FreeValueRT(rt,x->all[i].v[k]);free(x->all[i].v);}
    let_go(x);
}
static void gl_mark(JSRuntime *rt,JSValueConst v,JS_MarkFunc *f){gl_t *x=JS_GetOpaque(v,gl_class);if(!x)return;JS_MarkValue(rt,x->canvas,f);for(int i=0;i<O_COUNT;i++)JS_MarkValue(rt,x->proto[i],f);for(int i=0;i<O_PLACE;i++)for(uint32_t k=0;k<x->all[i].count;k++)JS_MarkValue(rt,x->all[i].v[k],f);}
static gl_t *gl_of_js(JSContext *c,JSValueConst v,int drawing){
    gl_t *x=JS_GetOpaque(v,gl_class);if(!x){JS_ThrowTypeError(c,"Illegal invocation");return NULL;}
    return web_canvas_ready(c,x->canvas,drawing)?x:NULL;
}
#define FN(name) static WEB_FN(name)
#define MFN(name) static JSValue name(MAYBE_UNUSED JSContext *c,MAYBE_UNUSED JSValueConst self,MAYBE_UNUSED int n,MAYBE_UNUSED JSValueConst *a,int magic)
#define ME gl_t *x=gl_of_js(c,self,0);if(!x)return JS_EXCEPTION;web_gl_t *g=x->g;(void)g;if(g->lost)return JS_NULL
#define MEDRAW gl_t *x=gl_of_js(c,self,!g_drawn(self));if(!x)return JS_EXCEPTION;web_gl_t *g=x->g;if(g->lost)return JS_UNDEFINED
#define DONE return JS_UNDEFINED
#define BAD(e) do{gl_fail(g,e);return JS_UNDEFINED;}while(0)
enum { NO_ENUM=0x500, NO_VALUE, NO_OP, NO_MEMORY=0x505 };
static int g_drawn(JSValueConst v){gl_t *x=JS_GetOpaque(v,gl_class);return !x||x->g->frame_draw;} /* nothing to tell to the page */
static int32_t int_of(JSContext *c,JSValueConst v){int32_t i=0;if(JS_VALUE_GET_TAG(v)==JS_TAG_INT)return JS_VALUE_GET_INT(v);if(JS_ToInt32(c,&i,v))JS_FreeValue(c,JS_GetException(c));return i;}
static float float_of(JSContext *c,JSValueConst v){double d=NAN;if(JS_ToFloat64(c,&d,v))JS_FreeValue(c,JS_GetException(c));return (float)d;}
#define I(i) int_of(c,ARG(i))
#define U(i) ((uint32_t)int_of(c,ARG(i)))
#define F(i) float_of(c,ARG(i))
/* ---- objects ---- */
static JSValue thing(JSContext *c,gl_t *x,int kind,uint32_t id){
    thing_t *t=calloc(1,sizeof(*t));JSValue r=JS_NewObjectProtoClass(c,x->proto[kind],thing_class);if(!t||!id||JS_IsException(r)){free(t);JS_FreeValue(c,r);return JS_ThrowOutOfMemory(c);}
    *t=(thing_t){.x=x,.id=id,.kind=(uint8_t)kind};x->refs++;JS_SetOpaque(r,t);if(kind==O_PLACE)return r;
    if(x->all[kind].count<id){JSValue *q=realloc(x->all[kind].v,(id+15)/16*16*sizeof(*q));if(!q){JS_FreeValue(c,r);return JS_ThrowOutOfMemory(c);}x->all[kind].v=q;while(x->all[kind].count<id)q[x->all[kind].count++]=JS_NULL;}
    x->all[kind].v[id-1]=JS_DupValue(c,r);return r;
}
static JSValue same(JSContext *c,gl_t *x,int kind,uint32_t id){return id&&id<=x->all[kind].count?JS_DupValue(c,x->all[kind].v[id-1]):JS_NULL;}
static int taken(JSContext *c,gl_t *x,JSValueConst v,int kind,uint32_t *id){ /* -> 1; null is 0. 0: an error is set; -1: an exception */
    *id=0;if(JS_IsNull(v)||JS_IsUndefined(v))return 1;
    thing_t *t=JS_GetOpaque(v,thing_class);if(!t||t->kind!=kind){JS_ThrowTypeError(c,"The argument is an object of another type");return -1;}
    if(t->x!=x||t->gone){gl_fail(x->g,NO_OP);return 0;}
    *id=t->id;return 1;
}
#define TAKE(i,kind,to) uint32_t to;do{int k_=taken(c,x,ARG(i),kind,&to);if(k_<0)return JS_EXCEPTION;if(!k_)return JS_NULL;}while(0)
#define MUST(i,kind,to) TAKE(i,kind,to);if(!to){gl_fail(g,NO_VALUE);return JS_NULL;}
static gl_names_t *names_of(web_gl_t *g,int kind){gl_names_t *k[]={&g->buffers,&g->textures,&g->renders,&g->frames,&g->arrays,&g->shaders,&g->programs,&g->samplers,&g->feedbacks};return k[kind];}
MFN(create){ME;
    void *o=NULL;switch(magic){
    case O_BUFFER:o=calloc(1,sizeof(gl_buffer_t));break;case O_RENDER:o=calloc(1,sizeof(gl_render_t));break;case O_FRAME:{gl_frame_t *f=calloc(1,sizeof(*f));if(f){f->draw[0]=f->read=0x8ce0;}o=f;break;}
    case O_TEXTURE:{gl_texture_t *t=calloc(1,sizeof(*t));if(t){t->most=1000;t->filter=(gl_filter_t){.min=0x2702,.mag=0x2601,.wrap={0x2901,0x2901,0x2901},.function=0x203,.lod_min=-1000,.lod_max=1000};}o=t;break;}
    case O_SAMPLER:{gl_filter_t *f=calloc(1,sizeof(*f));if(f)*f=(gl_filter_t){.min=0x2702,.mag=0x2601,.wrap={0x2901,0x2901,0x2901},.function=0x203,.lod_min=-1000,.lod_max=1000};o=f;break;}
    case O_ARRAY:{gl_array_t *k=calloc(1,sizeof(*k));if(k)for(int i=0;i<16;i++){k->a[i].size=4;k->a[i].type=0x1406;}o=k;break;}
    case O_SHADER:{uint32_t t=U(0);if(t!=0x8b31&&t!=0x8b30){gl_fail(g,NO_ENUM);return JS_NULL;}gl_source_t *s=calloc(1,sizeof(*s));if(s)s->type=t;o=s;break;}
    case O_PROGRAM:o=calloc(1,sizeof(gl_program_t));break;default:o=calloc(1,4);}
    return thing(c,x,magic,gl_name(names_of(g,magic),o));
}
static void drop(JSContext *c,gl_t *x,int kind,uint32_t id){ /* out of the table: its instance knows it */
    if(!id||id>x->all[kind].count)return;
    JSValue v=x->all[kind].v[id-1];thing_t *t=JS_GetOpaque(v,thing_class);if(t)t->gone=1;x->all[kind].v[id-1]=JS_NULL;JS_FreeValue(c,v);
}
static int in_use(web_gl_t *g,gl_source_t *s){for(uint32_t i=0;i<g->programs.count;i++){gl_program_t *p=g->programs.v[i];if(p&&(p->attached[0]==s||p->attached[1]==s))return 1;}return 0;}
static void source_end(web_gl_t *g,gl_source_t *s){if(!s||!s->gone||in_use(g,s))return;for(uint32_t i=0;i<g->programs.count;i++){gl_program_t *p=g->programs.v[i];if(p&&p->vertex==s)p->vertex=NULL;if(p&&p->pixel==s)p->pixel=NULL;}for(uint32_t i=0;i<g->shaders.count;i++)if(g->shaders.v[i]==s)g->shaders.v[i]=NULL;gl_shader_free(s->s);free(s->source);free(s);}
static void program_end(web_gl_t *g,uint32_t id){gl_program_t *p=gl_of(&g->programs,id);if(!p||!p->gone||g->program==id)return;gl_source_t *v=p->attached[0],*f=p->attached[1];gl_program_free(p);gl_forget(&g->programs,id);source_end(g,v);source_end(g,f);}
MFN(destroy){ME;
    thing_t *t=JS_GetOpaque(ARG(0),thing_class);if(t&&t->x==x&&t->gone)DONE;
    TAKE(0,magic,id);if(!id)DONE;
#define OFF(v) if(v==id)v=0
    void *o=gl_of(names_of(g,magic),id);switch(magic){
    case O_BUFFER:OFF(g->array_buffer);OFF(g->copy_read);OFF(g->copy_write);OFF(g->pack);OFF(g->unpack);OFF(g->uniform_buffer);OFF(g->feedback_buffer);for(int i=0;i<24;i++)OFF(g->uniform_at[i].buffer);for(int i=0;i<4;i++)OFF(g->feedback_at[i].buffer);
        {gl_array_t *k=gl_of(&g->arrays,g->array);if(!k)k=&g->first;OFF(k->elements);for(int i=0;i<16;i++)OFF(k->a[i].buffer);}free(((gl_buffer_t *)o)->data);break;
    case O_TEXTURE:for(int i=0;i<32;i++)for(int k=0;k<4;k++)OFF(g->units[i][k]);for(int f=0;f<6;f++)for(int l=0;l<GL_LEVELS;l++)gl_image_free(&((gl_texture_t *)o)->level[f][l]);__attribute__((fallthrough));
    case O_RENDER:if(magic==O_RENDER){OFF(g->render);gl_image_free(&((gl_render_t *)o)->image);}
        for(int w=0;w<2;w++){gl_frame_t *f=gl_of(&g->frames,w?g->frame_read:g->frame_draw);if(f)for(int i=0;i<10;i++){gl_attach_t *k=i<8?&f->color[i]:i==8?&f->depth:&f->stencil;if(k->id==id&&k->kind==(magic==O_TEXTURE?1:2))*k=(gl_attach_t){0};}}break;
    case O_FRAME:OFF(g->frame_draw);OFF(g->frame_read);break;case O_ARRAY:OFF(g->array);break;case O_SAMPLER:for(int i=0;i<32;i++)OFF(g->unit_sampler[i]);break;case O_FEEDBACK:OFF(g->feedback);break;
    case O_SHADER:((gl_source_t *)o)->gone=1;drop(c,x,magic,id);source_end(g,o);DONE;case O_PROGRAM:((gl_program_t *)o)->gone=1;if(g->program!=id)drop(c,x,magic,id);program_end(g,id);DONE;default:break;}
#undef OFF
    free(o);gl_forget(names_of(g,magic),id);drop(c,x,magic,id);DONE;
}
MFN(is){ME;thing_t *t=JS_GetOpaque(ARG(0),thing_class);return JS_NewBool(c,t&&t->x==x&&t->kind==magic&&!t->gone&&(t->place||magic==O_SHADER||magic==O_PROGRAM));} /* place: was bound once */
#define BOUND(i) do{thing_t *b_=JS_GetOpaque(ARG(i),thing_class);if(b_)b_->place=1;}while(0)
/* ---- buffers ---- */
static uint32_t *buffer_at(web_gl_t *g,uint32_t t){
    if(t==0x8892)return &g->array_buffer;
    if(t==0x8893){gl_array_t *k=gl_of(&g->arrays,g->array);return &(k?k:&g->first)->elements;}
    if(g->version>1)switch(t){case 0x8f36:return &g->copy_read;case 0x8f37:return &g->copy_write;case 0x88eb:return &g->pack;case 0x88ec:return &g->unpack;case 0x8a11:return &g->uniform_buffer;case 0x8c8e:return &g->feedback_buffer;}
    gl_fail(g,NO_ENUM);return NULL;
}
static gl_buffer_t *buffer_of(web_gl_t *g,uint32_t t){uint32_t *at=buffer_at(g,t);if(!at)return NULL;gl_buffer_t *b=gl_of(&g->buffers,*at);if(!b)gl_fail(g,NO_OP);return b;}
static uint8_t *view(JSContext *c,JSValueConst v,JSValueConst from,JSValueConst length,size_t *n){ /* the bytes of a view, from and length count its elements */
    uint8_t *b=web_bytes(c,v,n);if(!b)return NULL;
    double f=web_num(c,from,0),l=web_num(c,length,0);if(f<=0&&l<=0)return b;
    JSValue s=JS_GetPropertyStr(c,v,"BYTES_PER_ELEMENT");size_t z=(size_t)web_num(c,s,1);JS_FreeValue(c,s);if(!z)z=1;
    if(f*(double)z>(double)*n||(l>0&&(f+l)*(double)z>(double)*n)){*n=SIZE_MAX;return b;}
    b+=(size_t)f*z;*n=l>0?(size_t)l*z:*n-(size_t)f*z;return b;
}
FN(bind_buffer){ME;uint32_t t=U(0);TAKE(1,O_BUFFER,id);uint32_t *at=buffer_at(g,t);if(!at)DONE;gl_buffer_t *b=gl_of(&g->buffers,id);if(b){if(b->target&&(b->target==0x8893)!=(t==0x8893)&&t!=0x8f36&&t!=0x8f37)BAD(NO_OP);if(!b->target&&t!=0x8f36&&t!=0x8f37)b->target=t;}BOUND(1);*at=id;DONE;}
FN(buffer_data){ME;
    gl_buffer_t *b=buffer_of(g,U(0));if(!b)DONE;size_t z=0;const uint8_t *s=NULL;if(JS_IsNumber(ARG(1))){double v=web_num(c,ARG(1),0);if(v<0)BAD(NO_VALUE);z=(size_t)v;}else if(JS_IsNull(ARG(1))||JS_IsUndefined(ARG(1)))BAD(NO_VALUE);else{s=view(c,ARG(1),ARG(3),ARG(4),&z);if(!s&&z)return JS_ThrowTypeError(c,"The data is a buffer or a view");if(z==SIZE_MAX)BAD(NO_VALUE);}
    if(z>1u<<30)BAD(NO_MEMORY);
    uint8_t *d=calloc(1,z+16);if(!d)BAD(NO_MEMORY);
    if(s)memcpy(d,s,z);
    free(b->data);b->data=d;b->size=z;b->usage=U(2);DONE;
}
FN(buffer_sub){ME;gl_buffer_t *b=buffer_of(g,U(0));if(!b)DONE;double at=web_num(c,ARG(1),0);size_t z;const uint8_t *s=view(c,ARG(2),ARG(3),ARG(4),&z);if(!s)DONE;if(at<0||z==SIZE_MAX||at+(double)z>(double)b->size)BAD(NO_VALUE);memcpy(b->data+(size_t)at,s,z);DONE;}
FN(buffer_get){ME;gl_buffer_t *b=buffer_of(g,U(0));if(!b)DONE;double at=web_num(c,ARG(1),0);size_t z;uint8_t *s=view(c,ARG(2),ARG(3),ARG(4),&z);if(!s)DONE;if(at<0||z==SIZE_MAX||at+(double)z>(double)b->size)BAD(NO_VALUE);memcpy(s,b->data+(size_t)at,z);DONE;}
FN(buffer_copy){ME;gl_buffer_t *r=buffer_of(g,U(0)),*w=buffer_of(g,U(1));if(!r||!w)DONE;double from=web_num(c,ARG(2),0),to=web_num(c,ARG(3),0),z=web_num(c,ARG(4),0);if(from<0||to<0||z<0||from+z>(double)r->size||to+z>(double)w->size||(r==w&&fabs(from-to)<z))BAD(NO_VALUE);memcpy(w->data+(size_t)to,r->data+(size_t)from,(size_t)z);DONE;}
FN(buffer_param){ME;gl_buffer_t *b=buffer_of(g,U(0));uint32_t k=U(1);if(!b)return JS_NULL;if(k==0x8764)return JS_NewInt64(c,(int64_t)b->size);if(k==0x8765)return JS_NewUint32(c,b->usage);gl_fail(g,NO_ENUM);return JS_NULL;}
MFN(bind_part){ME;uint32_t t=U(0),i=U(1);TAKE(2,O_BUFFER,id);if(t!=0x8a11&&t!=0x8c8e)BAD(NO_ENUM);if(i>=(t==0x8a11?24u:4u))BAD(NO_VALUE);*buffer_at(g,t)=id;BOUND(2);
    gl_buffer_t *b=gl_of(&g->buffers,id);size_t from=0,z=0;if(magic){from=(size_t)web_num(c,ARG(3),0);z=(size_t)web_num(c,ARG(4),0);if(b&&(!z||from%(t==0x8a11?256:4)))BAD(NO_VALUE);}
    if(t==0x8a11){g->uniform_at[i].buffer=id;g->uniform_at[i].offset=from;g->uniform_at[i].size=z;}else{g->feedback_at[i].buffer=id;g->feedback_at[i].offset=from;g->feedback_at[i].size=z;}DONE;}
/* ---- vertices ---- */
static gl_array_t *array_of(web_gl_t *g){gl_array_t *k=gl_of(&g->arrays,g->array);return k?k:&g->first;}
FN(bind_array){ME;TAKE(0,O_ARRAY,id);g->array=id;BOUND(0);DONE;}
MFN(attrib_on){ME;uint32_t i=U(0);if(i>15)BAD(NO_VALUE);array_of(g)->a[i].on=(uint8_t)magic;DONE;}
MFN(attrib_pointer){ME;
    uint32_t i=U(0),t=U(2);int size=I(1),normal=magic?0:JS_ToBool(c,ARG(3))>0,stride=I(4-magic);double at=web_num(c,ARG(5-magic),0);if(i>15||size<1||size>4||stride<0||stride>255||at<0)BAD(NO_VALUE);
    int bytes=t==0x1400||t==0x1401?1:t==0x1402||t==0x1403||t==0x140b?2:4;if(!((t>=0x1400&&t<=0x1406)||t==0x140b||t==0x8d9f||t==0x8368)||(magic&&t>0x1405)||(g->version<2&&(t==0x1404||t==0x1405||t>0x1406)))BAD(NO_ENUM);
    if((int64_t)at%bytes||stride%bytes||(!g->array_buffer&&at>0))BAD(NO_OP);
    gl_attribute_t *k=&array_of(g)->a[i];k->size=(uint8_t)size;k->type=t;k->normal=(uint8_t)normal;k->whole=(uint8_t)magic;k->stride=stride;k->offset=(size_t)at;k->buffer=g->array_buffer;DONE;
}
FN(attrib_divisor){ME;uint32_t i=U(0);if(i>15)BAD(NO_VALUE);array_of(g)->a[i].divisor=U(1);DONE;}
static const float *floats(JSContext *c,JSValueConst v,int whole,size_t *n,float **own,JSValueConst from,JSValueConst length){ /* whole: 0 floats, 1 integers, 2 without a sign; n: how many */
    *own=NULL;size_t z;uint8_t *b=NULL;
    if(JS_IsObject(v)&&JS_GetClassID(v)==list_class[whole]){b=view(c,v,from,length,&z);if(z==SIZE_MAX)z=0;*n=z/4;return b?(const float *)(const void *)b:(const float *)(const void *)"";}
    if(!JS_IsObject(v)){JS_ThrowTypeError(c,"The values are a list");return NULL;}
    JSValue k=JS_GetPropertyStr(c,v,"length");size_t q=(size_t)web_num(c,k,0),skip=(size_t)web_num(c,from,0),most=(size_t)web_num(c,length,0);JS_FreeValue(c,k);if(q>1u<<22)q=1u<<22;q=skip<q?q-skip:0;if(most&&most<q)q=most;
    float *o=malloc(q*4+4);if(!o){JS_ThrowOutOfMemory(c);return NULL;}
    for(size_t i=0;i<q;i++){JSValue e=JS_GetPropertyUint32(c,v,(uint32_t)(i+skip));if(whole){int32_t w=int_of(c,e);memcpy(o+i,&w,4);}else o[i]=float_of(c,e);JS_FreeValue(c,e);}
    *own=o;*n=q;return o;
}
MFN(attrib_value){ME; /* magic: how many, 8: a list, 16: integers, 32: without a sign */
    uint32_t i=U(0);if(i>15)BAD(NO_VALUE);int k=magic&7;float v[4]={0,0,0,1};if(magic&48){int32_t one=1;memcpy(v+3,&one,4);}
    if(magic&8){size_t z;float *own;const float *s=floats(c,ARG(1),magic&32?2:magic&16?1:0,&z,&own,JS_UNDEFINED,JS_UNDEFINED);if(!s)return JS_EXCEPTION;if(z<(size_t)k){free(own);BAD(NO_VALUE);}memcpy(v,s,(size_t)k*4);free(own);}
    else for(int q=0;q<k;q++){if(magic&48){int32_t w=I(q+1);memcpy(v+q,&w,4);}else v[q]=F(q+1);}
    memcpy(g->attribute[i],v,16);g->attribute_kind[i]=magic&32?2:magic&16?1:0;DONE;
}
FN(attrib_get){ME; /* (index, name) -> a value; the current one as 4 numbers and its kind */
    uint32_t i=U(0),k=U(1);if(i>15){gl_fail(g,NO_VALUE);return JS_NULL;}const gl_attribute_t *q=&array_of(g)->a[i];
    switch(k){case 0x8622:return JS_NewBool(c,q->on);case 0x8623:return JS_NewInt32(c,q->size);case 0x8624:return JS_NewInt32(c,q->stride);case 0x8625:return JS_NewUint32(c,q->type);case 0x886a:return JS_NewBool(c,q->normal);case 0x889f:return same(c,x,O_BUFFER,q->buffer);case 0x88fd:return JS_NewBool(c,q->whole);case 0x88fe:return JS_NewUint32(c,q->divisor);case 0x8645:return JS_NewInt64(c,(int64_t)q->offset);
    case 0x8626:{JSValue o=JS_NewArray(c);for(uint32_t w=0;w<4;w++){int32_t z;memcpy(&z,&g->attribute[i][w],4);JS_SetPropertyUint32(c,o,w,g->attribute_kind[i]?g->attribute_kind[i]>1?JS_NewUint32(c,(uint32_t)z):JS_NewInt32(c,z):JS_NewFloat64(c,g->attribute[i][w]));}JS_SetPropertyUint32(c,o,4,JS_NewInt32(c,g->attribute_kind[i]));return o;}
    default:gl_fail(g,NO_ENUM);return JS_NULL;}
}
/* ---- shaders and programs ---- */
FN(shader_source){ME;MUST(0,O_SHADER,id);gl_source_t *s=gl_of(&g->shaders,id);char *t=web_js_dup(c,ARG(1));if(!t)return JS_EXCEPTION;free(s->source);s->source=t;DONE;}
FN(shader_text){ME;MUST(0,O_SHADER,id);gl_source_t *s=gl_of(&g->shaders,id);return JS_NewString(c,s->source?s->source:"");}
FN(shader_compile){ME;MUST(0,O_SHADER,id);gl_source_t *s=gl_of(&g->shaders,id);gl_shader_free(s->s);s->s=gl_shader_compile(s->source?s->source:"",s->type==0x8b30,g->extensions&15,g->version>1||g->extensions&GL_X_BUFFERS?8:1);if(!s->s)BAD(NO_MEMORY);
    if(g->version<2&&!s->s->log&&s->s->version>=300){s->s->log=strdup("ERROR: 0:1: '300 es' : version number not supported\n");}s->compiled=!s->s->log;DONE;}
FN(shader_log){ME;MUST(0,O_SHADER,id);gl_source_t *s=gl_of(&g->shaders,id);return JS_NewString(c,s->s&&s->s->log?s->s->log:"");}
FN(shader_param){ME;MUST(0,O_SHADER,id);gl_source_t *s=gl_of(&g->shaders,id);uint32_t k=U(1);if(k==0x8b4f)return JS_NewUint32(c,s->type);if(k==0x8b81)return JS_NewBool(c,s->compiled);if(k==0x8b80)return JS_NewBool(c,s->gone);gl_fail(g,NO_ENUM);return JS_NULL;}
MFN(attach){ME;MUST(0,O_PROGRAM,pid);MUST(1,O_SHADER,id);gl_program_t *p=gl_of(&g->programs,pid);gl_source_t *s=gl_of(&g->shaders,id);int k=s->type==0x8b30;
    if(magic){if(p->attached[k])BAD(NO_OP);p->attached[k]=s;}else{if(p->attached[k]!=s)BAD(NO_OP);p->attached[k]=NULL;source_end(g,s);}DONE;}
FN(attached){ME;MUST(0,O_PROGRAM,pid);gl_program_t *p=gl_of(&g->programs,pid);JSValue o=JS_NewArray(c);uint32_t at=0;for(int k=0;k<2;k++)for(uint32_t i=0;i<g->shaders.count;i++)if(p->attached[k]&&g->shaders.v[i]==p->attached[k]){JSValue v=same(c,x,O_SHADER,i+1);if(!JS_IsNull(v))JS_SetPropertyUint32(c,o,at++,v);}return o;}
FN(program_link){ME;MUST(0,O_PROGRAM,id);if(g->feeding&&g->program==id)BAD(NO_OP);gl_program_t *p=gl_of(&g->programs,id);gl_link(g,p);p->links_done++;DONE;}
FN(program_use){ME;TAKE(0,O_PROGRAM,id);gl_program_t *p=gl_of(&g->programs,id);if(p&&!p->linked)BAD(NO_OP);if(g->feeding)BAD(NO_OP);uint32_t was=g->program;g->program=id;if(was&&was!=id){p=gl_of(&g->programs,was);if(p&&p->gone){drop(c,x,O_PROGRAM,was);program_end(g,was);}}DONE;}
FN(program_log){ME;MUST(0,O_PROGRAM,id);gl_program_t *p=gl_of(&g->programs,id);return JS_NewString(c,p->log?p->log:"");}
static int inputs_of(const gl_program_t *p){return p->input_count;}
FN(program_param){ME;MUST(0,O_PROGRAM,id);gl_program_t *p=gl_of(&g->programs,id);uint32_t k=U(1);
    switch(k){case 0x8b80:return JS_NewBool(c,p->gone);case 0x8b82:return JS_NewBool(c,p->linked);case 0x8b83:return JS_NewBool(c,p->linked);case 0x8b85:return JS_NewInt32(c,!!p->attached[0]+!!p->attached[1]);case 0x8b89:return JS_NewInt32(c,inputs_of(p));case 0x8b86:return JS_NewInt32(c,p->uniform_count);case 0x8a36:return JS_NewInt32(c,p->block_count);case 0x8c83:return JS_NewInt32(c,p->capture_count);case 0x8c7f:return JS_NewUint32(c,p->capture_apart?0x8c8d:0x8c8c);default:gl_fail(g,NO_ENUM);return JS_NULL;}}
FN(bind_attrib){ME;MUST(0,O_PROGRAM,id);gl_program_t *p=gl_of(&g->programs,id);uint32_t i=U(1);if(i>15)BAD(NO_VALUE);char *t=web_js_dup(c,ARG(2));if(!t)return JS_EXCEPTION;if(!strncmp(t,"gl_",3)){free(t);BAD(NO_OP);}
    int k=0;while(k<p->bound_count&&strcmp(p->bound[k].name,t))k++;if(k<p->bound_count)free(t);else if(k<32){p->bound[k].name=t;p->bound_count++;}else{free(t);DONE;}p->bound[k].location=(int)i;DONE;}
static uint32_t type_of(gl_type_t t){
    static const uint16_t f[5]={0,0x1406,0x8b50,0x8b51,0x8b52},i[5]={0,0x1404,0x8b53,0x8b54,0x8b55},u[5]={0,0x1405,0x8dc6,0x8dc7,0x8dc8},b[5]={0,0x8b56,0x8b57,0x8b58,0x8b59},m[3][3]={{0x8b5a,0x8b65,0x8b66},{0x8b67,0x8b5b,0x8b68},{0x8b69,0x8b6a,0x8b5c}},s[4]={0x8b5e,0x8b60,0x8b5f,0x8dc1},si[4]={0x8dca,0x8dcc,0x8dcb,0x8dcf},su[4]={0x8dd2,0x8dd4,0x8dd3,0x8dd7},sh[4]={0x8b62,0x8dc5,0,0x8dc4};
    if(t.base==GL_T_SAMPLER)return t.sampler&GL_S_SHADOW?sh[t.sampler&3]:t.sampler&GL_S_INT?si[t.sampler&3]:t.sampler&GL_S_UINT?su[t.sampler&3]:s[t.sampler&3];
    return t.cols>1?m[t.cols-2][t.rows-2]:t.base==GL_T_INT?i[t.rows]:t.base==GL_T_UINT?u[t.rows]:t.base==GL_T_BOOL?b[t.rows]:f[t.rows];
}
MFN(active){ME; /* 0 an attribute, 1 a uniform, 2 transform feedback -> [name, size, type] */
    MUST(0,O_PROGRAM,id);gl_program_t *p=gl_of(&g->programs,id);uint32_t i=U(1);const char *name;gl_type_t t;int size=1;if(i>=(uint32_t)(magic==0?inputs_of(p):magic==1?p->uniform_count:p->capture_count)){gl_fail(g,NO_VALUE);return JS_NULL;}
    if(magic==0){name=p->inputs[i].name;t=p->inputs[i].type;}else if(magic==1){name=p->uniforms[i].name;t=p->uniforms[i].type;size=p->uniforms[i].size;}else{name=p->captured[i];t=p->capture_types[i];if(t.array>0)size=t.array;}
    JSValue o=JS_NewArray(c);JS_SetPropertyUint32(c,o,0,JS_NewString(c,name));JS_SetPropertyUint32(c,o,1,JS_NewInt32(c,size));JS_SetPropertyUint32(c,o,2,JS_NewUint32(c,type_of(t)));return o;
}
#define PROGRAM(to) MUST(0,O_PROGRAM,id);gl_program_t *to=gl_of(&g->programs,id)
MFN(where){ME;PROGRAM(p);if(!p->linked){gl_fail(g,NO_OP);return magic==2?JS_NewUint32(c,~0u):JS_NewInt32(c,-1);}
    size_t k;const char *t=web_str(c,ARG(1),&k);if(!t)return JS_EXCEPTION;int r=-1;
    if(magic==0){for(int i=0;i<p->input_count;i++)if(!strcmp(p->inputs[i].name,t))r=p->inputs[i].location;}
    else if(magic==1){const gl_shader_t *f=p->fs;for(int i=0;i<f->out_count;i++)if(!strcmp(f->outs[i].name,t))r=f->outs[i].location<0?0:f->outs[i].location;}
    else for(int i=0;i<p->block_count;i++)if(!strcmp(p->blocks[i].name,t))r=i;
    JS_FreeCString(c,t);return magic==2?JS_NewUint32(c,(uint32_t)r):JS_NewInt32(c,r);
}
static int uniform_named(const gl_program_t *p,const char *t,size_t k,int *element){ /* `name`, `name[2]` -> its index, -1 */
    *element=0;for(int i=0;i<p->uniform_count;i++)if(!strcmp(p->uniforms[i].name,t))return i;
    for(int i=0;i<p->uniform_count;i++){const char *q=p->uniforms[i].name;size_t z=strlen(q);if(z<4||strcmp(q+z-3,"[0]"))continue;z-=3;if(k<z||strncmp(q,t,z))continue;if(k==z)return i;if(t[z]!='['||t[k-1]!=']')continue;char *e;long v=strtol(t+z+1,&e,10);if(e!=t+k-1||v<0||v>=p->uniforms[i].size)continue;*element=(int)v;return i;}
    return -1;
}
FN(uniform_place){ME;PROGRAM(p);if(!p->linked){gl_fail(g,NO_OP);return JS_NULL;}size_t k;const char *t=web_str(c,ARG(1),&k);if(!t)return JS_EXCEPTION;int e,i=uniform_named(p,t,k,&e);JS_FreeCString(c,t);if(i<0||p->uniforms[i].location<0||!strncmp(p->uniforms[i].name,"gl_",3))return JS_NULL;
    JSValue r=thing(c,x,O_PLACE,id);thing_t *q=JS_GetOpaque(r,thing_class);if(q){q->place=p->uniforms[i].location+e;q->link=p->links_done;}return r;}
static int place_of(JSContext *c,gl_t *x,JSValueConst v,uint32_t id){ /* -2: nothing to do, -3: an exception */
    if(JS_IsNull(v)||JS_IsUndefined(v))return -2;
    thing_t *t=JS_GetOpaque(v,thing_class);if(!t||t->kind!=O_PLACE){JS_ThrowTypeError(c,"The argument is not a place of a uniform");return -3;}
    gl_program_t *p=gl_of(&x->g->programs,id);if(t->x!=x||!p||t->id!=id||t->link!=p->links_done){gl_fail(x->g,NO_OP);return -2;}
    return t->place;
}
#define PLACE int at=place_of(c,x,ARG(0),g->program);if(at==-3)return JS_EXCEPTION;if(at<0)DONE
static const int kinds[3]={GL_T_FLOAT,GL_T_INT,GL_T_UINT};
MFN(uniform){ME;PLACE;int k=magic&7,w=magic>>4;uint32_t v[4];for(int i=0;i<k;i++){if(w)v[i]=U(i+1);else{float f=F(i+1);memcpy(v+i,&f,4);}}gl_uniform_set(g,at,v,1,k,kinds[w],0);DONE;}
MFN(uniform_list){ME;PLACE;int k=magic&7,w=magic>>4;size_t z;float *own;const float *s=floats(c,ARG(1),w,&z,&own,ARG(2),ARG(3));if(!s)return JS_EXCEPTION;if(!z||z%(size_t)k)gl_fail(g,NO_VALUE);else gl_uniform_set(g,at,s,(int)(z/(size_t)k),k,kinds[w],0);free(own);DONE;}
MFN(uniform_matrix){ME;PLACE;int cols=magic>>4,rows=magic&7,k=cols*rows;size_t z;float *own;const float *s=floats(c,ARG(2),0,&z,&own,ARG(3),ARG(4));if(!s)return JS_EXCEPTION;int turn=JS_ToBool(c,ARG(1))>0;
    const gl_program_t *p=gl_of(&g->programs,g->program);const gl_uniform_t *u=&p->uniforms[p->places[at].uniform];
    if(!z||z%(size_t)k||(turn&&g->version<2))gl_fail(g,NO_VALUE);else if(u->type.cols!=cols||u->type.rows!=rows)gl_fail(g,NO_OP);else gl_uniform_set(g,at,s,(int)(z/(size_t)k),k,GL_T_FLOAT,turn);free(own);DONE;}
FN(uniform_get){ME;PROGRAM(p);int at=place_of(c,x,ARG(1),id);if(at==-3)return JS_EXCEPTION;if(at<0)return JS_NULL; /* -> [type, values...] */
    const gl_uniform_t *u=&p->uniforms[p->places[at].uniform];const uint32_t *v=p->values+u->offset+p->places[at].element*u->parts;JSValue o=JS_NewArray(c);JS_SetPropertyUint32(c,o,0,JS_NewUint32(c,type_of(u->type)));
    for(int i=0;i<u->parts;i++){float f;memcpy(&f,v+i,4);int b=u->type.base;JS_SetPropertyUint32(c,o,(uint32_t)i+1,b==GL_T_FLOAT?JS_NewFloat64(c,f):b==GL_T_BOOL?JS_NewBool(c,v[i]!=0):b==GL_T_UINT?JS_NewUint32(c,v[i]):JS_NewInt32(c,(int32_t)v[i]));}return o;}
FN(uniform_indices){ME;PROGRAM(p);JSValue l=JS_GetPropertyStr(c,ARG(1),"length"),o=JS_NewArray(c);uint32_t k=(uint32_t)web_num(c,l,0);JS_FreeValue(c,l);for(uint32_t i=0;i<k&&i<4096;i++){JSValue s=JS_GetPropertyUint32(c,ARG(1),i);size_t z;const char *t=web_str(c,s,&z);JS_FreeValue(c,s);int e,w=t?uniform_named(p,t,z,&e):-1;JS_FreeCString(c,t);JS_SetPropertyUint32(c,o,i,JS_NewUint32(c,(uint32_t)w));}return o;}
FN(uniform_info){ME;PROGRAM(p);uint32_t i=U(1),k=U(2);if(i>=(uint32_t)p->uniform_count){gl_fail(g,NO_VALUE);return JS_NULL;}const gl_uniform_t *u=&p->uniforms[i];int in=u->block>=0;
    switch(k){case 0x8a37:return JS_NewUint32(c,type_of(u->type));case 0x8a38:return JS_NewInt32(c,u->size);case 0x8a3a:return JS_NewInt32(c,u->block);case 0x8a3b:return JS_NewInt32(c,in?u->offset:-1);case 0x8a3c:return JS_NewInt32(c,!in?-1:u->size>1||strstr(u->name,"[0]")?u->stride:0);case 0x8a3d:return JS_NewInt32(c,in?u->step:-1);case 0x8a3e:return JS_FALSE;default:gl_fail(g,NO_ENUM);return JS_NULL;}}
FN(block_info){ME;PROGRAM(p);uint32_t i=U(1),k=U(2);if(i>=(uint32_t)p->block_count){gl_fail(g,NO_VALUE);return JS_NULL;}const gl_uniforms_t *b=&p->blocks[i];int count=0;for(int q=0;q<p->uniform_count;q++)count+=p->uniforms[q].block==(int)i;
    switch(k){case 0:return JS_NewString(c,b->name);case 0x8a3f:return JS_NewInt32(c,b->binding);case 0x8a40:return JS_NewInt32(c,b->size);case 0x8a42:return JS_NewInt32(c,count);case 0x8a43:{JSValue o=JS_NewArray(c);uint32_t at=0;for(int q=0;q<p->uniform_count;q++)if(p->uniforms[q].block==(int)i)JS_SetPropertyUint32(c,o,at++,JS_NewInt32(c,q));return o;}case 0x8a44:return JS_NewBool(c,b->vertex);case 0x8a46:return JS_NewBool(c,b->pixel);default:gl_fail(g,NO_ENUM);return JS_NULL;}}
FN(block_bind){ME;PROGRAM(p);uint32_t i=U(1),k=U(2);if(i>=(uint32_t)p->block_count||k>=24)BAD(NO_VALUE);p->blocks[i].binding=(int)k;DONE;}
/* ---- textures ---- */
FN(tex_active){ME;uint32_t u=U(0)-0x84c0;if(u>31)BAD(NO_ENUM);g->unit=(int)u;DONE;}
FN(tex_bind){ME;uint32_t t=U(0);int k=t==0xde1?0:t==0x8513?1:g->version>1&&t==0x806f?2:g->version>1&&t==0x8c1a?3:-1;if(k<0)BAD(NO_ENUM);TAKE(1,O_TEXTURE,id);gl_texture_t *q=gl_of(&g->textures,id);if(q){if(q->target&&q->target!=t)BAD(NO_OP);q->target=t;}BOUND(1);g->units[g->unit][k]=id;DONE;}
static int filter_set(web_gl_t *g,gl_filter_t *f,uint32_t k,float v){
    uint32_t e=(uint32_t)v;int wrap=e==0x2901||e==0x812f||e==0x8370;
    switch(k){case 0x2801:if(e!=0x2600&&e!=0x2601&&(e<0x2700||e>0x2703))break;f->min=e;return 1;case 0x2800:if(e!=0x2600&&e!=0x2601)break;f->mag=e;return 1;case 0x2802:if(!wrap)break;f->wrap[0]=e;return 1;case 0x2803:if(!wrap)break;f->wrap[1]=e;return 1;case 0x8072:if(!wrap||g->version<2)break;f->wrap[2]=e;return 1;
    case 0x813a:f->lod_min=v;return 1;case 0x813b:f->lod_max=v;return 1;case 0x884c:f->compare=e;return 1;case 0x884d:f->function=e;return 1;case 0x84fe:return 1;default:break;}
    gl_fail(g,NO_ENUM);return 0;
}
static JSValue filter_get(JSContext *c,web_gl_t *g,const gl_filter_t *f,uint32_t k){switch(k){case 0x2801:return JS_NewUint32(c,f->min);case 0x2800:return JS_NewUint32(c,f->mag);case 0x2802:return JS_NewUint32(c,f->wrap[0]);case 0x2803:return JS_NewUint32(c,f->wrap[1]);case 0x8072:return JS_NewUint32(c,f->wrap[2]);case 0x813a:return JS_NewFloat64(c,f->lod_min);case 0x813b:return JS_NewFloat64(c,f->lod_max);case 0x884c:return JS_NewUint32(c,f->compare);case 0x884d:return JS_NewUint32(c,f->function);case 0x84fe:return JS_NewInt32(c,1);default:gl_fail(g,NO_ENUM);return JS_NULL;}}
static gl_texture_t *whole_bound(web_gl_t *g,uint32_t t){if(t>=0x8515&&t<=0x851a){gl_fail(g,NO_ENUM);return NULL;}return gl_bound(g,t,NULL);}
FN(tex_param){ME;gl_texture_t *t=whole_bound(g,U(0));if(!t)DONE;uint32_t k=U(1);if(g->version>1&&k==0x813c){if(I(2)<0)BAD(NO_VALUE);t->base=I(2);}else if(g->version>1&&k==0x813d){if(I(2)<0)BAD(NO_VALUE);t->most=I(2);}else filter_set(g,&t->filter,k,F(2));DONE;}
FN(tex_param_get){ME;gl_texture_t *t=whole_bound(g,U(0));if(!t)return JS_NULL;uint32_t k=U(1);return k==0x813c?JS_NewInt32(c,t->base):k==0x813d?JS_NewInt32(c,t->most):k==0x912f?JS_NewBool(c,t->fixed>0):k==0x82df?JS_NewInt32(c,t->fixed):filter_get(c,g,&t->filter,k);}
FN(tex_mipmap){ME;if(whole_bound(g,U(0)))gl_mipmap(g,U(0));DONE;}
MFN(tex_storage){ME;int three=magic;gl_tex_storage(g,U(0),I(1),U(2),I(3),I(4),three?I(5):1);DONE;}
MFN(tex_copy){ME;if(magic==0){if(I(7))BAD(NO_VALUE);gl_tex_copy(g,U(0),I(1),U(2),0,0,0,I(3),I(4),I(5),I(6),1);}else if(magic==1)gl_tex_copy(g,U(0),I(1),0,I(2),I(3),0,I(4),I(5),I(6),I(7),0);else gl_tex_copy(g,U(0),I(1),0,I(2),I(3),I(4),I(5),I(6),I(7),I(8),0);DONE;}
FN(upload){ME;WEB_SCRIPT(c); /* (part of it, target, level, internal format, x, y, z, w, h, d, format, type, data, from) w -1: as the picture */
    int sub=JS_ToBool(c,ARG(0))>0,w=I(7),h=I(8),d=I(9),picture=0;const uint8_t *b=NULL;size_t z=0;uint8_t *own=NULL;JSValueConst v=ARG(12);uint32_t format=U(10),type=U(11);
    if(JS_IsNumber(v)){gl_buffer_t *q=gl_of(&g->buffers,g->unpack);if(!q)BAD(NO_OP);double at=web_num(c,v,0);if(at<0||at>(double)q->size)BAD(NO_OP);b=q->data+(size_t)at;z=q->size-(size_t)at;}
    else if(!JS_IsNull(v)&&!JS_IsUndefined(v)){
        b=view(c,v,ARG(13),JS_UNDEFINED,&z);if(z==SIZE_MAX)BAD(NO_VALUE);
        if(b&&JS_ToBool(c,ARG(14))>0)picture=1;
        else if(!b){
            web_image_t hold={0};int bad=0;web_image_t *i=web_canvas_source(c,p,v,&hold,&bad);if(bad)return web_dom_error(c,"SecurityError","The picture is of another origin");if(!i)BAD(NO_VALUE);
            if(w<0){w=i->width;h=i->height;}if(w>i->width||h*d>i->height)BAD(NO_VALUE);
            size_t k=(size_t)w*(size_t)h*(size_t)d;own=malloc(k*4+4);if(!own)BAD(NO_MEMORY);
            for(int y=0;y<h*d;y++){const uint32_t *q=i->px+(size_t)y*(size_t)i->width;uint8_t *o=own+(size_t)y*(size_t)w*4;for(int e=0;e<w;e++,o+=4){uint32_t u=q[e],al=u>>24;if(al==255||!al){o[0]=(uint8_t)(u>>16);o[1]=(uint8_t)(u>>8);o[2]=(uint8_t)u;}else{o[0]=(uint8_t)(((u>>16&255)*255+al/2)/al);o[1]=(uint8_t)(((u>>8&255)*255+al/2)/al);o[2]=(uint8_t)(((u&255)*255+al/2)/al);}o[3]=(uint8_t)al;}}
            b=own;z=k*4;picture=1;if(hold.half){web_image_free(hold.half);free(hold.half);}
        }
    }
    if(sub)gl_tex_sub(g,U(1),I(2),I(4),I(5),I(6),w,h,d,format,type,b,z,picture);else gl_tex_image(g,U(1),I(2),U(3),w,h,d,format,type,b,z,picture);
    free(own);DONE;
}
FN(read_pixels){ME;size_t z;uint8_t *b;if(JS_IsNumber(ARG(6))){gl_buffer_t *q=gl_of(&g->buffers,g->pack);if(!q)BAD(NO_OP);double at=web_num(c,ARG(6),0);if(at<0||at>(double)q->size)BAD(NO_OP);b=q->data+(size_t)at;z=q->size-(size_t)at;}
    else{b=view(c,ARG(6),ARG(7),JS_UNDEFINED,&z);if(!b||z==SIZE_MAX)BAD(NO_VALUE);}
    gl_read(g,I(0),I(1),I(2),I(3),U(4),U(5),b,z);DONE;}
FN(sampler_bind){ME;uint32_t i=U(0);TAKE(1,O_SAMPLER,id);if(i>31)BAD(NO_VALUE);g->unit_sampler[i]=id;BOUND(1);DONE;}
FN(sampler_param){ME;MUST(0,O_SAMPLER,id);filter_set(g,gl_of(&g->samplers,id),U(1),F(2));DONE;}
FN(sampler_get){ME;MUST(0,O_SAMPLER,id);return filter_get(c,g,gl_of(&g->samplers,id),U(1));}
/* ---- where drawing goes ---- */
FN(frame_bind){ME;uint32_t t=U(0);if(t!=0x8d40&&(g->version<2||(t!=0x8ca8&&t!=0x8ca9)))BAD(NO_ENUM);TAKE(1,O_FRAME,id);BOUND(1);if(t!=0x8ca8)g->frame_draw=id;if(t!=0x8ca9)g->frame_read=id;DONE;}
static gl_frame_t *frame_of(web_gl_t *g,uint32_t t){if(t!=0x8d40&&(g->version<2||(t!=0x8ca8&&t!=0x8ca9))){gl_fail(g,NO_ENUM);return NULL;}gl_frame_t *f=gl_of(&g->frames,t==0x8ca8?g->frame_read:g->frame_draw);if(!f)gl_fail(g,NO_OP);return f;}
static int attach_to(web_gl_t *g,gl_frame_t *f,uint32_t at,gl_attach_t k){
    if(at>=0x8ce0&&at<(g->version>1||g->extensions&GL_X_BUFFERS?0x8ce8u:0x8ce1u))f->color[at-0x8ce0]=k;else if(at==0x8d00)f->depth=k;else if(at==0x8d20)f->stencil=k;else if(at==0x821a){f->depth=k;f->stencil=k;}else{gl_fail(g,NO_ENUM);return 0;}
    return 1;
}
FN(frame_texture){ME;gl_frame_t *f=frame_of(g,U(0));if(!f)DONE;uint32_t t=U(2);int face=t>=0x8515&&t<=0x851a?(int)(t-0x8515):0;if(t!=0xde1&&!(t>=0x8515&&t<=0x851a))BAD(NO_ENUM);TAKE(3,O_TEXTURE,id);if(I(4)<0||I(4)>=GL_LEVELS)BAD(NO_VALUE);attach_to(g,f,U(1),id?(gl_attach_t){1,face,I(4),0,id}:(gl_attach_t){0});DONE;}
FN(frame_layer){ME;gl_frame_t *f=frame_of(g,U(0));if(!f)DONE;TAKE(2,O_TEXTURE,id);if(I(3)<0||I(3)>=GL_LEVELS||I(4)<0)BAD(NO_VALUE);attach_to(g,f,U(1),id?(gl_attach_t){1,0,I(3),I(4),id}:(gl_attach_t){0});DONE;}
FN(frame_render){ME;gl_frame_t *f=frame_of(g,U(0));if(!f)DONE;if(U(2)!=0x8d41)BAD(NO_ENUM);TAKE(3,O_RENDER,id);attach_to(g,f,U(1),id?(gl_attach_t){2,0,0,0,id}:(gl_attach_t){0});DONE;}
FN(frame_status){ME;uint32_t t=U(0);if(t!=0x8d40&&(g->version<2||(t!=0x8ca8&&t!=0x8ca9))){gl_fail(g,NO_ENUM);return JS_NewInt32(c,0);}return JS_NewUint32(c,gl_frame_status(g,t==0x8ca8?g->frame_read:g->frame_draw));}
FN(frame_param){ME;uint32_t t=U(0),at=U(1),k=U(2);gl_frame_t *f=gl_of(&g->frames,t==0x8ca8?g->frame_read:g->frame_draw);gl_attach_t none={0};const gl_attach_t *q=NULL;gl_target_t o={0};
    if(!f){if(g->version<2){gl_fail(g,NO_OP);return JS_NULL;}if(k==0x8cd0)return JS_NewUint32(c,0x8218);gl_target_of(g,1,at==0x1801?-1:at==0x1802?-2:0,&o);}
    else{q=at>=0x8ce0&&at<0x8ce8?&f->color[at-0x8ce0]:at==0x8d00||at==0x821a?&f->depth:at==0x8d20?&f->stencil:NULL;if(!q){gl_fail(g,NO_ENUM);return JS_NULL;}
        if(k==0x8cd0)return JS_NewUint32(c,q->kind==1?0x1702:q->kind==2?0x8d41:0);if(k==0x8cd1)return q->kind?same(c,x,q->kind==1?O_TEXTURE:O_RENDER,q->id):JS_NULL;if(k==0x8cd2)return JS_NewInt32(c,q->level);if(k==0x8cd3)return JS_NewInt32(c,q->kind==1&&((gl_texture_t *)gl_of(&g->textures,q->id))->target==0x8513?0x8515+q->face:0);if(k==0x8cd4)return JS_NewInt32(c,q->layer);
        if(q->kind==1){gl_texture_t *y=gl_of(&g->textures,q->id);if(y)o.format=y->format;}else if(q->kind==2){gl_render_t *y=gl_of(&g->renders,q->id);if(y)o.format=y->format;}}
    (void)none;if(!o.format){gl_fail(g,NO_OP);return JS_NULL;}
    int kind=o.format->kind,bits=kind==GL_KIND_BYTE?8:32;switch(k){case 0x8210:return JS_NewUint32(c,o.format->srgb?0x8c40:0x2601);case 0x8211:return JS_NewUint32(c,kind==GL_KIND_FLOAT?0x1406:kind==GL_KIND_INT?0x1404:kind==GL_KIND_UINT?0x1405:0x8c17);case 0x8212:case 0x8213:case 0x8214:case 0x8215:return JS_NewInt32(c,kind<GL_KIND_DEPTH&&o.format->parts>>(k-0x8212)&1?bits:0);case 0x8216:return JS_NewInt32(c,kind==GL_KIND_DEPTH&&o.format->parts?24:0);case 0x8217:return JS_NewInt32(c,o.format->stencil?8:0);default:gl_fail(g,NO_ENUM);return JS_NULL;}
}
FN(render_bind){ME;if(U(0)!=0x8d41)BAD(NO_ENUM);TAKE(1,O_RENDER,id);g->render=id;BOUND(1);DONE;}
MFN(render_storage){ME;int k=magic;uint32_t f=U(1+k);int w=I(2+k),h=I(3+k);gl_render_t *r=gl_of(&g->renders,g->render);if(U(0)!=0x8d41)BAD(NO_ENUM);if(!r)BAD(NO_OP);if(w<0||h<0||w>8192||h>8192)BAD(NO_VALUE);
    const gl_format_t *q=gl_format_of(f==0x84f9?0x88f0:f,0,0);if(!q||!q->draws||f==0x1907||f==0x1908||f==0x1902)BAD(NO_ENUM);if(!gl_image_new(&r->image,q,w,h,1))BAD(NO_MEMORY);r->format=q;r->asked=f;DONE;}
FN(render_param){ME;gl_render_t *r=gl_of(&g->renders,g->render);uint32_t k=U(1);if(!r){gl_fail(g,NO_OP);return JS_NULL;}const gl_format_t *f=r->format;int color=f&&f->kind<GL_KIND_DEPTH,bits=f&&f->kind==GL_KIND_BYTE?8:32;
    switch(k){case 0x8d42:return JS_NewInt32(c,r->image.w);case 0x8d43:return JS_NewInt32(c,r->image.h);case 0x8d44:return JS_NewUint32(c,f?r->asked:0x8056);case 0x8d50:case 0x8d51:case 0x8d52:case 0x8d53:return JS_NewInt32(c,color&&f->parts>>(k-0x8d50)&1?bits:0);case 0x8d54:return JS_NewInt32(c,f&&!color&&f->parts?f->internal==0x81a5?16:24:0);case 0x8d55:return JS_NewInt32(c,f&&f->stencil?8:0);case 0x8cab:return JS_NewInt32(c,0);default:gl_fail(g,NO_ENUM);return JS_NULL;}}
FN(draw_buffers){ME;JSValue l=JS_GetPropertyStr(c,ARG(0),"length");uint32_t k=(uint32_t)web_num(c,l,0);JS_FreeValue(c,l);if(k>8)BAD(NO_VALUE);gl_frame_t *f=gl_of(&g->frames,g->frame_draw);uint32_t v[8]={0};for(uint32_t i=0;i<k;i++){JSValue e=JS_GetPropertyUint32(c,ARG(0),i);v[i]=(uint32_t)int_of(c,e);JS_FreeValue(c,e);if(v[i]&&(f?v[i]!=0x8ce0+i:v[i]!=0x405||k!=1))BAD(NO_OP);}if(f)memcpy(f->draw,v,sizeof(v));else g->default_draw=v[0];DONE;}
FN(read_buffer){ME;uint32_t v=U(0);gl_frame_t *f=gl_of(&g->frames,g->frame_read);if(f){if(v&&(v<0x8ce0||v>0x8ce7))BAD(v==0x405?NO_OP:NO_ENUM);f->read=v;}else{if(v&&v!=0x405)BAD(NO_OP);g->default_read=v;}DONE;}
FN(frame_blit){MEDRAW;int f[4],t[4];for(int i=0;i<4;i++){f[i]=I(i);t[i]=I(i+4);}gl_blit(g,f,t,U(8),U(9)==0x2601);if(!g->frame_draw)g->drawn=1;DONE;}
/* ---- state ---- */
static uint8_t *switch_of(web_gl_t *g,uint32_t k){switch(k){case 0xbe2:return &g->blend.on;case 0xb44:return &g->cull;case 0xb71:return &g->depth_test;case 0xbd0:return &g->dither;case 0x8037:return &g->offset_fill;case 0x809e:return &g->alpha_coverage;case 0x80a0:return &g->coverage;case 0xc11:return &g->scissor;case 0xb90:return &g->stencil_test;case 0x8c89:if(g->version>1)return &g->discard;break;}gl_fail(g,NO_ENUM);return NULL;}
MFN(turn){ME;uint8_t *s=switch_of(g,U(0));if(s)*s=(uint8_t)magic;DONE;}
FN(is_on){ME;uint8_t *s=switch_of(g,U(0));return JS_NewBool(c,s&&*s);}
FN(viewport){ME;int v[4]={I(0),I(1),I(2),I(3)};if(v[2]<0||v[3]<0)BAD(NO_VALUE);if(v[2]>8192)v[2]=8192;if(v[3]>8192)v[3]=8192;memcpy(g->view,v,sizeof(v));DONE;}
FN(scissor){ME;int v[4]={I(0),I(1),I(2),I(3)};if(v[2]<0||v[3]<0)BAD(NO_VALUE);memcpy(g->cut,v,sizeof(v));DONE;}
static float unit(float v){return v>0?v<1?v:1:0;}
FN(depth_range){ME;float a_=unit(F(0)),b=unit(F(1));if(a_>b)BAD(NO_OP);g->near=a_;g->far=b;DONE;}
FN(blend_color){ME;for(int i=0;i<4;i++)g->blend_color[i]=F(i);DONE;}
MFN(blend_equation){ME;uint32_t r=U(0),q=magic?U(1):r;for(int i=0;i<2;i++){uint32_t v=i?q:r;if(v!=0x8006&&v!=0x800a&&v!=0x800b&&v!=0x8007&&v!=0x8008)BAD(NO_ENUM);}g->blend.rgb=r;g->blend.alpha=q;DONE;}
static int factor_ok(uint32_t v){return v<2||(v>=0x300&&v<=0x308)||(v>=0x8001&&v<=0x8004);}
MFN(blend_func){ME;uint32_t s=U(0),d=U(1),sa=magic?U(2):s,da=magic?U(3):d;if(!factor_ok(s)||!factor_ok(d)||!factor_ok(sa)||!factor_ok(da))BAD(NO_ENUM);if(((s==0x8001||s==0x8002)&&(d==0x8003||d==0x8004))||((d==0x8001||d==0x8002)&&(s==0x8003||s==0x8004)))BAD(NO_OP);g->blend.src_rgb=s;g->blend.dst_rgb=d;g->blend.src_alpha=sa;g->blend.dst_alpha=da;DONE;}
FN(clear_color){ME;for(int i=0;i<4;i++)g->clear[i]=F(i);DONE;}
MFN(one_value){ME;switch(magic){
    case 0:g->clear_depth=unit(F(0));break;case 1:g->clear_stencil=I(0);break;case 2:{uint32_t v=U(0);if(v!=0x404&&v!=0x405&&v!=0x408)BAD(NO_ENUM);g->cull_face=v;break;}case 3:{uint32_t v=U(0);if(v!=0x900&&v!=0x901)BAD(NO_ENUM);g->front=v;break;}
    case 4:{uint32_t v=U(0);if(v<0x200||v>0x207)BAD(NO_ENUM);g->depth_func=v;break;}case 5:g->depth_write=JS_ToBool(c,ARG(0))>0;break;case 6:{float v=F(0);if(!(v>0))BAD(NO_VALUE);g->line=v>1?1:v;break;}case 7:g->factor=F(0);g->units_offset=F(1);break;}DONE;}
FN(color_mask){ME;g->color_mask=0;for(int i=0;i<4;i++)if(JS_ToBool(c,ARG(i))>0)g->color_mask|=(uint8_t)(1<<i);DONE;}
#define SIDES(face) uint32_t f_=face;if(f_!=0x404&&f_!=0x405&&f_!=0x408)BAD(NO_ENUM);for(int i=0;i<2;i++)if(f_==0x408||(f_==0x405)==(i==1))
MFN(stencil_func){ME;uint32_t k=U(magic);int32_t r=I(magic+1);if(k<0x200||k>0x207)BAD(NO_ENUM);SIDES(magic?U(0):0x408){g->stencil[i].func=k;g->stencil[i].ref=r<0?0:r>255?255:(uint32_t)r;g->stencil[i].read=U(magic+2);}DONE;}
MFN(stencil_mask){ME;SIDES(magic?U(0):0x408)g->stencil[i].write=U(magic);DONE;}
MFN(stencil_op){ME;uint32_t v[3];for(int i=0;i<3;i++){v[i]=U(magic+i);if(v[i]&&v[i]!=0x1e00&&v[i]!=0x1e01&&v[i]!=0x1e02&&v[i]!=0x1e03&&v[i]!=0x150a&&v[i]!=0x8507&&v[i]!=0x8508)BAD(NO_ENUM);}SIDES(magic?U(0):0x408){g->stencil[i].fail=v[0];g->stencil[i].zfail=v[1];g->stencil[i].pass=v[2];}DONE;}
FN(pixel_store){ME;uint32_t k=U(0);int v=JS_IsBool(ARG(1))?JS_ToBool(c,ARG(1))>0:I(1);if(v<0)BAD(NO_VALUE);
    switch(k){case 0xcf5:case 0xd05:if(v!=1&&v!=2&&v!=4&&v!=8)BAD(NO_VALUE);if(k==0xcf5)g->unpack_align=v;else g->pack_align=v;DONE;case 0x9240:g->flip=v!=0;DONE;case 0x9241:g->multiply=v!=0;DONE;case 0x9243:g->convert=v;DONE;}
    if(g->version>1)switch(k){case 0xcf2:g->unpack_row=v;DONE;case 0xcf3:g->unpack_rows=v;DONE;case 0xcf4:g->unpack_columns=v;DONE;case 0x806e:g->unpack_height=v;DONE;case 0x806d:g->unpack_images=v;DONE;case 0xd02:g->pack_row=v;DONE;case 0xd03:g->pack_rows=v;DONE;case 0xd04:g->pack_columns=v;DONE;}
    BAD(NO_ENUM);}
FN(error){gl_t *x=gl_of_js(c,self,0);if(!x)return JS_EXCEPTION;uint32_t e=x->g->error;x->g->error=0;return JS_NewUint32(c,e);}
FN(nothing){DONE;}
static JSValue list(JSContext *c,const float *f,const int *i,int k){JSValue o=JS_NewArray(c);for(int q=0;q<k;q++)JS_SetPropertyUint32(c,o,(uint32_t)q,f?JS_NewFloat64(c,f[q]):JS_NewInt32(c,i[q]));return o;}
FN(state){ME;uint32_t k=U(0);const gl_stencil_t *f=&g->stencil[0],*b=&g->stencil[1]; /* what changes; undefined: js knows it or nobody */
#define N_(v) return JS_NewInt64(c,(int64_t)(v))
    switch(k){
    case 0x8894:return same(c,x,O_BUFFER,g->array_buffer);case 0x8895:return same(c,x,O_BUFFER,array_of(g)->elements);case 0x8ca6:return same(c,x,O_FRAME,g->frame_draw);case 0x8caa:return same(c,x,O_FRAME,g->frame_read);case 0x8ca7:return same(c,x,O_RENDER,g->render);case 0x8b8d:return same(c,x,O_PROGRAM,g->program);case 0x85b5:return same(c,x,O_ARRAY,g->array);case 0x8069:return same(c,x,O_TEXTURE,g->units[g->unit][0]);case 0x8514:return same(c,x,O_TEXTURE,g->units[g->unit][1]);
    case 0x806a:return same(c,x,O_TEXTURE,g->units[g->unit][2]);case 0x8c1d:return same(c,x,O_TEXTURE,g->units[g->unit][3]);case 0x8919:return same(c,x,O_SAMPLER,g->unit_sampler[g->unit]);case 0x8f36:return same(c,x,O_BUFFER,g->copy_read);case 0x8f37:return same(c,x,O_BUFFER,g->copy_write);case 0x88ed:return same(c,x,O_BUFFER,g->pack);case 0x88ef:return same(c,x,O_BUFFER,g->unpack);case 0x8a28:return same(c,x,O_BUFFER,g->uniform_buffer);case 0x8c8f:return same(c,x,O_BUFFER,g->feedback_buffer);case 0x8e25:return same(c,x,O_FEEDBACK,g->feedback);
    case 0x84e0:N_(0x84c0+g->unit);case 0xba2:return list(c,NULL,g->view,4);case 0xc10:return list(c,NULL,g->cut,4);case 0xb70:{float v[2]={g->near,g->far};return list(c,v,NULL,2);}case 0x8005:return list(c,g->blend_color,NULL,4);case 0xc22:return list(c,g->clear,NULL,4);case 0xb73:return JS_NewFloat64(c,g->clear_depth);case 0xb91:N_(g->clear_stencil);
    case 0xc23:{JSValue o=JS_NewArray(c);for(uint32_t i=0;i<4;i++)JS_SetPropertyUint32(c,o,i,JS_NewBool(c,g->color_mask>>i&1));return o;}
    case 0xb45:N_(g->cull_face);case 0xb46:N_(g->front);case 0xb74:N_(g->depth_func);case 0xb72:return JS_NewBool(c,g->depth_write);case 0xb21:return JS_NewFloat64(c,g->line);case 0x8038:return JS_NewFloat64(c,g->factor);case 0x2a00:return JS_NewFloat64(c,g->units_offset);
    case 0x8009:N_(g->blend.rgb);case 0x883d:N_(g->blend.alpha);case 0x80c9:N_(g->blend.src_rgb);case 0x80c8:N_(g->blend.dst_rgb);case 0x80cb:N_(g->blend.src_alpha);case 0x80ca:N_(g->blend.dst_alpha);
    case 0xb92:N_(f->func);case 0xb97:N_(f->ref);case 0xb93:N_(f->read);case 0xb98:N_(f->write);case 0xb94:N_(f->fail);case 0xb95:N_(f->zfail);case 0xb96:N_(f->pass);case 0x8800:N_(b->func);case 0x8ca3:N_(b->ref);case 0x8ca4:N_(b->read);case 0x8ca5:N_(b->write);case 0x8801:N_(b->fail);case 0x8802:N_(b->zfail);case 0x8803:N_(b->pass);
    case 0xcf5:N_(g->unpack_align);case 0xd05:N_(g->pack_align);case 0x9240:return JS_NewBool(c,g->flip);case 0x9241:return JS_NewBool(c,g->multiply);case 0x9243:N_(g->convert?g->convert:0);case 0xcf2:N_(g->unpack_row);case 0xcf3:N_(g->unpack_rows);case 0xcf4:N_(g->unpack_columns);case 0x806e:N_(g->unpack_height);case 0x806d:N_(g->unpack_images);case 0xd02:N_(g->pack_row);case 0xd03:N_(g->pack_rows);case 0xd04:N_(g->pack_columns);
    case 0xc02:{gl_frame_t *q=gl_of(&g->frames,g->frame_read);N_(q?q->read:g->default_read);}case 0x8e24:return JS_NewBool(c,g->feeding==1);case 0x8e23:return JS_NewBool(c,g->feeding==2);
    case 0x8b9a:case 0x8b9b:{gl_target_t t;int type=k==0x8b9a;if(!gl_target_of(g,0,0,&t)){gl_fail(g,NO_OP);return JS_NULL;}int q=t.format->kind;N_(type?q==GL_KIND_FLOAT?0x1406:q==GL_KIND_INT?0x1404:q==GL_KIND_UINT?0x1405:0x1401:q>GL_KIND_FLOAT?0x8d99:0x1908);}
    default:if(k>=0x8825&&k<0x882d){gl_frame_t *q=gl_of(&g->frames,g->frame_draw);N_(q?q->draw[k-0x8825]:k==0x8825?g->default_draw:0);}{uint8_t *s=NULL;switch(k){case 0xbe2:case 0xb44:case 0xb71:case 0xbd0:case 0x8037:case 0x809e:case 0x80a0:case 0xc11:case 0xb90:case 0x8c89:s=switch_of(g,k);}if(s)return JS_NewBool(c,*s);}return JS_UNDEFINED;}
}
FN(state_at){ME;uint32_t k=U(0),i=U(1);if(i>=((k&0xff00)==0x8a00?24u:4u)){gl_fail(g,NO_VALUE);return JS_NULL;}switch(k){case 0x8a28:return same(c,x,O_BUFFER,g->uniform_at[i].buffer);case 0x8a29:N_(g->uniform_at[i].offset);case 0x8a2a:N_(g->uniform_at[i].size);case 0x8c8f:return same(c,x,O_BUFFER,g->feedback_at[i].buffer);case 0x8c84:N_(g->feedback_at[i].offset);case 0x8c85:N_(g->feedback_at[i].size);default:gl_fail(g,NO_ENUM);return JS_NULL;}}
/* ---- drawing ---- */
FN(clear){MEDRAW;uint32_t m=U(0);if(m&~0x4500u)BAD(NO_VALUE);gl_clear(g,(m&0x4000?1u:0)|(m&0x100?2u:0)|(m&0x400?4u:0));DONE;}
MFN(clear_buffer){MEDRAW; /* 0 floats, 1 integers, 2 without a sign, 3 depth and stencil */
    uint32_t b=U(0);int i=I(1);gl_target_t t;float keep_z=g->clear_depth;int keep_s=g->clear_stencil;
    if(magic==3){if(b!=0x84f9)BAD(NO_ENUM);g->clear_depth=unit(F(2));g->clear_stencil=I(3);gl_clear(g,6);g->clear_depth=keep_z;g->clear_stencil=keep_s;DONE;}
    size_t z;float *own;const float *v=floats(c,ARG(2),magic,&z,&own,ARG(3),JS_UNDEFINED);if(!v)return JS_EXCEPTION;
    if(b==0x1800){if(z<4||i<0||i>7)gl_fail(g,NO_VALUE);else if(gl_frame_status(g,g->frame_draw)!=0x8cd5)gl_fail(g,0x506);else{if(!g->frame_draw&&g->shown)gl_clear(g,0);if(gl_target_of(g,1,i,&t))gl_clear_target(g,&t,v,0);}}
    else if(b==0x1801&&!magic&&z){g->clear_depth=unit(v[0]);gl_clear(g,2);g->clear_depth=keep_z;}else if(b==0x1802&&magic==1&&z){memcpy(&g->clear_stencil,v,4);gl_clear(g,4);g->clear_stencil=keep_s;}else gl_fail(g,NO_ENUM);
    free(own);if(!g->frame_draw)g->drawn=1;DONE;
}
MFN(draw_arrays){MEDRAW;gl_draw(g,U(0),I(1),I(2),0,0,magic?I(3):1);DONE;}
MFN(draw_elements){MEDRAW;int k=magic==2?2:0;double at=web_num(c,ARG(3+k),0);if(at<0)BAD(NO_VALUE);uint32_t t=U(2+k);gl_draw(g,U(0),0,I(1+k),t?t:1,(size_t)at,magic==1?I(4):1);DONE;}
/* ---- transform feedback ---- */
FN(feed_bind){ME;if(U(0)!=0x8e22)BAD(NO_ENUM);TAKE(1,O_FEEDBACK,id);if(g->feeding==1)BAD(NO_OP);g->feedback=id;BOUND(1);DONE;}
MFN(feed){ME;switch(magic){case 0:{gl_program_t *p=gl_of(&g->programs,g->program);if(g->feeding||!p||!p->capture_count)BAD(NO_OP);g->feeding=1;g->feed_mode=U(0);g->fed=0;g->written=0;break;}case 1:if(!g->feeding)BAD(NO_OP);g->feeding=0;g->written=(uint32_t)(g->fed/(g->feed_mode==4?3:g->feed_mode==1?2:1));break;case 2:if(g->feeding!=1)BAD(NO_OP);g->feeding=2;break;default:if(g->feeding!=2)BAD(NO_OP);g->feeding=1;}DONE;}
FN(feed_names){ME;PROGRAM(p);uint32_t mode=U(2);if(mode!=0x8c8c&&mode!=0x8c8d)BAD(NO_ENUM);for(int i=0;i<p->capture_count;i++)free(p->captured[i]);p->capture_count=0;JSValue l=JS_GetPropertyStr(c,ARG(1),"length");uint32_t k=(uint32_t)web_num(c,l,0);JS_FreeValue(c,l);if(k>(mode==0x8c8d?4u:32u))BAD(NO_VALUE);
    for(uint32_t i=0;i<k;i++){JSValue e=JS_GetPropertyUint32(c,ARG(1),i);p->captured[i]=web_js_dup(c,e);JS_FreeValue(c,e);if(!p->captured[i])return JS_EXCEPTION;p->capture_count++;}p->capture_apart=mode==0x8c8d;DONE;}
FN(counts){ME;JSValue o=JS_NewArray(c);JS_SetPropertyUint32(c,o,0,JS_NewInt64(c,(int64_t)g->passed));JS_SetPropertyUint32(c,o,1,JS_NewInt64(c,(int64_t)(g->feeding?g->fed/(g->feed_mode==4?3:g->feed_mode==1?2:1):g->written)));return o;} /* pixels drawn so far, primitives of the last transform feedback */
/* ---- the context ---- */
FN(extend){ME;g->extensions|=U(0);DONE;}
FN(complain){ME;gl_fail(g,U(0));DONE;}
FN(lose){gl_t *x=gl_of_js(c,self,0);if(!x)return JS_EXCEPTION;if(n){x->g->lost=JS_ToBool(c,a[0])>0;if(x->g->lost)x->g->error=0x9242;}return JS_NewBool(c,x->g->lost);}
FN(sizes){gl_t *x=gl_of_js(c,self,0);if(!x)return JS_EXCEPTION;int v[2]={x->g->w,x->g->h};return list(c,NULL,v,2);}
FN(context){ /* (prototype, canvas, version, width, height, alpha, depth, stencil, premultiplied, preserve, prototypes of the objects) */
    gl_t *x=calloc(1,sizeof(*x));JSValue r=JS_NewObjectProtoClass(c,ARG(0),gl_class);if(!x||JS_IsException(r)){free(x);JS_FreeValue(c,r);return JS_ThrowOutOfMemory(c);}
    x->refs=1;x->canvas=JS_UNDEFINED;for(int i=0;i<O_COUNT;i++)x->proto[i]=JS_UNDEFINED;JS_SetOpaque(r,x);
    int b[5];for(int i=0;i<5;i++)b[i]=JS_ToBool(c,ARG(5+i))>0;x->g=web_gl_create(I(2),I(3),I(4),b[0],b[1],b[2]);if(!x->g){JS_FreeValue(c,r);return JS_NULL;}
    x->g->premultiplied=(uint8_t)b[3];x->g->keep=(uint8_t)b[4];if(!web_canvas_gl(c,ARG(1),x->g)){JS_FreeValue(c,r);return JS_NULL;}
    x->canvas=JS_DupValue(c,ARG(1));for(uint32_t i=0;i<O_COUNT;i++)x->proto[i]=JS_GetPropertyUint32(c,ARG(10),i);return r;
}
#define D(name,args,f) JS_CFUNC_DEF(name,args,f)
#define M(name,args,f,m) JS_CFUNC_MAGIC_DEF(name,args,f,m)
#define KIND(name,k) M("create" name,k==O_SHADER,create,k),M("delete" name,1,destroy,k),M("is" name,1,is,k)
#define NUMBERS(suffix,w) M("uniform1" suffix,2,uniform,1|w<<4),M("uniform2" suffix,3,uniform,2|w<<4),M("uniform3" suffix,4,uniform,3|w<<4),M("uniform4" suffix,5,uniform,4|w<<4),M("uniform1" suffix "v",2,uniform_list,1|w<<4),M("uniform2" suffix "v",2,uniform_list,2|w<<4),M("uniform3" suffix "v",2,uniform_list,3|w<<4),M("uniform4" suffix "v",2,uniform_list,4|w<<4)
static const JSCFunctionListEntry first[]={
    KIND("Buffer",O_BUFFER),KIND("Texture",O_TEXTURE),KIND("Renderbuffer",O_RENDER),KIND("Framebuffer",O_FRAME),KIND("Shader",O_SHADER),KIND("Program",O_PROGRAM),
    D("activeTexture",1,tex_active),M("attachShader",2,attach,1),D("bindAttribLocation",3,bind_attrib),D("bindBuffer",2,bind_buffer),D("bindFramebuffer",2,frame_bind),D("bindRenderbuffer",2,render_bind),D("bindTexture",2,tex_bind),D("blendColor",4,blend_color),M("blendEquation",1,blend_equation,0),M("blendEquationSeparate",2,blend_equation,1),M("blendFunc",2,blend_func,0),M("blendFuncSeparate",4,blend_func,1),
    D("bufferData",3,buffer_data),D("bufferSubData",3,buffer_sub),D("checkFramebufferStatus",1,frame_status),D("clear",1,clear),D("clearColor",4,clear_color),M("clearDepth",1,one_value,0),M("clearStencil",1,one_value,1),D("colorMask",4,color_mask),D("compileShader",1,shader_compile),M("copyTexImage2D",8,tex_copy,0),M("copyTexSubImage2D",8,tex_copy,1),M("cullFace",1,one_value,2),M("depthFunc",1,one_value,4),M("depthMask",1,one_value,5),D("depthRange",2,depth_range),
    M("detachShader",2,attach,0),M("disable",1,turn,0),M("disableVertexAttribArray",1,attrib_on,0),M("drawArrays",3,draw_arrays,0),M("drawElements",4,draw_elements,0),M("enable",1,turn,1),M("enableVertexAttribArray",1,attrib_on,1),D("finish",0,nothing),D("flush",0,nothing),D("framebufferRenderbuffer",4,frame_render),D("framebufferTexture2D",5,frame_texture),M("frontFace",1,one_value,3),D("generateMipmap",1,tex_mipmap),D("getAttachedShaders",1,attached),M("getAttribLocation",2,where,0),D("getBufferParameter",2,buffer_param),
    D("getError",0,error),D("getFramebufferAttachmentParameter",3,frame_param),D("getProgramInfoLog",1,program_log),D("getProgramParameter",2,program_param),D("getRenderbufferParameter",2,render_param),D("getShaderInfoLog",1,shader_log),D("getShaderParameter",2,shader_param),D("getShaderSource",1,shader_text),D("getTexParameter",2,tex_param_get),D("getUniformLocation",2,uniform_place),D("hint",2,nothing),D("isEnabled",1,is_on),M("lineWidth",1,one_value,6),D("linkProgram",1,program_link),D("pixelStorei",2,pixel_store),M("polygonOffset",2,one_value,7),
    D("readPixels",7,read_pixels),M("renderbufferStorage",4,render_storage,0),D("sampleCoverage",2,nothing),D("scissor",4,scissor),D("shaderSource",2,shader_source),M("stencilFunc",3,stencil_func,0),M("stencilFuncSeparate",4,stencil_func,1),M("stencilMask",1,stencil_mask,0),M("stencilMaskSeparate",2,stencil_mask,1),M("stencilOp",3,stencil_op,0),M("stencilOpSeparate",4,stencil_op,1),D("texParameterf",3,tex_param),D("texParameteri",3,tex_param),
    NUMBERS("f",0),NUMBERS("i",1),M("uniformMatrix2fv",3,uniform_matrix,0x22),M("uniformMatrix3fv",3,uniform_matrix,0x33),M("uniformMatrix4fv",3,uniform_matrix,0x44),D("useProgram",1,program_use),D("validateProgram",1,nothing),
    M("vertexAttrib1f",2,attrib_value,1),M("vertexAttrib2f",3,attrib_value,2),M("vertexAttrib3f",4,attrib_value,3),M("vertexAttrib4f",5,attrib_value,4),M("vertexAttrib1fv",2,attrib_value,9),M("vertexAttrib2fv",2,attrib_value,10),M("vertexAttrib3fv",2,attrib_value,11),M("vertexAttrib4fv",2,attrib_value,12),M("vertexAttribPointer",6,attrib_pointer,0),D("viewport",4,viewport) };
static const JSCFunctionListEntry second[]={
    KIND("VertexArray",O_ARRAY),KIND("Sampler",O_SAMPLER),KIND("TransformFeedback",O_FEEDBACK),D("bindVertexArray",1,bind_array),D("bindSampler",2,sampler_bind),D("samplerParameteri",3,sampler_param),D("samplerParameterf",3,sampler_param),D("getSamplerParameter",2,sampler_get),D("bindTransformFeedback",2,feed_bind),M("beginTransformFeedback",1,feed,0),M("endTransformFeedback",0,feed,1),M("pauseTransformFeedback",0,feed,2),M("resumeTransformFeedback",0,feed,3),D("transformFeedbackVaryings",3,feed_names),
    D("copyBufferSubData",5,buffer_copy),D("getBufferSubData",3,buffer_get),D("blitFramebuffer",10,frame_blit),D("framebufferTextureLayer",5,frame_layer),D("invalidateFramebuffer",2,nothing),D("invalidateSubFramebuffer",6,nothing),D("readBuffer",1,read_buffer),M("renderbufferStorageMultisample",5,render_storage,1),M("texStorage2D",5,tex_storage,0),M("texStorage3D",6,tex_storage,1),M("copyTexSubImage3D",9,tex_copy,2),
    NUMBERS("ui",2),M("uniformMatrix2x3fv",3,uniform_matrix,0x23),M("uniformMatrix2x4fv",3,uniform_matrix,0x24),M("uniformMatrix3x2fv",3,uniform_matrix,0x32),M("uniformMatrix3x4fv",3,uniform_matrix,0x34),M("uniformMatrix4x2fv",3,uniform_matrix,0x42),M("uniformMatrix4x3fv",3,uniform_matrix,0x43),
    M("vertexAttribI4i",5,attrib_value,4|16),M("vertexAttribI4ui",5,attrib_value,4|16|32),M("vertexAttribI4iv",2,attrib_value,12|16),M("vertexAttribI4uiv",2,attrib_value,12|16|32),M("vertexAttribIPointer",5,attrib_pointer,1),D("vertexAttribDivisor",2,attrib_divisor),M("drawArraysInstanced",4,draw_arrays,1),M("drawElementsInstanced",5,draw_elements,1),M("drawRangeElements",6,draw_elements,2),D("drawBuffers",1,draw_buffers),
    M("clearBufferfv",3,clear_buffer,0),M("clearBufferiv",3,clear_buffer,1),M("clearBufferuiv",3,clear_buffer,2),M("clearBufferfi",4,clear_buffer,3),M("bindBufferBase",3,bind_part,0),M("bindBufferRange",5,bind_part,1),D("getIndexedParameter",2,state_at),D("getUniformIndices",2,uniform_indices),M("getUniformBlockIndex",2,where,2),D("uniformBlockBinding",3,block_bind),M("getFragDataLocation",2,where,1) };
static const JSCFunctionListEntry inside[]={D("state",1,state),D("upload",15,upload),M("active",2,active,1),M("activeAttribute",2,active,0),M("activeVarying",2,active,2),D("uniform",2,uniform_get),D("uniformInfo",3,uniform_info),D("blockInfo",3,block_info),D("attribute",2,attrib_get),D("extend",1,extend),D("fail",1,complain),D("lose",1,lose),D("sizes",0,sizes),D("counts",0,counts)};
static const JSCFunctionListEntry own[]={D("webgl",11,context)};
static void ids(void){JS_NewClassID(&gl_class);JS_NewClassID(&thing_class);}
/* The classes of QuickJS itself have the same numbers in every runtime. */
static void lists(JSContext *c){const int k[3]={JS_TYPED_ARRAY_FLOAT32,JS_TYPED_ARRAY_INT32,JS_TYPED_ARRAY_UINT32};JSValueConst none[3]={JS_UNDEFINED,JS_UNDEFINED,JS_UNDEFINED};for(int i=0;i<3;i++){JSValue v=JS_NewTypedArray(c,0,none,k[i]);__atomic_store_n(&list_class[i],JS_GetClassID(v),__ATOMIC_RELAXED);JS_FreeValue(c,v);}}
void web_add_gl(JSContext *c,JSValue to){
    static pthread_once_t once=PTHREAD_ONCE_INIT;pthread_once(&once,ids);JSRuntime *rt=JS_GetRuntime(c);
    if(!JS_IsRegisteredClass(rt,gl_class)){JSClassDef x={"WebGLRenderingContext",gl_gone,gl_mark,NULL,NULL},y={"WebGLObject",thing_gone,NULL,NULL,NULL};JS_NewClass(rt,gl_class,&x);JS_NewClass(rt,thing_class,&y);}
    WEB_LIST(c,to,own);lists(c);
#define PART(name,l) do{JSValue o=JS_NewObject(c);WEB_LIST(c,o,l);JS_SetPropertyStr(c,to,name,o);}while(0)
    PART("GL",first);PART("GL2",second);PART("InsideGL",inside);
}
