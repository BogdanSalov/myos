/* Blur and color changes over finished pixels. Interface: raster.h. */
#include "raster.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* One line of values, `pad` zeros around it; box is a running mean of d values. */
static void box(const float *in,float *out,int n,int d,int shift){ /* out[i] = mean of in[i-shift .. i-shift+d-1], zero outside */
    float sum=0,k=1.0f/(float)d;for(int i=-shift;i<-shift+d-1;i++)if(i>=0&&i<n)sum+=in[i];
    for(int i=0;i<n;i++){int add=i-shift+d-1,del=i-shift-1;if(add>=0&&add<n)sum+=in[add];if(del>=0&&del<n)sum-=in[del];out[i]=sum*k;}
}
static void blur_line(float *a,float *b,int n,float sigma){ /* the result is in a */
    if(sigma<2){
        float k[16];int r=(int)ceilf(sigma*3);if(r>7)r=7;float all=0;
        for(int i=0;i<=r;i++){k[i]=expf(-(float)(i*i)/(2*sigma*sigma));all+=i?2*k[i]:k[i];}
        for(int i=0;i<n;i++){float v=a[i]*k[0];for(int j=1;j<=r;j++)v+=k[j]*((i>=j?a[i-j]:0)+(i+j<n?a[i+j]:0));b[i]=v/all;}
        memcpy(a,b,(size_t)n*sizeof(*a));return;
    }
    int d=(int)(sigma*3*2.50662827f/4+0.5f);
    if(d&1){box(a,b,n,d,d/2);box(b,a,n,d,d/2);box(a,b,n,d,d/2);}
    else{box(a,b,n,d,d/2);box(b,a,n,d,d/2-1);box(a,b,n,d+1,d/2);}
    memcpy(a,b,(size_t)n*sizeof(*a));
}
static void blur_full(uint8_t *p,int channels,int w,int h,size_t stride,float sx,float sy){
    int most=w>h?w:h;float *a=malloc((size_t)most*2*sizeof(*a));if(!a)return;
    float *b=a+most;
    for(int pass=0;pass<2;pass++){
        float s=pass?sy:sx;if(!(s>0.05f))continue;
        int lines=pass?w:h,n=pass?h:w;size_t step=pass?stride:(size_t)channels,next=pass?(size_t)channels:stride;
        for(int i=0;i<lines;i++)for(int c=0;c<channels;c++){
            uint8_t *q=p+(size_t)i*next+c;int any=0;
            for(int k=0;k<n;k++){uint8_t v=q[(size_t)k*step];any|=v;a[k]=v;}
            if(!any)continue;
            blur_line(a,b,n,s);for(int k=0;k<n;k++){float v=a[k]+0.5f;q[(size_t)k*step]=(uint8_t)(v<0?0:v>255?255:v);}
        }
    }
    free(a);
}
/* A wide blur has no small details: it is made on a smaller picture, which is then stretched back. */
static int shrink(float s){int f=1;while(f<16&&s/(float)(f*2)>=3)f*=2;return f;}
static float narrower(float s,int f){float v=s*s-(float)(f*f-1)/12-(f>1?(float)(f*f)/6:0);return sqrtf(v)/(float)f;} /* without what the two changes of size blur */
static void blur_bytes(uint8_t *p,int ch,int w,int h,size_t stride,float sx,float sy){
    int fx=shrink(sx),fy=shrink(sy),sw=(w+fx-1)/fx+2,sh=(h+fy-1)/fy+2;if(fx*fy==1||w<=0||h<=0){blur_full(p,ch,w,h,stride,sx,sy);return;}
    size_t line=(size_t)sw*(size_t)ch;uint8_t *q=calloc((size_t)sh,line);uint32_t *sum=malloc(line*sizeof(*sum)),area=(uint32_t)(fx*fy);
    if(!q||!sum){free(q);free(sum);blur_full(p,ch,w,h,stride,sx,sy);return;}
    for(int y=0;y<sh-2;y++){ /* one empty pixel on every side */
        memset(sum,0,line*sizeof(*sum));
        for(int j=y*fy;j<(y+1)*fy&&j<h;j++){const uint8_t *in=p+(size_t)j*stride;for(int x=0;x<w;x++){uint32_t *t=sum+(size_t)(x/fx+1)*ch;for(int c=0;c<ch;c++)t[c]+=*in++;}}
        uint8_t *o=q+(size_t)(y+1)*line;for(size_t i=0;i<line;i++)o[i]=(uint8_t)((sum[i]+area/2)/area);
    }
    blur_full(q,ch,sw,sh,line,narrower(sx,fx),narrower(sy,fy));
    for(int y=0;y<h;y++){
        int v=(2*y+1)*128/fy+128,j=v>>8,b=v&255;const uint8_t *r0=q+(size_t)j*line,*r1=r0+line;uint8_t *o=p+(size_t)y*stride;
        for(size_t i=0;i<line;i++)sum[i]=(uint32_t)(r0[i]*(256-b)+r1[i]*b);
        for(int x=0;x<w;x++){int u=(2*x+1)*128/fx+128;const uint32_t *t=sum+(size_t)(u>>8)*ch;uint32_t a=(uint32_t)u&255;for(int c=0;c<ch;c++)*o++=(uint8_t)((t[c]*(256-a)+t[c+ch]*a+32768)>>16);}
    }
    free(q);free(sum);
}
void web_blur_mask(uint8_t *m,int w,int h,int stride,float sigma){blur_bytes(m,1,w,h,(size_t)stride,sigma,sigma);}
void web_blur(web_surface_t *s,float sx,float sy){blur_bytes((uint8_t *)s->px,4,s->width,s->height,(size_t)s->stride*4,sx,sy);}
void web_color_matrix(web_surface_t *s,const float m[20]){
    for(int y=0;y<s->height;y++)for(int x=0;x<s->width;x++){
        uint32_t *p=&s->px[(size_t)y*(size_t)s->stride+x],c=*p,o=0;float a=(float)(c>>24)/255,v[4]={0,0,0,a},q[4];if(!c&&m[19]==0&&m[15]==0&&m[16]==0&&m[17]==0)continue;
        if(a>0)for(int i=0;i<3;i++)v[i]=(float)((c>>(16-8*i))&255)/255/a;
        for(int i=0;i<4;i++){q[i]=m[i*5]*v[0]+m[i*5+1]*v[1]+m[i*5+2]*v[2]+m[i*5+3]*v[3]+m[i*5+4];q[i]=q[i]<0?0:q[i]>1?1:q[i];}
        o=(uint32_t)(q[3]*255+0.5f)<<24;for(int i=0;i<3;i++)o|=(uint32_t)(q[i]*q[3]*255+0.5f)<<(16-8*i);
        *p=o;
    }
}
