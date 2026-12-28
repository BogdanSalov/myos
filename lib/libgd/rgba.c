#include <gd_rgba.h>
#include <gd.h>
#include <stdio.h>
#include <jpeglib.h>
#include <webp/decode.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <limits.h>

#define MAX_DIM 8192u
#define MAX_PIXELS (16u*1024u*1024u)
#define MAX_INPUT (128u*1024u*1024u)

static int allowed(uint32_t w,uint32_t h,size_t max_pixels) {
    return w && h && w<=MAX_DIM && h<=MAX_DIM && (uint64_t)w*h<=max_pixels;
}
static uint32_t le16(const uint8_t *p) { return p[0]|((uint32_t)p[1]<<8); }
static uint32_t le32(const uint8_t *p) { return le16(p)|(le16(p+2)<<16); }
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3]; }

typedef struct { struct jpeg_error_mgr err; jmp_buf jump; struct jpeg_decompress_struct c; } jpeg_check_t;
static void jpeg_error_exit(j_common_ptr c) {
    jpeg_check_t *j=(jpeg_check_t *)c->client_data;
    longjmp(j->jump,1);
}
static int jpeg_allowed(const uint8_t *data,size_t size,size_t max_pixels) {
    jpeg_check_t *j=calloc(1,sizeof(*j));
    if(!j) return 0;
    volatile int result=0;
    j->c.err=jpeg_std_error(&j->err);
    j->err.error_exit=jpeg_error_exit; j->c.client_data=j;
    if(!setjmp(j->jump)) {
        jpeg_create_decompress(&j->c);
        jpeg_mem_src(&j->c,data,(unsigned long)size);
        if(jpeg_read_header(&j->c,TRUE)==JPEG_HEADER_OK)
            result=allowed(j->c.image_width,j->c.image_height,max_pixels);
    }
    jpeg_destroy_decompress(&j->c); free(j);
    return result;
}
/* GIF's logical canvas and image descriptor may have different dimensions.
 * Inspect the first descriptor without decoding LZW or interpreting pixels. */
static int gif_allowed(const uint8_t *p,size_t n,size_t max_pixels) {
    if(n<13 || !allowed(le16(p+6),le16(p+8),max_pixels)) return 0;
    size_t pos=13;
    if(p[10]&128) pos+=3u*(2u<<(p[10]&7));
    while(pos<n) {
        uint8_t type=p[pos++];
        if(type==0x2c) return n-pos>=9 && allowed(le16(p+pos+4),le16(p+pos+6),max_pixels);
        if(type!=0x21 || pos>=n) return 0;
        pos++;
        for(;;) {
            if(pos>=n) return 0;
            size_t k=p[pos++];
            if(!k) break;
            if(k>n-pos) return 0;
            pos+=k;
        }
    }
    return 0;
}
static int bmp_allowed(const uint8_t *p,size_t n,size_t max_pixels) {
    if(n<26) return 0;
    uint32_t dib=le32(p+14);
    if(dib==12) return allowed(le16(p+18),le16(p+20),max_pixels);
    if(dib<40 || n<54 || dib>n-14) return 0;
    uint32_t w=le32(p+18), h=le32(p+22);
    if(h&0x80000000u) h=0u-h;
    return allowed(w,h,max_pixels);
}
void gd_rgba_free(gd_rgba_t *out) {
    if(out) { free(out->rgba); memset(out,0,sizeof(*out)); }
}
int gd_rgba_decode_limit(const void *data,size_t size,size_t max_pixels,gd_rgba_t *out) {
    if(max_pixels>MAX_PIXELS) max_pixels=MAX_PIXELS;
    if(!out) return -1;
    memset(out,0,sizeof(*out));
    if(!data || size<12 || size>MAX_INPUT || size>INT_MAX) return -1;
    const uint8_t *p=data;
    gdImagePtr im=NULL;
    if(size>=24 && !memcmp(p,"\x89PNG\r\n\x1a\n",8) && le32(p+12)==0x52444849u) {
        if(be32(p+8)!=13 || !allowed(be32(p+16),be32(p+20),max_pixels)) return -1;
        im=gdImageCreateFromPngPtr((int)size,(void *)data);
    } else if(p[0]==0xff && p[1]==0xd8) {
        if(!jpeg_allowed(p,size,max_pixels)) return -1;
        im=gdImageCreateFromJpegPtr((int)size,(void *)data);
    } else if(!memcmp(p,"RIFF",4) && !memcmp(p+8,"WEBP",4)) {
        int w=0,h=0;
        if(!WebPGetInfo(p,size,&w,&h) || !allowed((uint32_t)w,(uint32_t)h,max_pixels)) return -1;
        im=gdImageCreateFromWebpPtr((int)size,(void *)data);
    } else if(!memcmp(p,"GIF87a",6) || !memcmp(p,"GIF89a",6)) {
        if(!gif_allowed(p,size,max_pixels)) return -1;
        im=gdImageCreateFromGifPtr((int)size,(void *)data);
    } else if(p[0]=='B' && p[1]=='M') {
        if(!bmp_allowed(p,size,max_pixels)) return -1;
        im=gdImageCreateFromBmpPtr((int)size,(void *)data);
    }
    if(!im) return -1;
    uint32_t w=(uint32_t)gdImageSX(im),h=(uint32_t)gdImageSY(im);
    if(!allowed(w,h,max_pixels)) { gdImageDestroy(im); return -1; }
    uint8_t *rgba=malloc((size_t)w*h*4);
    if(!rgba) { gdImageDestroy(im); return -1; }
    int transparent=gdImageGetTransparent(im);
    for(uint32_t y=0;y<h;y++) for(uint32_t x=0;x<w;x++) {
        int c=gdImageGetTrueColorPixel(im,(int)x,(int)y);
        uint8_t *d=rgba+((size_t)y*w+x)*4;
        d[0]=gdTrueColorGetRed(c); d[1]=gdTrueColorGetGreen(c); d[2]=gdTrueColorGetBlue(c);
        d[3]=(uint8_t)((127-gdTrueColorGetAlpha(c))*255/127);
        if(transparent>=0 && gdImageGetPixel(im,(int)x,(int)y)==transparent) d[3]=0;
    }
    gdImageDestroy(im); *out=(gd_rgba_t){w,h,rgba}; return 0;
}

int gd_rgba_decode(const void *data,size_t size,gd_rgba_t *out) {
    return gd_rgba_decode_limit(data,size,MAX_PIXELS,out);
}
