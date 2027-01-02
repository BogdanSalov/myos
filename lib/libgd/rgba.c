/* Pictures <-> RGBA. PNG, JPEG and WebP go straight to their libraries
 * (libgd keeps only 7 bits of alpha and no EXIF), GIF and BMP through libgd.
 * Interface: gd_rgba.h. */
#include <gd_rgba.h>
#include <gd.h>
#include <stdio.h>
#include <jpeglib.h>
#include <png.h>
#include <webp/decode.h>
#include <webp/encode.h>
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

/* ---- EXIF: how the camera was held ---- */
static uint32_t tiff(const uint8_t *p,int n,int big){uint32_t v=0;for(int i=0;i<n;i++)v|=(uint32_t)p[i]<<(big?(n-1-i)*8:i*8);return v;}
static int orientation(const uint8_t *p,size_t n) { /* of a TIFF block: 1..8 */
    if(n>6 && !memcmp(p,"Exif\0",6)) { p+=6; n-=6; }
    if(n<14 || (memcmp(p,"II*\0",4) && memcmp(p,"MM\0*",4))) return 1;
    int big=p[0]=='M'; size_t at=tiff(p+4,4,big);
    if(at>n-2) return 1;
    uint32_t count=tiff(p+at,2,big); at+=2;
    for(;count-- && at+12<=n;at+=12)
        if(tiff(p+at,2,big)==0x112) { uint32_t v=tiff(p+at+2,2,big)==3?tiff(p+at+8,2,big):0; return v>=1 && v<=8?(int)v:1; }
    return 1;
}
static int turn(gd_rgba_t *g,int how) { /* 2..8: mirrored, turned or both */
    if(how<2) return 0;
    uint32_t w=g->width,h=g->height,nw=how>4?h:w,nh=how>4?w:h; uint32_t *from=(uint32_t *)g->rgba,*to=malloc((size_t)w*h*4);
    if(!to) return -1;
    for(uint32_t y=0;y<nh;y++) for(uint32_t x=0;x<nw;x++) {
        uint32_t a=how>4?y:x,b=how>4?x:y; /* in the stored picture */
        if(how==2 || how==3 || how==7 || how==8) a=w-1-a;
        if(how==3 || how==4 || how==6 || how==7) b=h-1-b;
        to[(size_t)y*nw+x]=from[(size_t)b*w+a];
    }
    free(from); *g=(gd_rgba_t){nw,nh,(uint8_t *)to}; return 0;
}
/* ---- JPEG ---- */
typedef struct { struct jpeg_error_mgr err; jmp_buf jump; } jpeg_fail_t;
static void jpeg_error_exit(j_common_ptr c) { longjmp(((jpeg_fail_t *)c->err)->jump,1); }
static void jpeg_quiet(j_common_ptr c) { (void)c; }
typedef struct { jpeg_fail_t fail; struct jpeg_decompress_struct c; gd_rgba_t out; int how; } jpeg_read_t;
static int read_jpeg(const uint8_t *data,size_t size,size_t max_pixels,gd_rgba_t *out) {
    jpeg_read_t *j=calloc(1,sizeof(*j)); volatile int ok=0;
    if(!j) return -1;
    j->c.err=jpeg_std_error(&j->fail.err); j->fail.err.error_exit=jpeg_error_exit; j->fail.err.output_message=jpeg_quiet; j->how=1;
    if(!setjmp(j->fail.jump)) {
        jpeg_create_decompress(&j->c);
        jpeg_mem_src(&j->c,data,(unsigned long)size);
        jpeg_save_markers(&j->c,JPEG_APP0+1,0xffff);
        if(jpeg_read_header(&j->c,TRUE)==JPEG_HEADER_OK && allowed(j->c.image_width,j->c.image_height,max_pixels)) {
            for(jpeg_saved_marker_ptr m=j->c.marker_list;m;m=m->next)
                if(m->data_length>6 && !memcmp(m->data,"Exif\0",6)) { j->how=orientation(m->data,m->data_length); break; }
            int inks=j->c.jpeg_color_space==JCS_CMYK || j->c.jpeg_color_space==JCS_YCCK;
            j->c.out_color_space=inks?JCS_CMYK:JCS_EXT_RGBA;
            jpeg_start_decompress(&j->c);
            uint32_t w=j->c.output_width,h=j->c.output_height;
            j->out=(gd_rgba_t){w,h,calloc((size_t)w*h,4)};
            if(j->out.rgba) {
                while(j->c.output_scanline<h) {
                    uint8_t *row=j->out.rgba+(size_t)j->c.output_scanline*w*4;
                    if(!jpeg_read_scanlines(&j->c,&row,1)) break;
                    ok=1; /* a file that ends too early shows what there is */
                    if(inks) for(uint32_t x=0;x<w;x++,row+=4) { /* Adobe stores it inverted */
                        int k=j->c.saw_Adobe_marker?row[3]:255-row[3];
                        for(int i=0;i<3;i++) row[i]=(uint8_t)((j->c.saw_Adobe_marker?row[i]:255-row[i])*k/255);
                        row[3]=255;
                    }
                }
                if(j->c.output_scanline>=h) jpeg_finish_decompress(&j->c);
            }
        }
    }
    jpeg_destroy_decompress(&j->c);
    if(ok && !turn(&j->out,j->how)) *out=j->out; else { free(j->out.rgba); ok=0; }
    free(j); return ok?0:-1;
}
typedef struct { jpeg_fail_t fail; struct jpeg_compress_struct c; unsigned char *data; unsigned long size; uint8_t *row; } jpeg_write_t;
static uint8_t *write_jpeg(const gd_rgba_t *g,int quality,size_t *size) {
    jpeg_write_t *j=calloc(1,sizeof(*j)); uint8_t *volatile data=NULL;
    if(!j) return NULL;
    j->row=malloc((size_t)g->width*3);
    j->c.err=jpeg_std_error(&j->fail.err); j->fail.err.error_exit=jpeg_error_exit; j->fail.err.output_message=jpeg_quiet;
    if(j->row && !setjmp(j->fail.jump)) {
        jpeg_create_compress(&j->c);
        jpeg_mem_dest(&j->c,&j->data,&j->size);
        j->c.image_width=g->width; j->c.image_height=g->height; j->c.input_components=3; j->c.in_color_space=JCS_RGB;
        jpeg_set_defaults(&j->c); jpeg_set_quality(&j->c,quality,TRUE); j->c.optimize_coding=TRUE;
        if(quality==100) j->c.comp_info[0].h_samp_factor=j->c.comp_info[0].v_samp_factor=1;
        jpeg_start_compress(&j->c,TRUE);
        while(j->c.next_scanline<g->height) {
            const uint8_t *s=g->rgba+(size_t)j->c.next_scanline*g->width*4;
            for(uint32_t x=0;x<g->width;x++,s+=4) for(int i=0;i<3;i++) j->row[x*3+(uint32_t)i]=(uint8_t)((s[i]*s[3]+127)/255); /* on black */
            jpeg_write_scanlines(&j->c,&j->row,1);
        }
        jpeg_finish_compress(&j->c); data=j->data; *size=j->size;
    }
    jpeg_destroy_compress(&j->c);
    if(!data) free(j->data);
    free(j->row); free(j); return data;
}
/* ---- PNG ---- */
static int read_png(const uint8_t *data,size_t size,size_t max_pixels,gd_rgba_t *out) {
    png_image i; memset(&i,0,sizeof(i)); i.version=PNG_IMAGE_VERSION;
    if(!png_image_begin_read_from_memory(&i,data,size)) return -1;
    i.format=PNG_FORMAT_RGBA; i.flags|=PNG_IMAGE_FLAG_16BIT_sRGB;
    uint8_t *p=allowed(i.width,i.height,max_pixels)?calloc((size_t)i.width*i.height,4):NULL; uint32_t w=i.width,h=i.height;
    if(!p || (!png_image_finish_read(&i,NULL,p,0,NULL) && !p[0] && !memcmp(p,p+1,(size_t)w*h*4-1))) { png_image_free(&i); free(p); return -1; }
    png_image_free(&i); *out=(gd_rgba_t){w,h,p}; return 0;
}
/* ---- WebP ---- */
static int read_webp(const uint8_t *data,size_t size,size_t max_pixels,gd_rgba_t *out) {
    int w=0,h=0;
    if(!WebPGetInfo(data,size,&w,&h) || !allowed((uint32_t)w,(uint32_t)h,max_pixels)) return -1;
    gd_rgba_t g={(uint32_t)w,(uint32_t)h,malloc((size_t)w*(size_t)h*4)};
    if(!g.rgba || !WebPDecodeRGBAInto(data,size,g.rgba,(size_t)w*(size_t)h*4,w*4)) { free(g.rgba); return -1; }
    int how=1;
    for(size_t at=12;!memcmp(data+12,"VP8X",4) && at+8<=size;) {
        size_t n=le32(data+at+4);
        if(n>size-at-8) break;
        if(!memcmp(data+at,"EXIF",4)) { how=orientation(data+at+8,n); break; }
        at+=8+n+(n&1);
    }
    if(turn(&g,how)) { free(g.rgba); return -1; }
    *out=g; return 0;
}
static uint8_t *write_webp(const gd_rgba_t *g,int quality,size_t *size) {
    WebPConfig c; WebPPicture p; WebPMemoryWriter w; uint8_t *r=NULL;
    if(!WebPConfigInit(&c) || !WebPPictureInit(&p)) return NULL;
    WebPMemoryWriterInit(&w);
    if(quality==100) { c.lossless=1; c.method=0; c.quality=75; p.use_argb=1; } else { c.method=3; c.quality=(float)quality; }
    p.width=(int)g->width; p.height=(int)g->height; p.writer=WebPMemoryWrite; p.custom_ptr=&w;
    if(WebPPictureImportRGBA(&p,g->rgba,(int)g->width*4) && WebPEncode(&c,&p) && (r=malloc(w.size))) { memcpy(r,w.mem,w.size); *size=w.size; }
    WebPPictureFree(&p); WebPMemoryWriterClear(&w); return r;
}
/* ---- checks before libgd reads a file ---- */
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
    if(size>=24 && !memcmp(p,"\x89PNG\r\n\x1a\n",8) && le32(p+12)==0x52444849u) return read_png(p,size,max_pixels,out);
    if(p[0]==0xff && p[1]==0xd8) return read_jpeg(p,size,max_pixels,out);
    if(size>=20 && !memcmp(p,"RIFF",4) && !memcmp(p+8,"WEBP",4)) return read_webp(p,size,max_pixels,out);
    if(!memcmp(p,"GIF87a",6) || !memcmp(p,"GIF89a",6)) {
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
void *gd_rgba_encode(const gd_rgba_t *g,const char *type,int quality,size_t *size) {
    *size=0;
    if(!g->rgba || !g->width || !g->height || g->width>16383 || g->height>16383) return NULL;
    return !strcmp(type,"image/jpeg")?write_jpeg(g,quality,size):!strcmp(type,"image/webp")?write_webp(g,quality,size):NULL;
}
