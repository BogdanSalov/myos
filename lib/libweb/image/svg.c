/* SVG static raster fallback. No scripts, network, external resources or fonts. */
#include "svg.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define NANOSVG_IMPLEMENTATION
#include "vendor/nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "vendor/nanosvgrast.h"

static int sane(float f){return isfinite(f) && fabsf(f)<=65536.0f;}
int web_svg_decode(const void *data,size_t n,size_t budget,gd_rgba_t *out) {
    if(!out || !data || !n || n>131072 || !budget || memchr(data,0,n))return -1;
    /* Limit parser work before allocating its intermediate path geometry. */
    const unsigned char *bytes=data;
    size_t tags=0;
    for(size_t i=0;i<n;i++)if(bytes[i]=='<' && ++tags>1024)return -1;
    char *copy=malloc(n+1);
    if(!copy)return -1;
    memcpy(copy,data,n);copy[n]=0;
    NSVGimage *image=nsvgParse(copy,"px",96.0f);
    free(copy);
    if(!image)return -1;
    int rc=-1;
    if(!sane(image->width)||!sane(image->height)||image->width<=0||image->height<=0)goto done;
    size_t points=0,shapes=0;
    for(NSVGshape *s=image->shapes;s;s=s->next){
        if(++shapes>512 || !sane(s->strokeWidth) || s->strokeWidth>2048)goto done;
        for(NSVGpath *p=s->paths;p;p=p->next){
            if(p->npts<0 || (size_t)p->npts>16384-points)goto done;
            points+=(size_t)p->npts;
            for(int i=0;i<p->npts*2;i++)if(!sane(p->pts[i]))goto done;
        }
    }
    float scale=fminf(1.0f,fminf(1024.0f/image->width,1024.0f/image->height));
    unsigned w=(unsigned)ceilf(image->width*scale),h=(unsigned)ceilf(image->height*scale);
    while((size_t)w*h>budget && (w>1||h>1)){
        scale*=0.5f;w=(unsigned)ceilf(image->width*scale);h=(unsigned)ceilf(image->height*scale);
    }
    if(!w||!h||(size_t)w*h>budget)goto done;
    NSVGrasterizer *r=nsvgCreateRasterizer();
    if(!r)goto done;
    unsigned char *pixels=calloc((size_t)w*h,4);
    if(pixels){
        nsvgRasterize(r,image,0,0,scale,pixels,(int)w,(int)h,(int)w*4);
        *out=(gd_rgba_t){w,h,pixels};rc=0;
    }
    nsvgDeleteRasterizer(r);
done:
    nsvgDelete(image);return rc;
}
