/* Textures of WebGL: formats, taking pixels in and out, smaller levels and
 * sampling. Every texture is kept as RGBA of bytes, floats or integers.
 * Interface: gl.h. */
#include "gl.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { BYTE=0x1400, UBYTE, SHORT, USHORT, INT_, UINT_, FLOAT_, HALF=0x140b, HALF_OES=0x8d61, U565=0x8363, U4444=0x8033, U5551=0x8034, U2101010=0x8368, U111110=0x8c3b, U5999=0x8c3e, U248=0x84fa, FU248=0x8dad,
    DEPTH_C=0x1902, RED_=0x1903, ALPHA_=0x1906, RGB_=0x1907, RGBA_=0x1908, LUM=0x1909, LUMA=0x190a, RG_=0x8227, DEPTH_S=0x84f9, RED_I=0x8d94, RG_I=0x8228, RGB_I=0x8d98, RGBA_I=0x8d99 };
#define B GL_KIND_BYTE
#define F GL_KIND_FLOAT
#define I GL_KIND_INT
#define U GL_KIND_UINT
#define D GL_KIND_DEPTH
static const gl_format_t formats[]={ /* the first with an internal format is the usual one */
    {RGBA_,B,15,0,1,0,RGBA_,UBYTE},{RGB_,B,7,0,1,0,RGB_,UBYTE},{LUM,B,7,0,0,0,LUM,UBYTE},{LUMA,B,15,0,0,0,LUMA,UBYTE},{ALPHA_,B,8,0,0,0,ALPHA_,UBYTE},
    {RGBA_,B,15,0,1,0,RGBA_,U4444},{RGBA_,B,15,0,1,0,RGBA_,U5551},{RGB_,B,7,0,1,0,RGB_,U565},{RGBA_,F,15,0,1,0,RGBA_,FLOAT_},{RGB_,F,7,0,1,0,RGB_,FLOAT_},{LUM,F,7,0,0,0,LUM,FLOAT_},{LUMA,F,15,0,0,0,LUMA,FLOAT_},{ALPHA_,F,8,0,0,0,ALPHA_,FLOAT_},
    {RGBA_,F,15,0,1,0,RGBA_,HALF_OES},{RGB_,F,7,0,1,0,RGB_,HALF_OES},{LUM,F,7,0,0,0,LUM,HALF_OES},{LUMA,F,15,0,0,0,LUMA,HALF_OES},{ALPHA_,F,8,0,0,0,ALPHA_,HALF_OES},
    {DEPTH_C,D,1,0,1,0,DEPTH_C,UINT_},{DEPTH_C,D,1,0,1,0,DEPTH_C,USHORT},{DEPTH_S,D,1,0,1,1,DEPTH_S,U248},
    {0x8229,B,1,0,1,0,RED_,UBYTE},{0x8f94,F,1,0,0,0,RED_,BYTE},{0x822d,F,1,0,1,0,RED_,HALF},{0x822d,F,1,0,1,0,RED_,FLOAT_},{0x822e,F,1,0,1,0,RED_,FLOAT_},{0x822b,B,3,0,1,0,RG_,UBYTE},{0x8f95,F,3,0,0,0,RG_,BYTE},{0x822f,F,3,0,1,0,RG_,HALF},{0x822f,F,3,0,1,0,RG_,FLOAT_},{0x8230,F,3,0,1,0,RG_,FLOAT_},
    {0x8051,B,7,0,1,0,RGB_,UBYTE},{0x8c41,B,7,1,0,0,RGB_,UBYTE},{0x8d62,B,7,0,1,0,RGB_,U565},{0x8d62,B,7,0,1,0,RGB_,UBYTE},{0x8f96,F,7,0,0,0,RGB_,BYTE},{0x8c3a,F,7,0,1,0,RGB_,U111110},{0x8c3a,F,7,0,1,0,RGB_,HALF},{0x8c3a,F,7,0,1,0,RGB_,FLOAT_},{0x8c3d,F,7,0,0,0,RGB_,U5999},{0x8c3d,F,7,0,0,0,RGB_,HALF},{0x8c3d,F,7,0,0,0,RGB_,FLOAT_},{0x881b,F,7,0,0,0,RGB_,HALF},{0x881b,F,7,0,0,0,RGB_,FLOAT_},{0x8815,F,7,0,0,0,RGB_,FLOAT_},
    {0x8058,B,15,0,1,0,RGBA_,UBYTE},{0x8c43,B,15,1,1,0,RGBA_,UBYTE},{0x8f97,F,15,0,0,0,RGBA_,BYTE},{0x8057,B,15,0,1,0,RGBA_,U5551},{0x8057,B,15,0,1,0,RGBA_,UBYTE},{0x8056,B,15,0,1,0,RGBA_,U4444},{0x8056,B,15,0,1,0,RGBA_,UBYTE},{0x8059,F,15,0,1,0,RGBA_,U2101010},{0x881a,F,15,0,1,0,RGBA_,HALF},{0x881a,F,15,0,1,0,RGBA_,FLOAT_},{0x8814,F,15,0,1,0,RGBA_,FLOAT_},
    {0x8231,I,1,0,1,0,RED_I,BYTE},{0x8232,U,1,0,1,0,RED_I,UBYTE},{0x8233,I,1,0,1,0,RED_I,SHORT},{0x8234,U,1,0,1,0,RED_I,USHORT},{0x8235,I,1,0,1,0,RED_I,INT_},{0x8236,U,1,0,1,0,RED_I,UINT_},
    {0x8237,I,3,0,1,0,RG_I,BYTE},{0x8238,U,3,0,1,0,RG_I,UBYTE},{0x8239,I,3,0,1,0,RG_I,SHORT},{0x823a,U,3,0,1,0,RG_I,USHORT},{0x823b,I,3,0,1,0,RG_I,INT_},{0x823c,U,3,0,1,0,RG_I,UINT_},
    {0x8d8f,I,7,0,0,0,RGB_I,BYTE},{0x8d7d,U,7,0,0,0,RGB_I,UBYTE},{0x8d89,I,7,0,0,0,RGB_I,SHORT},{0x8d77,U,7,0,0,0,RGB_I,USHORT},{0x8d83,I,7,0,0,0,RGB_I,INT_},{0x8d71,U,7,0,0,0,RGB_I,UINT_},
    {0x8d8e,I,15,0,1,0,RGBA_I,BYTE},{0x8d7c,U,15,0,1,0,RGBA_I,UBYTE},{0x8d88,I,15,0,1,0,RGBA_I,SHORT},{0x8d76,U,15,0,1,0,RGBA_I,USHORT},{0x8d82,I,15,0,1,0,RGBA_I,INT_},{0x8d70,U,15,0,1,0,RGBA_I,UINT_},{0x906f,U,15,0,1,0,RGBA_I,U2101010},
    {0x81a5,D,1,0,1,0,DEPTH_C,USHORT},{0x81a5,D,1,0,1,0,DEPTH_C,UINT_},{0x81a6,D,1,0,1,0,DEPTH_C,UINT_},{0x8cac,D,1,0,1,0,DEPTH_C,FLOAT_},{0x88f0,D,1,0,1,1,DEPTH_S,U248},{0x8cad,D,1,0,1,1,DEPTH_S,FU248},{0x8d48,D,0,0,1,1,0,0} };
#undef B
#undef F
#undef I
#undef U
#undef D
const gl_format_t *gl_format_of(uint32_t internal,uint32_t format,uint32_t type){
    for(size_t i=0;i<sizeof(formats)/sizeof(*formats);i++){const gl_format_t *f=&formats[i];if(f->internal!=internal)continue;if(!format||(f->format==format&&(f->type==type||(type==HALF&&f->type==HALF_OES))))return f;}
    return NULL;
}
size_t gl_pixel_size(const gl_format_t *f){return f->kind==GL_KIND_BYTE||f->kind==GL_KIND_DEPTH?4:16;}
void gl_image_free(gl_image_t *i){free(i->px);free(i->stencil);*i=(gl_image_t){0};}
int gl_image_new(gl_image_t *i,const gl_format_t *f,int w,int h,int d){
    gl_image_free(i);size_t n=(size_t)w*(size_t)h*(size_t)d;if(w<0||h<0||d<0||(d&&h&&(uint64_t)w*(uint64_t)h*(uint64_t)d>1u<<28))return 0;
    i->px=calloc(n+1,gl_pixel_size(f));if(f->stencil)i->stencil=calloc(n+1,1);
    if(!i->px||(f->stencil&&!i->stencil)){gl_image_free(i);return 0;}
    if(!(f->parts&8)&&f->kind<GL_KIND_DEPTH){if(f->kind==GL_KIND_BYTE)for(size_t k=0;k<n;k++)((uint8_t *)i->px)[k*4+3]=255;else for(size_t k=0;k<n;k++)if(f->kind==GL_KIND_FLOAT)((float *)i->px)[k*4+3]=1;else((uint32_t *)i->px)[k*4+3]=1;}
    i->w=w;i->h=h;i->d=d;return 1;
}
/* ---- pixels in and out ---- */
static int type_size(uint32_t t){switch(t){case BYTE:case UBYTE:return 1;case SHORT:case USHORT:case HALF:case HALF_OES:return 2;case FU248:return 8;case U565:case U4444:case U5551:return -2;case U2101010:case U111110:case U5999:case U248:return -4;default:return 4;}} /* <0: the whole pixel */
static int parts_of(uint32_t format){switch(format){case RED_:case RED_I:case LUM:case ALPHA_:case DEPTH_C:return 1;case RG_:case RG_I:case LUMA:return 2;case RGB_:case RGB_I:return 3;default:return 4;}}
static int pixel_bytes(uint32_t format,uint32_t type){int s=type_size(type);return s<0?-s:type==FU248?8:s*parts_of(format);}
static float half_to(uint32_t h){int e=(int)(h>>10&31);float m=(float)(h&1023),v=e==31?(m!=0?NAN:INFINITY):e?ldexpf(1024+m,e-25):ldexpf(m,-24);return h&0x8000?-v:v;}
static uint32_t half_of(float f){union { float f; uint32_t u; } v={f};uint32_t s=v.u>>16&0x8000,m=v.u&0x7fffff;int e=(int)(v.u>>23&255)-112;if(e>=31)return s|0x7c00|(f!=f?0x200:0);if(e<=0){if(e<-10)return s;m|=0x800000;int k=14-e;return s|(m>>k)|0;}return s|(uint32_t)e<<10|m>>13;}
static float small(uint32_t v,int bits){int e=(int)(v>>bits&31);float m=(float)(v&((1u<<bits)-1)),d=(float)(1u<<bits);return e==31?(m!=0?NAN:INFINITY):e?ldexpf(1+m/d,e-15):ldexpf(m/d,-14);}
static void unpack(const uint8_t *s,uint32_t format,uint32_t type,int whole,double o[4],uint32_t *stencil){ /* whole: integers as they are */
    double v[4]={0,0,0,1};int n=parts_of(format);uint32_t u=0;uint16_t h=0;o[0]=o[1]=o[2]=0;o[3]=1;
    switch(type){
    case U565:memcpy(&h,s,2);o[0]=(h>>11)/31.0;o[1]=(h>>5&63)/63.0;o[2]=(h&31)/31.0;return;
    case U4444:memcpy(&h,s,2);for(int i=0;i<4;i++)o[i]=(h>>(12-4*i)&15)/15.0;return;
    case U5551:memcpy(&h,s,2);for(int i=0;i<3;i++)o[i]=(h>>(11-5*i)&31)/31.0;o[3]=h&1;return;
    case U2101010:memcpy(&u,s,4);for(int i=0;i<3;i++)o[i]=(u>>(10*i)&1023)/(whole?1.0:1023.0);o[3]=(u>>30)/(whole?1.0:3.0);return;
    case U111110:memcpy(&u,s,4);o[0]=(double)small(u&2047,6);o[1]=(double)small(u>>11&2047,6);o[2]=(double)small(u>>22,5);return;
    case U5999:memcpy(&u,s,4);for(int i=0;i<3;i++)o[i]=ldexp(u>>(9*i)&511,(int)(u>>27)-24);return;
    case U248:memcpy(&u,s,4);o[0]=(u>>8)/16777215.0;*stencil=u&255;return;
    case FU248:{float f;memcpy(&f,s,4);memcpy(&u,s+4,4);o[0]=(double)f;*stencil=u&255;return;}
    default:break;
    }
    for(int i=0;i<n;i++)switch(type){
    case BYTE:v[i]=(int8_t)s[i];if(!whole)v[i]=fmax(-1,v[i]/127);break;
    case UBYTE:v[i]=s[i];if(!whole)v[i]/=255;break;
    case SHORT:{int16_t k;memcpy(&k,s+2*i,2);v[i]=k;break;}
    case USHORT:{uint16_t k;memcpy(&k,s+2*i,2);v[i]=k;if(format==DEPTH_C)v[i]/=65535;break;}
    case INT_:{int32_t k;memcpy(&k,s+4*i,4);v[i]=k;break;}
    case UINT_:{uint32_t k;memcpy(&k,s+4*i,4);v[i]=k;if(format==DEPTH_C)v[i]/=4294967295.0;break;}
    case HALF:case HALF_OES:{uint16_t k;memcpy(&k,s+2*i,2);v[i]=(double)half_to(k);break;}
    default:{float k;memcpy(&k,s+4*i,4);v[i]=(double)k;}
    }
    if(format==LUM)v[1]=v[2]=v[0];else if(format==LUMA){v[3]=v[1];v[1]=v[2]=v[0];}else if(format==ALPHA_){v[3]=v[0];v[0]=0;}
    memcpy(o,v,sizeof(v));
}
static void store(const gl_format_t *f,void *px,size_t at,const double *v){
    switch(f->kind){
    case GL_KIND_BYTE:{uint8_t *p=(uint8_t *)px+at*4;for(int i=0;i<4;i++)p[i]=(uint8_t)(v[i]<=0||v[i]!=v[i]?0:v[i]>=1?255:v[i]*255+0.5);break;}
    case GL_KIND_FLOAT:{float *p=(float *)px+at*4;for(int i=0;i<4;i++)p[i]=(float)v[i];break;}
    case GL_KIND_DEPTH:((float *)px)[at]=(float)fmax(0,fmin(1,v[0]));break;
    case GL_KIND_INT:{int32_t *p=(int32_t *)px+at*4;for(int i=0;i<4;i++)p[i]=(int32_t)v[i];break;}
    default:{uint32_t *p=(uint32_t *)px+at*4;for(int i=0;i<4;i++)p[i]=(uint32_t)v[i];}
    }
}
static void fill(web_gl_t *g,gl_image_t *o,const gl_format_t *f,int x,int y,int z,int w,int h,int d,uint32_t format,uint32_t type,const uint8_t *s,size_t size,int picture){
    if(w<=0||h<=0||d<=0||!s)return;
    int bytes=picture?4:pixel_bytes(format,type);size_t row=(size_t)(!picture&&g->unpack_row>0?g->unpack_row:w)*(size_t)bytes,rows=(size_t)(!picture&&g->unpack_height>0?g->unpack_height:h);
    if(!picture){size_t a=(size_t)g->unpack_align;row=(row+a-1)/a*a;s+=0;}
    size_t start=picture?0:(size_t)g->unpack_images*rows*row+(size_t)g->unpack_rows*row+(size_t)(g->unpack_columns*bytes),need=start+((size_t)(d-1)*rows+(size_t)(h-1))*row+(size_t)w*(size_t)bytes;
    if(need>size){gl_fail(g,0x502);return;}
    int whole=f->kind==GL_KIND_INT||f->kind==GL_KIND_UINT,flip=g->flip,multiply=g->multiply,direct=f->kind==GL_KIND_BYTE&&(picture||(format==RGBA_&&type==UBYTE))&&!multiply&&f->parts==15;
    /* in a picture the first row is the upper one, in the data as well: both stay as they are, unless asked to be turned */
    for(int q=0;q<d;q++)for(int r=0;r<h;r++){
        const uint8_t *p=s+start+((size_t)q*rows+(size_t)(flip?h-1-r:r))*row;size_t at=((size_t)(z+q)*(size_t)o->h+(size_t)(y+r))*(size_t)o->w+(size_t)x;
        if(direct){memcpy((uint8_t *)o->px+at*4,p,(size_t)w*4);continue;}
        for(int c=0;c<w;c++,p+=bytes){
            double v[4];uint32_t st=0;unpack(p,picture?RGBA_:format,picture?UBYTE:type,whole,v,&st);
            if(multiply&&!whole)for(int i=0;i<3;i++)v[i]*=v[3];
            if(picture){if(format==LUM||format==LUMA)v[1]=v[2]=v[0];if(format==ALPHA_)v[0]=v[1]=v[2]=0;if(format==RED_||format==RG_)v[2]=0;if(format==RED_)v[1]=0;}
            if(!(f->parts&8))v[3]=1;
            store(f,o->px,at+(size_t)c,v);if(o->stencil)o->stencil[at+(size_t)c]=(uint8_t)st;
        }
    }
}
gl_texture_t *gl_bound(web_gl_t *g,uint32_t target,int *face){
    int k=target==0xde1?0:target==0x8513||(target>=0x8515&&target<=0x851a)?1:g->version>1&&target==0x806f?2:g->version>1&&target==0x8c1a?3:-1;if(k<0){gl_fail(g,0x500);return NULL;}
    if(face)*face=target>=0x8515&&target<=0x851a?(int)(target-0x8515):0;
    gl_texture_t *t=gl_of(&g->textures,g->units[g->unit][k]);if(!t)gl_fail(g,0x502);
    return t;
}
static int good_size(web_gl_t *g,uint32_t target,int level,int w,int h,int d){
    int most=target==0x806f||target==0x8c1a?2048:8192;if(level<0||level>=GL_LEVELS||w<0||h<0||d<0||w>most||h>most||d>2048||(target>=0x8515&&target<=0x851a&&w!=h)){gl_fail(g,0x501);return 0;}
    return 1;
}
void gl_tex_image(web_gl_t *g,uint32_t target,int level,uint32_t internal,int w,int h,int d,uint32_t format,uint32_t type,const uint8_t *data,size_t size,int picture){
    int face;gl_texture_t *t=gl_bound(g,target,&face);if(!t||!good_size(g,target,level,w,h,d))return;
    const gl_format_t *f=gl_format_of(internal,format,type);if(!f){gl_fail(g,gl_format_of(internal,0,0)?0x502:0x501);return;}
    if(t->fixed){gl_fail(g,0x502);return;}
    if(!gl_image_new(&t->level[face][level],f,w,h,d)){gl_fail(g,0x505);return;}
    t->format=f;fill(g,&t->level[face][level],f,0,0,0,w,h,d,format,type,data,size,picture);
}
void gl_tex_sub(web_gl_t *g,uint32_t target,int level,int x,int y,int z,int w,int h,int d,uint32_t format,uint32_t type,const uint8_t *data,size_t size,int picture){
    int face;gl_texture_t *t=gl_bound(g,target,&face);if(!t||!good_size(g,target,level,w,h,d))return;
    gl_image_t *o=&t->level[face][level];if(!o->px||!t->format){gl_fail(g,0x502);return;}
    if(x<0||y<0||z<0||x>o->w-w||y>o->h-h||z>o->d-d){gl_fail(g,0x501);return;}
    if(!gl_format_of(t->format->internal,format,type)){gl_fail(g,0x502);return;}
    fill(g,o,t->format,x,y,z,w,h,d,format,type,data,size,picture);
}
void gl_tex_storage(web_gl_t *g,uint32_t target,int levels,uint32_t internal,int w,int h,int d){
    gl_texture_t *t=gl_bound(g,target,NULL);const gl_format_t *f=gl_format_of(internal,0,0);if(!t)return;
    if(!f||internal<0x1910){gl_fail(g,0x500);return;}
    if(levels<1||levels>GL_LEVELS||w<1||h<1||d<1){gl_fail(g,0x501);return;}
    if(t->fixed){gl_fail(g,0x502);return;}
    int faces=target==0x8513?6:1;for(int k=0;k<faces;k++)for(int i=0;i<levels;i++){int q=w>>i,r=h>>i,s=target==0x806f?d>>i:d;if(!gl_image_new(&t->level[k][i],f,q?q:1,r?r:1,s?s:1)){gl_fail(g,0x505);return;}}
    t->fixed=levels;t->format=f;
}
static void fetch(const gl_format_t *f,const gl_image_t *i,int layer,int x,int y,double v[4]){
    size_t at=((size_t)layer*(size_t)i->h+(size_t)y)*(size_t)i->w+(size_t)x;
    switch(f->kind){
    case GL_KIND_BYTE:for(int k=0;k<4;k++)v[k]=((uint8_t *)i->px)[at*4+(size_t)k]/255.0;break;
    case GL_KIND_FLOAT:for(int k=0;k<4;k++)v[k]=(double)((float *)i->px)[at*4+(size_t)k];break;
    case GL_KIND_DEPTH:v[0]=(double)((float *)i->px)[at];v[1]=v[2]=0;v[3]=1;break;
    case GL_KIND_INT:for(int k=0;k<4;k++)v[k]=((int32_t *)i->px)[at*4+(size_t)k];break;
    default:for(int k=0;k<4;k++)v[k]=((uint32_t *)i->px)[at*4+(size_t)k];
    }
}
void gl_tex_copy(web_gl_t *g,uint32_t target,int level,uint32_t internal,int x,int y,int z,int sx,int sy,int w,int h,int whole){
    int face;gl_texture_t *t=gl_bound(g,target,&face);gl_target_t s;if(!t||!good_size(g,target,level,w,h,1))return;
    if(gl_frame_status(g,g->frame_read)!=0x8cd5){gl_fail(g,0x506);return;}
    if(!gl_target_of(g,0,0,&s)||s.format->kind>=GL_KIND_DEPTH){gl_fail(g,0x502);return;}
    gl_image_t *o=&t->level[face][level];
    if(whole){const gl_format_t *f=gl_format_of(internal,0,0);if(!f){gl_fail(g,0x500);return;}if(t->fixed){gl_fail(g,0x502);return;}if(!gl_image_new(o,f,w,h,1)){gl_fail(g,0x505);return;}t->format=f;}
    else if(!o->px){gl_fail(g,0x502);return;}else if(x<0||y<0||z<0||x>o->w-w||y>o->h-h||z>=o->d){gl_fail(g,0x501);return;}
    for(int r=0;r<h;r++)for(int c=0;c<w;c++){
        int a=sx+c,b=sy+r;if(a<0||b<0||a>=s.image->w||b>=s.image->h)continue;
        double v[4];fetch(s.format,s.image,s.layer,a,b,v);uint32_t q=t->format->format;if(q==LUM||q==LUMA)v[1]=v[2]=v[0];
        if(q==ALPHA_)v[0]=v[1]=v[2]=0;
        if(!(t->format->parts&8))v[3]=1;
        store(t->format,o->px,((size_t)z*(size_t)o->h+(size_t)(y+r))*(size_t)o->w+(size_t)(x+c),v);
    }
}
static double linear_of(double v){return v<=0.04045?v/12.92:pow((v+0.055)/1.055,2.4);}
static double srgb_of(double v){return v<=0.0031308?v*12.92:1.055*pow(v,1/2.4)-0.055;}
void gl_mipmap(web_gl_t *g,uint32_t target){
    gl_texture_t *t=gl_bound(g,target,NULL);if(!t)return;
    const gl_image_t *b=&t->level[0][t->base<GL_LEVELS?t->base:0];if(!b->px||!b->w||!b->h||(g->version<2&&((b->w&(b->w-1))||(b->h&(b->h-1))))||t->format->kind>GL_KIND_FLOAT){gl_fail(g,0x502);return;}
    for(int face=0;face<(target==0x8513?6:1);face++)for(int k=t->base;k+1<GL_LEVELS;k++){
        const gl_image_t *s=&t->level[face][k];int deep=target==0x806f;if(!s->px||(s->w<=1&&s->h<=1&&(!deep||s->d<=1)))break;
        if(t->fixed&&k+1>=t->fixed)break;
        gl_image_t *o=&t->level[face][k+1];int w=s->w>1?s->w/2:1,h=s->h>1?s->h/2:1,d=deep&&s->d>1?s->d/2:s->d;if(!gl_image_new(o,t->format,w,h,d)){gl_fail(g,0x505);return;}
        for(int z=0;z<d;z++)for(int y=0;y<h;y++)for(int x=0;x<w;x++){
            int x1=s->w>1?2*x+1:x,y1=s->h>1?2*y+1:y,x0=s->w>1?2*x:x,y0=s->h>1?2*y:y;size_t at=((size_t)z*(size_t)h+(size_t)y)*(size_t)w+(size_t)x;
            if(t->format->kind==GL_KIND_BYTE&&!t->format->srgb&&!deep){const uint8_t *p=(const uint8_t *)s->px+(size_t)z*(size_t)s->h*(size_t)s->w*4;for(int c=0;c<4;c++)((uint8_t *)o->px)[at*4+(size_t)c]=(uint8_t)((p[((size_t)y0*(size_t)s->w+(size_t)x0)*4+(size_t)c]+p[((size_t)y0*(size_t)s->w+(size_t)x1)*4+(size_t)c]+p[((size_t)y1*(size_t)s->w+(size_t)x0)*4+(size_t)c]+p[((size_t)y1*(size_t)s->w+(size_t)x1)*4+(size_t)c]+2)>>2);continue;}
            double sum[4]={0};int n=deep&&s->d>1?8:4;for(int q=0;q<n;q++){double v[4];fetch(t->format,s,deep&&s->d>1?2*z+(q>>2):z,q&1?x1:x0,q&2?y1:y0,v);for(int c=0;c<4;c++)sum[c]+=t->format->srgb&&c<3?linear_of(v[c]):v[c];}
            for(int c=0;c<4;c++){sum[c]/=n;if(t->format->srgb&&c<3)sum[c]=srgb_of(sum[c]);}
            store(t->format,o->px,at,sum);
        }
    }
}
void gl_read(web_gl_t *g,int x,int y,int w,int h,uint32_t format,uint32_t type,uint8_t *to,size_t size){
    gl_target_t s;if(!g->frame_read)gl_fresh(g);
    if(gl_frame_status(g,g->frame_read)!=0x8cd5){gl_fail(g,0x506);return;}
    if(!gl_target_of(g,0,0,&s)||s.format->kind>=GL_KIND_DEPTH){gl_fail(g,0x502);return;}
    if(w<0||h<0){gl_fail(g,0x501);return;}
    int bytes=pixel_bytes(format,type),n=parts_of(format),whole=s.format->kind>=GL_KIND_INT,ask=format>=RED_I||format==RG_I;if(!w||!h)return;
    if(whole!=ask||(type!=UBYTE&&type!=FLOAT_&&type!=HALF&&type!=HALF_OES&&!whole&&type!=U565&&type!=U4444&&type!=U5551)||(type==UBYTE&&s.format->kind==GL_KIND_FLOAT&&g->version>1&&0)){gl_fail(g,0x502);return;}
    size_t a=(size_t)g->pack_align,row=(size_t)(g->pack_row>0?g->pack_row:w)*(size_t)bytes;row=(row+a-1)/a*a;size_t start=(size_t)g->pack_rows*row+(size_t)(g->pack_columns*bytes);
    if(start+(size_t)(h-1)*row+(size_t)w*(size_t)bytes>size){gl_fail(g,0x502);return;}
    for(int r=0;r<h;r++)for(int c=0;c<w;c++){
        int sx=x+c,sy=y+r;if(sx<0||sy<0||sx>=s.image->w||sy>=s.image->h)continue;
        uint8_t *p=to+start+(size_t)r*row+(size_t)(c*bytes);
        if(type==UBYTE&&format==RGBA_&&s.format->kind==GL_KIND_BYTE){memcpy(p,(uint8_t *)s.image->px+(((size_t)s.layer*(size_t)s.image->h+(size_t)sy)*(size_t)s.image->w+(size_t)sx)*4,4);continue;}
        double v[4];fetch(s.format,s.image,s.layer,sx,sy,v);if(format==ALPHA_)v[0]=v[3];
#define Q(k,m) ((uint32_t)(fmax(0,fmin(1,v[k]))*(m)+0.5))
        if(type==U565||type==U4444||type==U5551){uint16_t q=(uint16_t)(type==U565?Q(0,31)<<11|Q(1,63)<<5|Q(2,31):type==U4444?Q(0,15)<<12|Q(1,15)<<8|Q(2,15)<<4|Q(3,15):Q(0,31)<<11|Q(1,31)<<6|Q(2,31)<<1|Q(3,1));memcpy(p,&q,2);continue;}
        for(int k=0;k<n;k++){
            if(type==FLOAT_){float q=(float)v[k];memcpy(p+4*k,&q,4);}else if(type==HALF||type==HALF_OES){uint16_t q=(uint16_t)half_of((float)v[k]);memcpy(p+2*k,&q,2);}
            else if(type==UBYTE)p[k]=whole?(uint8_t)v[k]:(uint8_t)Q(k,255);else if(type==BYTE)p[k]=(uint8_t)(int8_t)v[k];
            else if(type==SHORT||type==USHORT){uint16_t q=(uint16_t)(int32_t)v[k];memcpy(p+2*k,&q,2);}else{uint32_t q=v[k]<0?(uint32_t)(int32_t)v[k]:(uint32_t)v[k];memcpy(p+4*k,&q,4);}
        }
#undef Q
    }
}
void gl_blit(web_gl_t *g,const int f[4],const int t[4],uint32_t mask,int linear){
    if(gl_frame_status(g,g->frame_read)!=0x8cd5||gl_frame_status(g,g->frame_draw)!=0x8cd5){gl_fail(g,0x506);return;}
    for(int part=0;part<3;part++){
        if(!(mask&(part==0?0x4000u:part==1?0x100u:0x400u)))continue;
        gl_target_t s,d;if(!gl_target_of(g,0,part?-part:0,&s))continue;
        for(int k=0;k<(part?1:8);k++){
            if(!gl_target_of(g,1,part?-part:k,&d))continue;
            int x0=t[0]<t[2]?t[0]:t[2],x1=t[0]<t[2]?t[2]:t[0],y0=t[1]<t[3]?t[1]:t[3],y1=t[1]<t[3]?t[3]:t[1];
            int ax=0,ay=0,bx=d.image->w,by=d.image->h;if(g->scissor){ax=g->cut[0]>0?g->cut[0]:0;ay=g->cut[1]>0?g->cut[1]:0;if(g->cut[0]+g->cut[2]<bx)bx=g->cut[0]+g->cut[2];if(g->cut[1]+g->cut[3]<by)by=g->cut[1]+g->cut[3];}
            for(int y=y0<ay?ay:y0;y<y1&&y<by;y++)for(int x=x0<ax?ax:x0;x<x1&&x<bx;x++){
                double u=f[0]+(x+0.5-t[0])*(f[2]-f[0])/(t[2]-t[0]),v=f[1]+(y+0.5-t[1])*(f[3]-f[1])/(t[3]-t[1]);int sx=(int)floor(u),sy=(int)floor(v);if(sx<0||sy<0||sx>=s.image->w||sy>=s.image->h)continue;
                size_t to=((size_t)d.layer*(size_t)d.image->h+(size_t)y)*(size_t)d.image->w+(size_t)x,from=((size_t)s.layer*(size_t)s.image->h+(size_t)sy)*(size_t)s.image->w+(size_t)sx;
                if(part==2){if(d.image->stencil&&s.image->stencil)d.image->stencil[to]=s.image->stencil[from];continue;}
                if(part==1){((float *)d.image->px)[to]=((float *)s.image->px)[from];continue;}
                double c[4];fetch(s.format,s.image,s.layer,sx,sy,c);
                if(linear&&s.format->kind<=GL_KIND_FLOAT){
                    double fu=u-0.5-floor(u-0.5),fv=v-0.5-floor(v-0.5),sum[4]={0};int lx=(int)floor(u-0.5),ly=(int)floor(v-0.5);
                    for(int q=0;q<4;q++){int px=lx+(q&1),py=ly+(q>>1);px=px<0?0:px>=s.image->w?s.image->w-1:px;py=py<0?0:py>=s.image->h?s.image->h-1:py;double e[4];fetch(s.format,s.image,s.layer,px,py,e);double w=(q&1?fu:1-fu)*(q&2?fv:1-fv);for(int i=0;i<4;i++)sum[i]+=e[i]*w;}
                    memcpy(c,sum,sizeof(c));
                }
                if(!(d.format->parts&8))c[3]=1;
                store(d.format,d.image->px,to,c);
            }
        }
    }
    g->drawn=1;
}
/* ---- sampling ---- */
static int whole_of(const gl_texture_t *t,const gl_filter_t *f,int version){ /* the last level, -1: the texture can't be used */
    int b=t->base<GL_LEVELS?t->base:GL_LEVELS-1;const gl_image_t *i=&t->level[0][b];if(!i->px||!i->w||!i->h||!t->format)return -1;
    if(t->target==0x8513)for(int k=1;k<6;k++)if(t->level[k][b].w!=i->w||t->level[k][b].h!=i->h||!t->level[k][b].px)return -1;
    int mips=f->min>0x2601;if(version<2&&((i->w&(i->w-1))||(i->h&(i->h-1)))&&(mips||f->wrap[0]!=0x812f||f->wrap[1]!=0x812f))return -1;
    if((t->format->kind==GL_KIND_INT||t->format->kind==GL_KIND_UINT)&&(f->mag!=0x2600||(f->min!=0x2600&&f->min!=0x2700)))return -1;
    if(!mips)return b;
    int w=i->w,h=i->h,d=t->target==0x806f?i->d:1,last=b;while((w>1||h>1||d>1)&&last<t->most&&last+1<GL_LEVELS){w=w>1?w/2:1;h=h>1?h/2:1;d=d>1?d/2:1;last++;for(int k=0;k<(t->target==0x8513?6:1);k++){const gl_image_t *n=&t->level[k][last];if(!n->px||n->w!=w||n->h!=h)return t->fixed?last-1:-1;}}
    return last;
}
gl_sampler_view_t gl_view_of(web_gl_t *g,int unit,int form){
    gl_sampler_view_t v={0};if(unit<0||unit>=32)return v;
    gl_texture_t *t=gl_of(&g->textures,g->units[unit][form==GL_S_CUBE?1:form==GL_S_3D?2:form==GL_S_ARRAY?3:0]);if(!t)return v;
    gl_filter_t *own=gl_of(&g->samplers,g->unit_sampler[unit]);v.f=own?own:&t->filter;v.last=whole_of(t,v.f,g->version);if(v.last>=0)v.t=t;
    return v;
}
static inline int wrap(int i,int n,uint32_t how){
    if(how==0x2901){if((n&(n-1))==0)return i&(n-1);i%=n;return i<0?i+n:i;}
    if(how==0x8370){int k=2*n;i%=k;if(i<0)i+=k;return i<n?i:k-1-i;}
    return i<0?0:i>=n?n-1:i;
}
static float to_linear[256];
static inline void texel(const gl_format_t *f,const gl_image_t *i,int x,int y,int z,float *v){
    size_t at=((size_t)z*(size_t)i->h+(size_t)y)*(size_t)i->w+(size_t)x;
    if(f->kind==GL_KIND_BYTE){const uint8_t *p=(const uint8_t *)i->px+at*4;if(f->srgb)for(int k=0;k<3;k++)v[k]=to_linear[p[k]];else for(int k=0;k<3;k++)v[k]=(float)p[k]*(1/255.f);v[3]=(float)p[3]*(1/255.f);}
    else if(f->kind==GL_KIND_DEPTH){v[0]=((const float *)i->px)[at];v[1]=v[2]=f->format==DEPTH_C&&f->internal==DEPTH_C?v[0]:0;v[3]=1;}
    else memcpy(v,(const float *)i->px+at*4,16);
}
static inline float passes(uint32_t func,float ref,float v){switch(func){case 0x200:return 0;case 0x201:return ref<v;case 0x202:return ref==v;case 0x203:return ref<=v;case 0x204:return ref>v;case 0x205:return ref!=v;case 0x206:return ref>=v;default:return 1;}}
typedef struct { const gl_texture_t *t; const gl_filter_t *f; int form,shadow,face,ox,oy,oz; float u,v,w,ref; } spot_t;
static inline int down(float v){int i=(int)v;return i-(v<(float)i);}
static void level_at(const spot_t *s,int level,int linear,float *o){
    const gl_format_t *f=s->t->format;const gl_image_t *i=&s->t->level[s->face][level];const uint32_t *w=s->f->wrap;
    float u=s->u*(float)i->w,v=s->v*(float)i->h;int z=0;if(!(fabsf(u)<1e8f)||!(fabsf(v)<1e8f)){u=v=0;}
    if(s->form==GL_S_ARRAY){z=down(s->w+0.5f);z=z<0?0:z>=i->d?i->d-1:z;}
    if(!linear){
        int x=wrap(down(u)+s->ox,i->w,w[0]),y=wrap(down(v)+s->oy,i->h,w[1]);if(s->form==GL_S_3D)z=wrap(down(s->w*(float)i->d)+s->oz,i->d,w[2]);
        texel(f,i,x,y,z,o);if(s->shadow)o[0]=passes(s->f->function,s->ref,o[0]);
        return;
    }
    u-=0.5f;v-=0.5f;int x=down(u),y=down(v);float a=u-(float)x,b=v-(float)y;x+=s->ox;y+=s->oy;
    int x0=wrap(x,i->w,w[0]),x1=wrap(x+1,i->w,w[0]),y0=wrap(y,i->h,w[1]),y1=wrap(y+1,i->h,w[1]);
    if(f->kind==GL_KIND_BYTE&&!f->srgb&&s->form!=GL_S_3D){
        const uint8_t *p=(const uint8_t *)i->px+(size_t)z*(size_t)i->h*(size_t)i->w*4,*p0=p+(size_t)y0*(size_t)i->w*4,*p1=p+(size_t)y1*(size_t)i->w*4;float k0=(1-a)*(1-b)*(1/255.f),k1=a*(1-b)*(1/255.f),k2=(1-a)*b*(1/255.f),k3=a*b*(1/255.f);
        for(int k=0;k<4;k++)o[k]=(float)p0[x0*4+k]*k0+(float)p0[x1*4+k]*k1+(float)p1[x0*4+k]*k2+(float)p1[x1*4+k]*k3;
        return;
    }
    int layers=1,zz[2]={z,z};float c=0;if(s->form==GL_S_3D){float q=s->w*(float)i->d-0.5f;int l=down(q);c=q-(float)l;zz[0]=wrap(l+s->oz,i->d,w[2]);zz[1]=wrap(l+1+s->oz,i->d,w[2]);layers=2;}
    o[0]=o[1]=o[2]=o[3]=0;
    for(int l=0;l<layers;l++){
        float e[4][4];texel(f,i,x0,y0,zz[l],e[0]);texel(f,i,x1,y0,zz[l],e[1]);texel(f,i,x0,y1,zz[l],e[2]);texel(f,i,x1,y1,zz[l],e[3]);if(s->shadow)for(int k=0;k<4;k++)e[k][0]=passes(s->f->function,s->ref,e[k][0]);
        float m=layers==1?1:l?c:1-c,k0=(1-a)*(1-b)*m,k1=a*(1-b)*m,k2=(1-a)*b*m,k3=a*b*m;for(int k=0;k<4;k++)o[k]+=e[0][k]*k0+e[1][k]*k1+e[2][k]*k2+e[3][k]*k3;
    }
}
static int face_of(float x,float y,float z){float a=fabsf(x),b=fabsf(y),c=fabsf(z);return a>=b&&a>=c?(x<0):b>=c?2+(y<0):4+(z<0);}
static void on_face(int f,float x,float y,float z,float *u,float *v){
    float m,s,t;switch(f){case 0:m=x;s=-z;t=-y;break;case 1:m=-x;s=z;t=-y;break;case 2:m=y;s=x;t=z;break;case 3:m=-y;s=x;t=-z;break;case 4:m=z;s=x;t=-y;break;default:m=-z;s=-x;t=-y;}
    m=m>1e-20f?m:1e-20f;*u=0.5f*(s/m+1);*v=0.5f*(t/m+1);
}
static const gl_sampler_view_t *unit_of(const gl_sampler_view_t *units,const gl_lane_t *at,const gl_run_t *t,int form){int l=0;while(l<GL_LANES-1&&!t->alive[l])l++;uint32_t u=at->u[l];return u<32?&units[u+32u*(uint32_t)form]:NULL;}
void gl_sample(const gl_sampler_view_t *units,const gl_ins_t *i,gl_run_t *t){
    const gl_lane_t *p=t->r+i->a,*e=t->r+i->c;gl_lane_t *d=t->r+i->d,out[4];int s=i->x>>GL_TEX_FORM&31,form=s&3,shadow=s&GL_S_SHADOW,flags=i->x;
    const gl_sampler_view_t *v=unit_of(units,t->r+i->b,t,form);
    if(!v||!v->t){for(int l=0;l<GL_LANES;l++){d[0].u[l]=d[1].u[l]=d[2].u[l]=0;if(s&(GL_S_INT|GL_S_UINT))d[3].u[l]=1;else d[3].f[l]=1;}return;}
    const gl_texture_t *x=v->t;const gl_filter_t *f=v->f;int base=x->base<GL_LEVELS?x->base:0;const gl_image_t *b=&x->level[0][base];spot_t q={.t=x,.f=f,.form=form,.shadow=shadow!=0};
    if(flags&GL_TEX_OFFSET){q.ox=(int)((uint32_t)i->x<<12)>>28;q.oy=(int)((uint32_t)i->x<<8)>>28;q.oz=(int)((uint32_t)i->x<<4)>>28;}
    if(flags&GL_TEX_FETCH){
        for(int l=0;l<GL_LANES;l++){
            float o[4]={0};int k=base+e->i[l],px=p[0].i[l]+q.ox,py=p[1].i[l]+q.oy,pz=form==GL_S_2D?0:p[2].i[l];const gl_image_t *m=k>=0&&k<GL_LEVELS?&x->level[0][k]:NULL;
            if(t->alive[l]&&m&&m->px&&px>=0&&py>=0&&pz>=0&&px<m->w&&py<m->h&&pz<m->d)texel(x->format,m,px,py,pz,o);
            for(int c=0;c<4;c++)out[c].f[l]=o[c];
        }
        memcpy(d,out,sizeof(out));return;
    }
    float lod[GL_LANES];int mips=f->min>0x2601,explicit_=flags&GL_TEX_LOD,need=mips||((f->min==0x2600)!=(f->mag==0x2600));float w=(float)b->w,h=(float)b->h;
    if(explicit_)for(int l=0;l<GL_LANES;l++)lod[l]=e->f[l];
    else if(!need)memset(lod,0,sizeof(lod));
    else for(int l=0;l<GL_LANES;l++){
        float ux,vx,uy,vy,r;
        if(flags&GL_TEX_GRAD){
            if(form==GL_S_CUBE){float a=fabsf(p[0].f[l]),c=fabsf(p[1].f[l]),z=fabsf(p[2].f[l]),m=fmaxf(a,fmaxf(c,z));m=m>0?0.5f/m:0;r=0;for(int k=0;k<2;k++){float s2=0;for(int c2=0;c2<3;c2++){float g=e[k*3+c2].f[l]*m*w;s2+=g*g;}if(s2>r)r=s2;}lod[l]=r>0?0.5f*log2f(r):-100;continue;}
            ux=e[0].f[l]*w;vx=e[1].f[l]*h;uy=e[3].f[l]*w;vy=e[4].f[l]*h;if(form==GL_S_2D){uy=e[2].f[l]*w;vy=e[3].f[l]*h;}
        }else{
            int k=l&~9;if(l!=k){lod[l]=lod[k];continue;} /* one for the four pixels */
            if(form==GL_S_CUBE){
                int c=face_of(p[0].f[k],p[1].f[k],p[2].f[k]);float u0,v0,u1,v1,u2,v2;on_face(c,p[0].f[k],p[1].f[k],p[2].f[k],&u0,&v0);on_face(c,p[0].f[k+1],p[1].f[k+1],p[2].f[k+1],&u1,&v1);on_face(c,p[0].f[k+8],p[1].f[k+8],p[2].f[k+8],&u2,&v2);
                ux=(u1-u0)*w;vx=(v1-v0)*h;uy=(u2-u0)*w;vy=(v2-v0)*h;
            }else{ux=(p[0].f[k+1]-p[0].f[k])*w;vx=(p[1].f[k+1]-p[1].f[k])*h;uy=(p[0].f[k+8]-p[0].f[k])*w;vy=(p[1].f[k+8]-p[1].f[k])*h;}
        }
        float r1=ux*ux+vx*vx,r2=uy*uy+vy*vy;r=r1>r2?r1:r2;lod[l]=r>0?0.5f*log2f(r):-100;
    }
    if(flags&GL_TEX_BIAS)for(int l=0;l<GL_LANES;l++)lod[l]+=e->f[l];
    for(int l=0;l<GL_LANES;l++){
        if(!t->alive[l]){for(int c=0;c<4;c++)out[c].u[l]=0;continue;}
        float o[4],a[4],k=lod[l];k=k<f->lod_min?f->lod_min:k>f->lod_max?f->lod_max:k!=k?0:k;
        if(form==GL_S_CUBE){q.face=face_of(p[0].f[l],p[1].f[l],p[2].f[l]);on_face(q.face,p[0].f[l],p[1].f[l],p[2].f[l],&q.u,&q.v);}
        else{q.u=p[0].f[l];q.v=p[1].f[l];if(form!=GL_S_2D)q.w=p[2].f[l];}
        if(shadow){float z=p[form==GL_S_2D?2:3].f[l];q.ref=z<0?0:z>1?1:z;q.shadow=f->compare==0x884e;}
        if(k<=0)level_at(&q,base,f->mag==0x2601,o);
        else if(!mips)level_at(&q,base,f->min==0x2601,o);
        else{
            int lin=f->min==0x2701||f->min==0x2703,most=v->last-base;if(k>(float)most)k=(float)most;
            if(f->min<0x2702)level_at(&q,base+(int)(k+0.5f),lin,o);
            else{int n=(int)k;float m=k-(float)n;level_at(&q,base+n,lin,o);if(m>0.004f&&n<most){level_at(&q,base+n+1,lin,a);for(int c=0;c<4;c++)o[c]+=(a[c]-o[c])*m;}}
        }
        for(int c=0;c<4;c++)out[c].f[l]=o[c];
    }
    memcpy(d,out,sizeof(out));
}
void gl_sample_size(const gl_sampler_view_t *units,const gl_ins_t *i,gl_run_t *t){
    gl_lane_t o[3];memset(o,0,sizeof(o));int n=i->n;
    for(int form=0;form<4;form++){ /* the form is not in the code: the one that is there */
        const gl_sampler_view_t *v=unit_of(units,t->r+i->b,t,form);if(!v||!v->t||(n==3)!=(form>1))continue;
        for(int l=0;l<GL_LANES;l++){int k=t->r[i->a].i[l]+v->t->base;if(k<0||k>=GL_LEVELS)continue;const gl_image_t *m=&v->t->level[0][k];o[0].i[l]=m->w;o[1].i[l]=m->h;o[2].i[l]=m->d;}
        break;
    }
    memcpy(t->r+i->d,o,(size_t)n*sizeof(*o));
}
__attribute__((constructor)) static void tables(void){for(int i=0;i<256;i++)to_linear[i]=(float)linear_of(i/255.0);}
