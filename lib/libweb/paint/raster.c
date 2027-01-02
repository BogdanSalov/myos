/* Filling of shapes: coverage of pixels by a path, what color a brush has
 * there and how it is put over the old one. Interface: raster.h. */
#include "raster.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

int web_surface_init(web_surface_t *s,int w,int h){
    *s=(web_surface_t){0};if(w<1||h<1||(int64_t)w*h>256*1024*1024/4)return 0;
    s->px=calloc((size_t)w*(size_t)h,4);if(!s->px)return 0;
    s->width=s->stride=w;s->height=h;return 1;
}
void web_surface_free(web_surface_t *s){free(s->px);*s=(web_surface_t){0};}
static inline uint32_t div255(uint32_t v){v+=128;return (v+(v>>8))>>8;}
/* all four channels times a/255 */
static inline uint32_t scale_px(uint32_t c,uint32_t a){
    uint32_t rb=(c&0xff00ff)*a+0x800080,ag=((c>>8)&0xff00ff)*a+0x800080;
    rb=(rb+((rb>>8)&0xff00ff))>>8&0xff00ff;ag=(ag+((ag>>8)&0xff00ff))&0xff00ff00;return rb|ag;
}
uint32_t web_premultiply(uint32_t c){uint32_t a=c>>24;return a==255?c:(scale_px(c|0xff000000u,a)&0xffffff)|a<<24;}

/* ---- pictures ---- */
void web_image_free(web_image_t *i){for(web_image_t *h=i->half;h;){web_image_t *n=h->half;free(h->px);free(h);h=n;}free(i->px);i->px=NULL;i->half=NULL;}
web_image_t *web_image_from_rgba(const uint8_t *p,int w,int h){
    web_surface_t s;web_image_t *i=calloc(1,sizeof(*i));if(!i||!web_surface_init(&s,w,h)){free(i);return NULL;}
    size_t n=(size_t)w*(size_t)h;for(size_t k=0;k<n;k++,p+=4)s.px[k]=web_premultiply((uint32_t)p[3]<<24|(uint32_t)p[0]<<16|(uint32_t)p[1]<<8|p[2]);
    i->width=w;i->height=h;i->px=s.px;return i;
}
static web_image_t *half_of(web_image_t *i){
    if(i->half)return i->half;
    int w=(i->width+1)/2,h=(i->height+1)/2;if(w==i->width&&h==i->height)return i;
    web_image_t *o=calloc(1,sizeof(*o));if(!o)return i;
    o->px=malloc((size_t)w*(size_t)h*4);if(!o->px){free(o);return i;}
    o->width=w;o->height=h;
    for(int y=0;y<h;y++){
        const uint32_t *a=i->px+(size_t)(2*y)*i->width,*b=2*y+1<i->height?a+i->width:a;uint32_t *d=o->px+(size_t)y*w;
        for(int x=0;x<w;x++){
            int r=2*x+1<i->width?2*x+1:2*x;uint32_t p=a[2*x],q=a[r],s=b[2*x],t=b[r];
            uint32_t rb=(p&0xff00ff)+(q&0xff00ff)+(s&0xff00ff)+(t&0xff00ff)+0x20002,ag=((p>>8)&0xff00ff)+((q>>8)&0xff00ff)+((s>>8)&0xff00ff)+((t>>8)&0xff00ff)+0x20002;
            d[x]=((rb>>2)&0xff00ff)|((ag>>2)&0xff00ff)<<8;
        }
    }
    i->half=o;return o;
}
/* ---- brushes ---- */
void web_brush_stops(web_brush_t *b,uint32_t *table,const web_stop_t *s,unsigned n){
    b->table=table;if(!n){memset(table,0,WEB_TABLE_SIZE*4);return;}
    unsigned k=0;
    for(int i=0;i<WEB_TABLE_SIZE;i++){
        float t=(float)i/(WEB_TABLE_SIZE-1);while(k<n&&s[k].at<=t)k++;
        if(k==0||k==n||i==0){table[i]=web_premultiply(s[k==n&&i?n-1:0].color);continue;} /* what is in front of the gradient has the first color */
        float d=s[k].at-s[k-1].at,f=d>0?(t-s[k-1].at)/d:1;uint32_t p=s[k-1].color,q=s[k].color;
        if(b->straight){uint32_t o=0;for(int c=0;c<32;c+=8)o|=(uint32_t)((float)((p>>c)&255)*(1-f)+(float)((q>>c)&255)*f+0.5f)<<c;table[i]=web_premultiply(o);continue;}
        float a0=(float)(p>>24)*(1-f),a1=(float)(q>>24)*f,a=a0+a1;uint32_t o=(uint32_t)(a+0.5f)<<24;
        for(int c=0;c<24;c+=8){float v=((float)((p>>c)&255)*a0+(float)((q>>c)&255)*a1)/255;o|=(uint32_t)(v+0.5f)<<c;}
        table[i]=o;
    }
}
static inline uint32_t gradient_at(const web_brush_t *b,double t){
    if(b->spread==WEB_SPREAD_PAD)t=t<0?0:t>1?1:t;
    else if(b->spread==WEB_SPREAD_REPEAT)t-=floor(t);
    else{t=fabs(t);t-=2*floor(t/2);if(t>1)t=2-t;}
    return b->table[(int)(t*(WEB_TABLE_SIZE-1)+0.5)];
}
static inline int tile(int v,int n,int mode){
    if((unsigned)v<(unsigned)n)return v;
    if(mode==WEB_TILE_REPEAT){v%=n;return v<0?v+n:v;}
    if(mode==WEB_TILE_NONE)return -1;
    return v<0?0:n-1;
}
static inline uint32_t mix(uint32_t a,uint32_t b,uint32_t f){ /* f of 256 */
    uint32_t g=256-f,rb=((a&0xff00ff)*g+(b&0xff00ff)*f+0x800080)>>8&0xff00ff,ag=(((a>>8)&0xff00ff)*g+((b>>8)&0xff00ff)*f+0x800080)&0xff00ff00;return rb|ag;
}
typedef struct { const web_brush_t *b; web_image_t *image; web_matrix_t m; uint32_t solid; int copy; double k[4]; } source_t;
static void source_init(source_t *s,const web_brush_t *b){
    *s=(source_t){.b=b,.m=b->to_brush,.image=b->image};float al=b->alpha<0?0:b->alpha>1?1:b->alpha;
    if(b->type==WEB_BRUSH_COLOR){uint32_t a=(uint32_t)((float)(b->color>>24)*al+0.5f);s->solid=web_premultiply((b->color&0xffffff)|a<<24);return;}
    if(b->type==WEB_BRUSH_LINEAR){double dx=b->v[2]-b->v[0],dy=b->v[3]-b->v[1],l=dx*dx+dy*dy;s->k[3]=l;if(l>0){s->k[0]=dx/l;s->k[1]=dy/l;s->k[2]=-(b->v[0]*dx+b->v[1]*dy)/l;}}
    if(b->type==WEB_BRUSH_IMAGE){
        double sx=hypot(s->m.a,s->m.b),sy=hypot(s->m.c,s->m.d);
        while(!b->pixelated&&fmin(sx,sy)>1.5&&s->image->width>1&&s->image->height>1){
            web_image_t *h=half_of(s->image);if(h==s->image)break;
            /* odd sizes: the smaller one covers the same area */
            double kx=(double)h->width/s->image->width,ky=(double)h->height/s->image->height;
            s->m=web_matrix_mul((web_matrix_t){kx,0,0,ky,0,0},s->m);s->image=h;sx*=kx;sy*=ky;
        }
        s->copy=s->m.a==1&&s->m.b==0&&s->m.c==0&&s->m.d==1&&fabs(s->m.e-rint(s->m.e))<1e-3&&fabs(s->m.f-rint(s->m.f))<1e-3;
    }
}
static void source_row(const source_t *s,int x,int y,int n,uint32_t *o){
    const web_brush_t *b=s->b;const web_matrix_t *m=&s->m;double u,v;web_matrix_point(m,x+0.5,y+0.5,&u,&v);
    switch(b->type){
    case WEB_BRUSH_LINEAR:{
        double t=u*s->k[0]+v*s->k[1]+s->k[2],dt=m->a*s->k[0]+m->b*s->k[1];
        if(!(s->k[3]>0)){t=1;dt=0;}
        if(dt==0){uint32_t c=gradient_at(b,t);for(int i=0;i<n;i++)o[i]=c;}
        else for(int i=0;i<n;i++)o[i]=gradient_at(b,t+dt*i);
        break;
    }
    case WEB_BRUSH_RADIAL:{
        double x0=b->v[0],y0=b->v[1],r0=b->v[2],dx=b->v[3]-x0,dy=b->v[4]-y0,dr=b->v[5]-r0,a=dx*dx+dy*dy-dr*dr;
        for(int i=0;i<n;i++,u+=m->a,v+=m->b){
            double px=u-x0,py=v-y0,t;
            if(dx==0&&dy==0){if(dr==0){o[i]=gradient_at(b,1);continue;}t=(sqrt(px*px+py*py)-r0)/dr;o[i]=gradient_at(b,t);continue;}
            double h=px*dx+py*dy+r0*dr,c=px*px+py*py-r0*r0;
            if(fabs(a)<1e-9){if(h==0){o[i]=0;continue;}t=c/(2*h);}
            else{double q=h*h-a*c;if(q<0){o[i]=0;continue;}q=sqrt(q);t=(h+q)/a;double t2=(h-q)/a;if(t2>t)t=t2;if(r0+t*dr<0)t=(h+q)/a+(h-q)/a-t;}
            o[i]=r0+t*dr<0?0:gradient_at(b,t);
        }
        break;
    }
    case WEB_BRUSH_CONIC:
        for(int i=0;i<n;i++,u+=m->a,v+=m->b){double t=(atan2(v-b->v[1],u-b->v[0])-b->v[2])/(2*3.14159265358979323846);t-=floor(t);o[i]=gradient_at(b,t);}
        break;
    case WEB_BRUSH_IMAGE:{
        const web_image_t *im=s->image;int w=im->width,h=im->height;
        if(s->copy||b->pixelated){
            if(s->copy&&b->tile_x!=WEB_TILE_REPEAT){
                int sx=(int)floor(u),sy=tile((int)floor(v),h,b->tile_y),i=0;if(sy<0){memset(o,0,(size_t)n*4);break;}
                const uint32_t *r=im->px+(size_t)sy*w;
                for(;i<n&&sx+i<0;i++)o[i]=b->tile_x==WEB_TILE_NONE?0:r[0];
                int k=w-(sx+i);if(k>n-i)k=n-i;
                if(k>0){memcpy(o+i,r+sx+i,(size_t)k*4);i+=k;}
                for(;i<n;i++)o[i]=b->tile_x==WEB_TILE_NONE?0:r[w-1];
                break;
            }
            for(int i=0;i<n;i++,u+=m->a,v+=m->b){int tx=tile((int)floor(u),w,b->tile_x),ty=tile((int)floor(v),h,b->tile_y);o[i]=tx<0||ty<0?0:im->px[(size_t)ty*w+tx];}
            break;
        }
        int64_t fu=(int64_t)llrint((u-0.5)*65536),fv=(int64_t)llrint((v-0.5)*65536),du=llrint(m->a*65536),dv=llrint(m->b*65536);
        for(int i=0;i<n;i++,fu+=du,fv+=dv){
            int iu=(int)(fu>>16),iv=(int)(fv>>16);uint32_t a=(uint32_t)(fu>>8)&255,c=(uint32_t)(fv>>8)&255;
            int x0=tile(iu,w,b->tile_x),x1=tile(iu+1,w,b->tile_x),y0=tile(iv,h,b->tile_y),y1=tile(iv+1,h,b->tile_y);
            uint32_t p=x0<0||y0<0?0:im->px[(size_t)y0*w+x0],q=x1<0||y0<0?0:im->px[(size_t)y0*w+x1],r=x0<0||y1<0?0:im->px[(size_t)y1*w+x0],t=x1<0||y1<0?0:im->px[(size_t)y1*w+x1];
            o[i]=p==q&&q==r&&r==t?p:mix(mix(p,q,a),mix(r,t,a),c);
        }
        break;
    }
    }
    if(b->alpha<1){uint32_t a=(uint32_t)((b->alpha<0?0:b->alpha)*255+0.5f);for(int i=0;i<n;i++)o[i]=scale_px(o[i],a);}
}
/* ---- putting a color over another ---- */
static float soft(float b,float s){if(s<=0.5f)return b-(1-2*s)*b*(1-b);float d=b<=0.25f?((16*b-12)*b+4)*b:sqrtf(b);return b+(2*s-1)*(d-b);}
static float separate(int op,float b,float s){
    switch(op){
    case WEB_OP_MULTIPLY:return b*s;
    case WEB_OP_SCREEN:return b+s-b*s;
    case WEB_OP_OVERLAY:return b<=0.5f?2*b*s:1-2*(1-b)*(1-s);
    case WEB_OP_HARD_LIGHT:return s<=0.5f?2*b*s:1-2*(1-b)*(1-s);
    case WEB_OP_DARKEN:return b<s?b:s;
    case WEB_OP_LIGHTEN:return b>s?b:s;
    case WEB_OP_DODGE:return b<=0?0:s>=1?1:fminf(1,b/(1-s));
    case WEB_OP_BURN:return b>=1?1:s<=0?0:1-fminf(1,(1-b)/s);
    case WEB_OP_SOFT_LIGHT:return soft(b,s);
    case WEB_OP_DIFFERENCE:return fabsf(b-s);
    case WEB_OP_EXCLUSION:return b+s-2*b*s;
    default:return s;
    }
}
static float lum(const float *c){return 0.3f*c[0]+0.59f*c[1]+0.11f*c[2];}
static float sat(const float *c){return fmaxf(c[0],fmaxf(c[1],c[2]))-fminf(c[0],fminf(c[1],c[2]));}
static void set_lum(float *c,float l){
    float d=l-lum(c);for(int i=0;i<3;i++)c[i]+=d;
    float n=fminf(c[0],fminf(c[1],c[2])),x=fmaxf(c[0],fmaxf(c[1],c[2]));
    if(n<0)for(int i=0;i<3;i++)c[i]=l+(c[i]-l)*l/(l-n);
    if(x>1)for(int i=0;i<3;i++)c[i]=l+(c[i]-l)*(1-l)/(x-l);
}
static void set_sat(float *c,float s){float n=fminf(c[0],fminf(c[1],c[2])),x=fmaxf(c[0],fmaxf(c[1],c[2]));for(int i=0;i<3;i++)c[i]=x>n?(c[i]-n)*s/(x-n):0;}
static uint32_t blend(int op,uint32_t s,uint32_t d){
    float as=(float)(s>>24)/255,ad=(float)(d>>24)/255,cs[3],cd[3],o[3];
    for(int i=0;i<3;i++){cs[i]=as>0?(float)((s>>(16-8*i))&255)/255/as:0;cd[i]=ad>0?(float)((d>>(16-8*i))&255)/255/ad:0;}
    if(op<WEB_OP_HUE)for(int i=0;i<3;i++)o[i]=separate(op,cd[i],cs[i]);
    else{
        const float *first=op==WEB_OP_LUMINOSITY||op==WEB_OP_SATURATION?cd:cs;memcpy(o,first,sizeof(o));
        if(op==WEB_OP_HUE)set_sat(o,sat(cd));else if(op==WEB_OP_SATURATION)set_sat(o,sat(cs));
        set_lum(o,lum(op==WEB_OP_LUMINOSITY?cs:cd));
    }
    float a=as+ad-as*ad;uint32_t r=(uint32_t)(a*255+0.5f)<<24;
    for(int i=0;i<3;i++){float v=(1-ad)*as*cs[i]+(1-as)*ad*cd[i]+as*ad*o[i];v=v<0?0:v>a?a:v;r|=(uint32_t)(v*255+0.5f)<<(16-8*i);}
    return r;
}
static uint32_t add_px(uint32_t a,uint32_t b){uint32_t o=0;for(int i=0;i<32;i+=8){uint32_t v=((a>>i)&255)+((b>>i)&255);o|=(v>255?255:v)<<i;}return o;}
static uint32_t combine(int op,uint32_t s,uint32_t d){
    uint32_t as=s>>24,ad=d>>24;
    switch(op){
    case WEB_OP_OVER:return s+scale_px(d,255-as);
    case WEB_OP_LIGHTER:return add_px(s,d);
    case WEB_OP_COPY:return s;
    case WEB_OP_IN:return scale_px(s,ad);
    case WEB_OP_OUT:return scale_px(s,255-ad);
    case WEB_OP_ATOP:return add_px(scale_px(s,ad),scale_px(d,255-as));
    case WEB_OP_DEST_OVER:return add_px(d,scale_px(s,255-ad));
    case WEB_OP_DEST_IN:return scale_px(d,as);
    case WEB_OP_DEST_OUT:return scale_px(d,255-as);
    case WEB_OP_DEST_ATOP:return add_px(scale_px(d,as),scale_px(s,255-ad));
    case WEB_OP_XOR:return add_px(scale_px(s,255-ad),scale_px(d,255-as));
    default:return blend(op,s,d);
    }
}
/* cov NULL: covered everywhere; src NULL: `solid`. */
static void put_row(uint32_t *d,int n,const uint8_t *cov,const uint32_t *src,uint32_t solid,int op){
    if(op==WEB_OP_OVER){
        if(!src){
            uint32_t a=solid>>24;if(!a)return;
            if(!cov){if(a==255)for(int i=0;i<n;i++)d[i]=solid;else for(int i=0;i<n;i++)d[i]=solid+scale_px(d[i],255-a);return;}
            for(int i=0;i<n;i++){uint32_t c=cov[i];if(!c)continue;if(c==255)d[i]=a==255?solid:solid+scale_px(d[i],255-a);else{uint32_t s=scale_px(solid,c);d[i]=s+scale_px(d[i],255-(s>>24));}}
            return;
        }
        for(int i=0;i<n;i++){uint32_t s=src[i];if(cov&&cov[i]!=255){if(!cov[i])continue;s=scale_px(s,cov[i]);}uint32_t a=s>>24;if(a==255)d[i]=s;else if(a)d[i]=s+scale_px(d[i],255-a);}
        return;
    }
    for(int i=0;i<n;i++){
        uint32_t c=cov?cov[i]:255;if(!c)continue;
        uint32_t r=combine(op,src?src[i]:solid,d[i]);d[i]=c==255?r:add_px(scale_px(r,c),scale_px(d[i],255-c));
    }
}
typedef struct { web_surface_t *s; const web_clip_t *c; source_t src; int op; uint32_t *row; uint8_t *cov; } target_t;
static web_clip_t visible(const web_surface_t *s,const web_clip_t *c){return web_clip_rect(c?*c:(web_clip_t){s->x,s->y,s->x+s->width,s->y+s->height,NULL,0},s->x,s->y,s->x+s->width,s->y+s->height);}
static int target_init(target_t *t,web_surface_t *s,const web_clip_t *c,const web_brush_t *b,int op){
    *t=(target_t){.s=s,.c=c,.op=op};source_init(&t->src,b);
    if(b->type==WEB_BRUSH_COLOR&&!(t->src.solid>>24)&&op<=WEB_OP_LIGHTER)return 0;
    if(b->type==WEB_BRUSH_IMAGE&&(!b->image||!b->image->px))return 0;
    size_t w=(size_t)(c->x1-c->x0);t->cov=malloc(w*5+8);if(!t->cov)return 0;
    t->row=(uint32_t *)(void *)t->cov;t->cov+=w*4;return 1;
}
static void target_free(target_t *t){free(t->row);}
/* cov is for x..x+n, or NULL. */
static void target_row(target_t *t,int y,int x,int n,const uint8_t *cov){
    const web_clip_t *c=t->c;
    if(c->mask){
        const uint8_t *m=c->mask+(size_t)(y-c->y0)*(size_t)c->mask_stride+(x-c->x0);
        if(!cov)cov=m;else{for(int i=0;i<n;i++)t->cov[i]=(uint8_t)(m[i]==255?cov[i]:cov[i]==255?m[i]:div255((uint32_t)m[i]*cov[i]));cov=t->cov;}
        while(n&&!cov[0]){cov++;x++;n--;}while(n&&!cov[n-1])n--;
        if(!n)return;
    }
    const uint32_t *src=NULL;if(t->src.b->type!=WEB_BRUSH_COLOR){source_row(&t->src,x,y,n,t->row);src=t->row;}
    put_row(t->s->px+(size_t)(y-t->s->y)*(size_t)t->s->stride+(x-t->s->x),n,cov,src,t->src.solid,t->op);
}
/* ---- coverage ---- */
#define SUB 16 /* lines tested in each row of pixels; across a row the coverage is exact */
typedef struct { double x,dx; float top,bottom; int dir; } edge_t;
static int by_top(const void *a,const void *b){const edge_t *p=a,*q=b;return p->top<q->top?-1:p->top>q->top;}
typedef void (*row_fn)(void *,int y,int x,int n,const uint8_t *cov);
static inline void span(int32_t *acc,double a,double b,int w,int weight,int *lo,int *hi){
    if(a<0)a=0;if(b>w)b=w;if(b<=a)return;
    int ia=(int)(a*256+0.5),ib=(int)(b*256+0.5);if(ia>=ib)return;
    int pa=ia>>8,pb=ib>>8,fa=ia&255,fb=ib&255;
    acc[pa]+=weight*(256-fa);acc[pa+1]+=weight*fa;acc[pb]-=weight*(256-fb);acc[pb+1]-=weight*fb;
    if(pa<*lo)*lo=pa;if(pb+1>*hi)*hi=pb+1;
}
static void scan(const web_path_t *p,const web_matrix_t *m,int even_odd,int x0,int y0,int x1,int y1,row_fn fn,void *ctx){
    uint32_t n,count=0,next=0,active=0;float *v=web_path_points(p,m,&n);if(!v)return;
    edge_t *e=malloc((n/2+1)*(sizeof(*e)+sizeof(edge_t *)+sizeof(double)+sizeof(int)));if(!e){free(v);return;}
    edge_t **on=(edge_t **)(void *)(e+n/2+1);double *cross=(double *)(void *)(on+n/2+1);int *dir=(int *)(void *)(cross+n/2+1);
    for(uint32_t i=0,from=0;i<n;i+=2){
        if(isnan(v[i])){from=i+2;continue;}
        uint32_t j=i+2;if(isnan(v[j]))j=from;
        float ax=v[i],ay=v[i+1],bx=v[j],by=v[j+1];if(ay==by||!isfinite(ax+ay+bx+by))continue;
        int d=1;if(ay>by){float t=ax;ax=bx;bx=t;t=ay;ay=by;by=t;d=-1;}
        if(by<=(float)y0||ay>=(float)y1)continue;
        double k=((double)bx-ax)/((double)by-ay);e[count++]=(edge_t){ax-k*ay,k,ay,by,d};
    }
    free(v);qsort(e,count,sizeof(*e),by_top);
    int w=x1-x0;int32_t *acc=calloc((size_t)w+4,4);uint8_t *cov=malloc((size_t)w+4);if(!acc||!cov){free(acc);free(cov);free(e);return;}
    int y=y0;if(count&&e[0].top>(float)y)y=(int)floorf(e[0].top);
    for(;y<y1&&(active||next<count);y++){
        if(!active&&e[next].top>=(float)(y+1))y=(int)floorf(e[next].top);
        if(y>=y1)break;
        int lo=w,hi=0,simple=1;
        while(next<count&&e[next].top<(float)(y+1)){on[active++]=&e[next++];}
        for(uint32_t i=0;i<active&&simple;i++)if(on[i]->dx!=0||on[i]->top>(float)y||on[i]->bottom<(float)(y+1))simple=0;
        for(int s=0;s<(simple?1:SUB);s++){
            double yy=y+(simple?0.5:(s+0.5)/SUB);uint32_t k=0;
            for(uint32_t i=0;i<active;i++){
                const edge_t *q=on[i];if(yy<q->top||yy>=q->bottom)continue;
                double x=q->x+q->dx*yy-x0;uint32_t j=k++;
                while(j&&cross[j-1]>x){cross[j]=cross[j-1];dir[j]=dir[j-1];j--;}
                cross[j]=x;dir[j]=q->dir;
            }
            int wind=0;double start=0;
            for(uint32_t i=0;i<k;i++){int was=even_odd?wind&1:wind;wind+=dir[i];int is=even_odd?wind&1:wind;if(!was&&is)start=cross[i];else if(was&&!is)span(acc,start,cross[i],w,simple?SUB:1,&lo,&hi);}
        }
        if(hi>lo){
            if(hi>w)hi=w;
            int32_t sum=0;int all=1;
            for(int i=lo;i<hi;i++){sum+=acc[i];acc[i]=0;int c=(sum*255+SUB*128)/(SUB*256);if(c!=255)all=0;cov[i]=(uint8_t)(c<0?0:c>255?255:c);}
            acc[hi]=acc[hi+1]=acc[w]=acc[w+1]=0;
            fn(ctx,y,x0+lo,hi-lo,all?NULL:cov+lo);
        }
        uint32_t keep=0;for(uint32_t i=0;i<active;i++)if(on[i]->bottom>(float)(y+1))on[keep++]=on[i];
        active=keep;
    }
    free(acc);free(cov);free(e);
}
/* ---- clips ---- */
web_clip_t web_clip_rect(web_clip_t c,int x0,int y0,int x1,int y1){
    web_clip_t o=c;if(x0>o.x0)o.x0=x0;if(y0>o.y0)o.y0=y0;if(x1<o.x1)o.x1=x1;if(y1<o.y1)o.y1=y1;
    if(web_clip_empty(&o)){o.x1=o.x0;o.y1=o.y0;o.mask=NULL;return o;}
    if(o.mask)o.mask+=(size_t)(o.y0-c.y0)*(size_t)c.mask_stride+(o.x0-c.x0);
    return o;
}
typedef struct { uint8_t *m; int x0,y0,w; } into_t;
static void mask_row(void *ctx,int y,int x,int n,const uint8_t *cov){into_t *t=ctx;uint8_t *d=t->m+(size_t)(y-t->y0)*(size_t)t->w+(x-t->x0);if(cov)memcpy(d,cov,(size_t)n);else memset(d,255,(size_t)n);}
uint8_t *web_path_mask(const web_path_t *p,const web_matrix_t *m,int even_odd,int x0,int y0,int x1,int y1){
    if(x1<=x0||y1<=y0)return NULL;
    into_t t={calloc((size_t)(x1-x0)*(size_t)(y1-y0),1),x0,y0,x1-x0};if(t.m)scan(p,m,even_odd,x0,y0,x1,y1,mask_row,&t);
    return t.m;
}
static int limits(const web_path_t *p,const web_matrix_t *m,const web_clip_t *c,web_clip_t *o){
    float b[4];if(!web_path_bounds(p,m,b)){*o=web_clip_rect(*c,0,0,0,0);return 0;}
    for(int i=0;i<4;i++)b[i]=b[i]<-1e6f?-1e6f:b[i]>1e6f?1e6f:b[i];
    *o=web_clip_rect(*c,(int)floorf(b[0]),(int)floorf(b[1]),(int)ceilf(b[2]),(int)ceilf(b[3]));return !web_clip_empty(o);
}
web_clip_t web_clip_path(web_clip_t c,const web_path_t *p,const web_matrix_t *m,int even_odd,uint8_t **owned){
    web_clip_t o;*owned=NULL;if(!limits(p,m,&c,&o))return o;
    uint8_t *k=web_path_mask(p,m,even_odd,o.x0,o.y0,o.x1,o.y1);if(!k){o.x1=o.x0;return o;}
    int w=o.x1-o.x0;if(o.mask)for(int y=0;y<o.y1-o.y0;y++){const uint8_t *q=o.mask+(size_t)y*(size_t)o.mask_stride;uint8_t *d=k+(size_t)y*(size_t)w;for(int x=0;x<w;x++)d[x]=(uint8_t)div255((uint32_t)d[x]*q[x]);}
    o.mask=*owned=k;o.mask_stride=w;return o;
}
/* ---- drawing ---- */
static void fill_row(void *ctx,int y,int x,int n,const uint8_t *cov){target_row(ctx,y,x,n,cov);}
void web_fill_path(web_surface_t *s,const web_clip_t *clip,const web_path_t *p,const web_matrix_t *m,int even_odd,const web_brush_t *b,int op){
    web_clip_t c=visible(s,clip),l;target_t t;if(web_clip_empty(&c)||!limits(p,m,&c,&l)||!target_init(&t,s,&l,b,op))return;
    scan(p,m,even_odd,l.x0,l.y0,l.x1,l.y1,fill_row,&t);target_free(&t);
}
void web_fill_rect(web_surface_t *s,const web_clip_t *clip,int x0,int y0,int x1,int y1,const web_brush_t *b,int op){
    web_clip_t c=web_clip_rect(visible(s,clip),x0,y0,x1,y1);target_t t;if(web_clip_empty(&c)||!target_init(&t,s,&c,b,op))return;
    for(int y=c.y0;y<c.y1;y++)target_row(&t,y,c.x0,c.x1-c.x0,NULL);
    target_free(&t);
}
void web_fill_mask(web_surface_t *s,const web_clip_t *clip,int x,int y,int w,int h,const uint8_t *m,int stride,const web_brush_t *b,int op){
    web_clip_t c=web_clip_rect(visible(s,clip),x,y,x+w,y+h);target_t t;if(web_clip_empty(&c)||!target_init(&t,s,&c,b,op))return;
    for(int k=c.y0;k<c.y1;k++)target_row(&t,k,c.x0,c.x1-c.x0,m+(size_t)(k-y)*(size_t)stride+(c.x0-x));
    target_free(&t);
}
void web_fill_surface(web_surface_t *s,const web_clip_t *clip,int x,int y,const web_surface_t *from,float alpha,int op){
    web_clip_t c=web_clip_rect(visible(s,clip),x,y,x+from->width,y+from->height);if(web_clip_empty(&c)||alpha<=0)return;
    int n=c.x1-c.x0;uint8_t *cov=malloc((size_t)n);if(!cov)return;
    uint32_t a=alpha>=1?255:(uint32_t)(alpha*255+0.5f);
    for(int k=c.y0;k<c.y1;k++){
        const uint8_t *m=c.mask?c.mask+(size_t)(k-c.y0)*(size_t)c.mask_stride:NULL;
        if(a!=255){for(int i=0;i<n;i++)cov[i]=(uint8_t)(m?div255(m[i]*a):a);m=cov;}
        put_row(s->px+(size_t)(k-s->y)*(size_t)s->stride+(c.x0-s->x),n,m,from->px+(size_t)(k-y)*(size_t)from->stride+(c.x0-x),0,op);
    }
    free(cov);
}
