/* One box: shadows, backgrounds, gradients, borders, outlines and pictures.
 * Interface: paint.h. */
#include "paint.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- rectangles ---- */
web_frame_t web_frame_of(const web_paint_t *p){
    const web_matrix_t *m=&p->m;
    if(m->b==0&&m->c==0&&m->a>0&&fabs(m->a-m->d)<1e-9)return (web_frame_t){WEB_IDENTITY,(float)m->a,1};
    return (web_frame_t){*m,1,0};
}
static float snap(double v){return (float)floor(v+0.5);}
static web_round_t place(const web_frame_t *f,const web_paint_t *p,float x,float y,float w,float h){
    web_round_t o={x,y,w,h,{0}};
    if(f->straight){o.x=snap(x*p->m.a+p->m.e);o.y=snap(y*p->m.a+p->m.f);o.w=snap((x+w)*p->m.a+p->m.e)-o.x;o.h=snap((y+h)*p->m.a+p->m.f)-o.y;}
    return o;
}
web_round_t web_round_of(const web_frame_t *f,const web_paint_t *p,const css_style_t *s,float x,float y,float w,float h,int first,int last){
    web_round_t o=place(f,p,x,y,w,h);float k=1;
    for(int i=0;i<4;i++){if((i==0||i==3)?!first:!last)continue;float a=css_len(&s->radius[i][0],w),b=css_len(&s->radius[i][1],h);if(a>0&&b>0){o.r[i*2]=a*f->k;o.r[i*2+1]=b*f->k;}}
#define LIMIT(a,b,room) if((a)+(b)>(room)&&(a)+(b)>0)k=min_f(k,(room)/((a)+(b)))
    LIMIT(o.r[0],o.r[2],o.w);LIMIT(o.r[6],o.r[4],o.w);LIMIT(o.r[1],o.r[7],o.h);LIMIT(o.r[3],o.r[5],o.h);
#undef LIMIT
    if(k<1)for(int i=0;i<8;i++)o.r[i]*=k;
    return o;
}
web_round_t web_round_inset(web_round_t o,float t,float r,float b,float l){
    o.x+=l;o.y+=t;o.w=max_f(o.w-l-r,0);o.h=max_f(o.h-t-b,0);
    const float ex[4]={l,r,r,l},ey[4]={t,t,b,b};
    for(int i=0;i<4;i++){
        float *a=&o.r[i*2],*c=a+1;if(*a<=0||*c<=0)continue;
        /* growing: sharp corners stay nearly sharp */
        if(ex[i]<0||ey[i]<0){float q=min_f(*a,*c)/max_f(-min_f(ex[i],ey[i]),0.01f),z=q<1?1+(q-1)*(q-1)*(q-1):1;*a-=ex[i]*z;*c-=ey[i]*z;}
        else{*a-=ex[i];*c-=ey[i];}
        if(*a<=0||*c<=0)*a=*c=0;
    }
    return o;
}
static int has_round(const web_round_t *r){for(int i=0;i<8;i++)if(r->r[i]>0)return 1;return 0;}
static int whole(const web_round_t *r){return !has_round(r)&&r->x==floorf(r->x)&&r->y==floorf(r->y)&&r->w==floorf(r->w)&&r->h==floorf(r->h)&&fabsf(r->x)<1e6f&&fabsf(r->y)<1e6f&&r->w<1e7f&&r->h<1e7f;}
static void outline_of(web_path_t *o,const web_round_t *r){web_path_round_rect(o,r->x,r->y,r->w,r->h,r->r);}
void web_fill_round(web_paint_t *p,const web_frame_t *f,const web_round_t *r,const web_brush_t *b){
    if(r->w<=0||r->h<=0)return;
    if(f->straight&&whole(r)){web_fill_rect(p->to,&p->clip,(int)r->x,(int)r->y,(int)(r->x+r->w),(int)(r->y+r->h),b,p->op);return;}
    web_path_t q={0};outline_of(&q,r);web_fill_path(p->to,&p->clip,&q,&f->m,0,b,p->op);web_path_free(&q);
}
static void fill_ring(web_paint_t *p,const web_frame_t *f,const web_clip_t *c,const web_round_t *a,const web_round_t *b,uint32_t color){
    web_path_t q={0};web_brush_t k=web_brush_color(color);outline_of(&q,a);if(b->w>0&&b->h>0)outline_of(&q,b);
    web_fill_path(p->to,c,&q,&f->m,1,&k,WEB_OP_OVER);web_path_free(&q);
}
/* ---- shadows ---- */
/* Blurred coverage of a rounded rectangle for the pixels x0..x1, y0..y1: the corners are blurred
 * once in a small picture, its middle row and column stand for the rest. */
static uint8_t *soft(const web_round_t *r,float sigma,int x0,int y0,int x1,int y1){
    int far=(int)ceilf(sigma*3)+1,rx0=(int)floorf(r->x),ry0=(int)floorf(r->y),rx1=(int)ceilf(r->x+r->w),ry1=(int)ceilf(r->y+r->h);
    float cx=0,cy=0;for(int i=0;i<4;i++){cx=max_f(cx,r->r[i*2]);cy=max_f(cy,r->r[i*2+1]);}
    int ex=far+(int)ceilf(cx)+1,ey=far+(int)ceilf(cy)+1,w=rx1-rx0,h=ry1-ry0,cutx=w>2*ex+1?w-2*ex-1:0,cuty=h>2*ey+1?h-2*ey-1:0;
    web_round_t small=*r;small.w-=(float)cutx;small.h-=(float)cuty;small.x-=(float)(rx0-far);small.y-=(float)(ry0-far);
    int sw=w-cutx+2*far,sh=h-cuty+2*far;if(sw<1||sh<1||(int64_t)sw*sh>16*1024*1024)return NULL;
    web_path_t q={0};outline_of(&q,&small);web_matrix_t one=WEB_IDENTITY;uint8_t *m=web_path_mask(&q,&one,0,0,0,sw,sh);web_path_free(&q);if(!m)return NULL;
    web_blur_mask(m,sw,sh,sw,sigma);
    uint8_t *o=malloc((size_t)(x1-x0)*(size_t)(y1-y0));if(!o){free(m);return NULL;}
    for(int y=y0;y<y1;y++){
        int sy=y-ry0+far;if(cuty){if(sy>=far+ey+cuty)sy-=cuty;else if(sy>far+ey)sy=far+ey;}
        uint8_t *d=o+(size_t)(y-y0)*(size_t)(x1-x0);if(sy<0||sy>=sh){memset(d,0,(size_t)(x1-x0));continue;}
        const uint8_t *s=m+(size_t)sy*(size_t)sw;
        for(int x=x0;x<x1;x++){int sx=x-rx0+far;if(cutx){if(sx>=far+ex+cutx)sx-=cutx;else if(sx>far+ex)sx=far+ex;}d[x-x0]=sx<0||sx>=sw?0:s[sx];}
    }
    free(m);return o;
}
static void shadow_mask(web_paint_t *p,const web_frame_t *f,const web_round_t *r,float sigma,const web_round_t *hole,const web_round_t *keep,uint32_t color,int invert){
    /* hole: not drawn inside of it; keep: only inside; invert: what the shape leaves free */
    web_brush_t b=web_brush_color(color);float far=sigma*3+2;
    if(!f->straight){ /* turned: no blur of its own, a few growing outlines do */
        int n=sigma>0.3f?8:1;web_brush_t t=web_brush_color((color&0xffffff)|(uint32_t)((float)(color>>24)/(float)n)<<24);
        for(int i=0;i<n;i++){float e=n>1?sigma*2*((float)i/(float)(n-1)*2-1):0;web_path_t q={0};if(invert&&keep)outline_of(&q,keep);web_round_t g=web_round_inset(*r,e,e,e,e);outline_of(&q,&g);if(hole)outline_of(&q,hole);web_fill_path(p->to,&p->clip,&q,&f->m,1,&t,WEB_OP_OVER);web_path_free(&q);}
        return;
    }
    web_clip_t c=p->clip;const web_round_t *lim=invert?keep:r;float e=invert?0:far;
    c=web_clip_rect(c,(int)floorf(lim->x-e),(int)floorf(lim->y-e),(int)ceilf(lim->x+lim->w+e),(int)ceilf(lim->y+lim->h+e));if(web_clip_empty(&c))return;
    int w=c.x1-c.x0,h=c.y1-c.y0;uint8_t *m=NULL;
    if(r->w>0&&r->h>0){
        if(sigma>0.3f)m=soft(r,sigma,c.x0,c.y0,c.x1,c.y1);
        else{web_path_t q={0};outline_of(&q,r);web_matrix_t one=WEB_IDENTITY;m=web_path_mask(&q,&one,0,c.x0,c.y0,c.x1,c.y1);web_path_free(&q);}
    }else if(invert)m=calloc((size_t)w,(size_t)h);
    if(!m)return;
    if(invert)for(size_t i=0,n=(size_t)w*(size_t)h;i<n;i++)m[i]=(uint8_t)(255-m[i]);
    const web_round_t *cut=invert?keep:hole;
    if(cut){
        web_path_t q={0};outline_of(&q,cut);web_matrix_t one=WEB_IDENTITY;uint8_t *k=web_path_mask(&q,&one,0,c.x0,c.y0,c.x1,c.y1);web_path_free(&q);
        if(k){for(size_t i=0,n=(size_t)w*(size_t)h;i<n;i++){unsigned v=invert?k[i]:255u-k[i];m[i]=(uint8_t)((m[i]*v+127)/255);}free(k);}
    }
    web_fill_mask(p->to,&c,c.x0,c.y0,w,h,m,w,&b,WEB_OP_OVER);free(m);
}
static unsigned list_shadows(const css_shadow_t *s,const css_shadow_t **v,unsigned max){unsigned n=0;for(;s&&n<max;s=s->next)v[n++]=s;return n;} /* drawn from the last to the first */
static void outer_shadows(web_paint_t *p,const web_frame_t *f,const css_style_t *s,const web_round_t *r){
    const css_shadow_t *v[32];
    for(unsigned n=list_shadows(s->box_shadow,v,32);n--;){
        const css_shadow_t *k=v[n];if(k->inset||!(k->color>>24))continue;
        if(k->x==0&&k->y==0&&k->blur==0&&k->spread<=0)continue;
        float e=-k->spread*f->k;web_round_t q=web_round_inset(*r,e,e,e,e);q.x+=k->x*f->k;q.y+=k->y*f->k;if(q.w<=0||q.h<=0)continue;
        shadow_mask(p,f,&q,k->blur/2*f->k,r,NULL,k->color,0);
    }
}
static void inner_shadows(web_paint_t *p,const web_frame_t *f,const css_style_t *s,const web_round_t *pad){
    const css_shadow_t *v[32];
    for(unsigned n=list_shadows(s->box_shadow,v,32);n--;){
        const css_shadow_t *k=v[n];if(!k->inset||!(k->color>>24))continue;
        float e=k->spread*f->k;web_round_t q=web_round_inset(*pad,e,e,e,e);q.x+=k->x*f->k;q.y+=k->y*f->k;shadow_mask(p,f,&q,k->blur/2*f->k,NULL,pad,k->color,1);
    }
}
/* ---- gradients ---- */
static float curve(float v){return v<=0.04045f?v/12.92f:powf((v+0.055f)/1.055f,2.4f);}
static float back(float v){v=v<0?0:v>1?1:v;return v<=0.0031308f?v*12.92f:1.055f*powf(v,1/2.4f)-0.055f;}
static void oklab(uint32_t c,float o[4]){ /* multiplied by alpha, which is the last one */
    float r=curve((float)((c>>16)&255)/255),g=curve((float)((c>>8)&255)/255),b=curve((float)(c&255)/255),a=(float)(c>>24)/255;
    float l=cbrtf(0.4122214708f*r+0.5363325363f*g+0.0514459929f*b),m=cbrtf(0.2119034982f*r+0.6806995451f*g+0.1073969566f*b),s=cbrtf(0.0883024619f*r+0.2817188376f*g+0.6299787005f*b);
    o[0]=(0.2104542553f*l+0.7936177850f*m-0.0040720468f*s)*a;o[1]=(1.9779984951f*l-2.4285922050f*m+0.4505937099f*s)*a;o[2]=(0.0259040371f*l+0.7827717662f*m-0.8086757660f*s)*a;o[3]=a;
}
static uint32_t mixed(uint32_t p,uint32_t q,float t){
    float x[4],y[4];oklab(p,x);oklab(q,y);for(int i=0;i<4;i++)x[i]=x[i]*(1-t)+y[i]*t;
    if(x[3]<=0)return 0;
    float L=x[0]/x[3],A=x[1]/x[3],B=x[2]/x[3],l=L+0.3963377774f*A+0.2158037573f*B,m=L-0.1055613458f*A-0.0638541728f*B,s=L-0.0894841775f*A-1.2914855480f*B;l=l*l*l;m=m*m*m;s=s*s*s;
    float c[3]={4.0767416621f*l-3.3077115913f*m+0.2309699292f*s,-1.2684380046f*l+2.6097574011f*m-0.3413193965f*s,-0.0041960863f*l-0.7034186147f*m+1.7076147010f*s};
    return (uint32_t)(x[3]*255+0.5f)<<24|(uint32_t)(back(c[0])*255+0.5f)<<16|(uint32_t)(back(c[1])*255+0.5f)<<8|(uint32_t)(back(c[2])*255+0.5f);
}
web_brush_t web_gradient(const css_image_t *g,float x,float y,float w,float h,float k,const web_matrix_t *m,uint32_t *table){
    web_brush_t b={.alpha=1,.spread=g->repeating?WEB_SPREAD_REPEAT:WEB_SPREAD_PAD};web_matrix_t inv;if(!web_matrix_invert(*m,&inv))inv=WEB_IDENTITY;
    float length=1,x0=0,y0=0,x1=0,y1=0,rx=0,ry=0;
    if(g->type==CSS_IMG_LINEAR){
        double a=g->angle*3.14159265358979/180;if(g->to_corner)a=atan2((double)g->dx*h,-(double)g->dy*w); /* the line at 50% goes through the two other corners */
        double s=sin(a),c=cos(a),l=fabs(w*s)+fabs(h*c);length=(float)l;x0=x+w/2-(float)(s*l/2);y0=y+h/2+(float)(c*l/2);x1=x+w/2+(float)(s*l/2);y1=y+h/2-(float)(c*l/2);b.type=WEB_BRUSH_LINEAR;
    }else if(g->type==CSS_IMG_RADIAL){
        float cx=css_len(&g->x,w/k)*k,cy=css_len(&g->y,h/k)*k,l=fabsf(cx),r=fabsf(w-cx),t=fabsf(cy),d=fabsf(h-cy);
        if(g->sized){rx=css_len(&g->rx,w/k)*k;ry=css_len(&g->ry,h/k)*k;}
        else{
            int far=g->extent>1;float sx=far?max_f(l,r):min_f(l,r),sy=far?max_f(t,d):min_f(t,d);
            if(g->circle){rx=ry=g->extent==0?min_f(sx,sy):g->extent==2?max_f(sx,sy):hypotf(sx,sy);}
            else if(g->extent&1){rx=sx*1.41421356f;ry=sy*1.41421356f;}else{rx=sx;ry=sy;}
        }
        if(rx<=0)rx=0.001f;
        if(ry<=0)ry=0.001f;
        length=rx;b.type=WEB_BRUSH_RADIAL;inv=web_matrix_mul((web_matrix_t){1,0,0,rx/ry,-(x+cx),-(y+cy)*rx/ry},inv);
    }else{b.type=WEB_BRUSH_CONIC;b.v[0]=x+css_len(&g->x,w/k)*k;b.v[1]=y+css_len(&g->y,h/k)*k;b.v[2]=(g->angle-90)*3.14159265f/180;}
    b.to_brush=inv;
    /* Places of the stops: missing ones are spread evenly, none is before the one in front of it. */
    web_stop_t v[256];float at[64];unsigned n=g->stop_count,c=0;if(n>64)n=64;
    for(unsigned i=0;i<n;i++)at[i]=g->stops[i].has_pos?(length>0?css_len(&g->stops[i].pos,length/k)*k/length:0):NAN;
    if(isnan(at[0]))at[0]=0;
    if(isnan(at[n-1]))at[n-1]=max_f(1,at[0]);
    float most=at[0];for(unsigned i=1;i<n;i++)if(!isnan(at[i])){if(at[i]<most)at[i]=most;most=at[i];}
    for(unsigned i=1;i<n;i++)if(isnan(at[i])){unsigned j=i;while(isnan(at[j]))j++;float a=at[i-1],step=(at[j]-a)/(float)(j-i+1);for(unsigned q=i;q<j;q++)at[q]=a+step*(float)(q-i+1);}
    float from=at[0],to=at[n-1];if(!g->repeating&&b.type==WEB_BRUSH_CONIC){from=0;to=1;}
    if(b.type==WEB_BRUSH_RADIAL&&!g->repeating&&from<0)from=0;
    if(to-from<1e-6f)to=from+(g->repeating?1:1e-6f);
    for(unsigned i=0;i<n&&c<250;i++){
        float q=(at[i]-from)/(to-from);
        if(g->stops[i].hint&&i&&i+1<n){ /* the middle of the change is elsewhere */
            float a=at[i-1],z=at[i+1],mid=z>a?(at[i]-a)/(z-a):0.5f;uint32_t p=g->stops[i-1].color,r=g->stops[i+1].color;if(mid<=0||mid>=1){v[c++]=(web_stop_t){q,mid<=0?r:p};continue;}
            for(int s=1;s<16&&c<250;s++){float t=(float)s/16,e=powf(t,logf(0.5f)/logf(mid));uint32_t o=0;for(int sh=0;sh<32;sh+=8)o|=(uint32_t)((float)((p>>sh)&255)*(1-e)+(float)((r>>sh)&255)*e+0.5f)<<sh;v[c++]=(web_stop_t){(a+(z-a)*t-from)/(to-from),o};}
            continue;
        }
        if(g->oklab&&i&&!g->stops[i-1].hint&&at[i]>at[i-1]&&n<=16){float a=(at[i-1]-from)/(to-from);for(int t=1;t<12;t++)v[c++]=(web_stop_t){a+(q-a)*(float)t/12,mixed(g->stops[i-1].color,g->stops[i].color,(float)t/12)};}
        v[c++]=(web_stop_t){q,g->stops[i].color};
    }
    if(b.type==WEB_BRUSH_CONIC&&g->repeating&&to-from<1){ /* one turn of it */
        web_stop_t all[256];unsigned t=0;for(int turn=-(int)ceilf(from/(to-from));t<250&&from+(float)turn*(to-from)<1;turn++)for(unsigned i=0;i<c&&t<250;i++)all[t++]=(web_stop_t){from+((float)turn+v[i].at)*(to-from),v[i].color};
        memcpy(v,all,t*sizeof(*v));c=t;
    }
    web_brush_stops(&b,table,v,c);
    if(b.type==WEB_BRUSH_LINEAR){b.v[0]=x0+(x1-x0)*from;b.v[1]=y0+(y1-y0)*from;b.v[2]=x0+(x1-x0)*to;b.v[3]=y0+(y1-y0)*to;}
    else if(b.type==WEB_BRUSH_RADIAL){b.v[2]=from*rx;b.v[5]=to*rx;}
    return b;
}
/* ---- backgrounds ---- */
static const css_kw_list_t *nth_kw(const css_kw_list_t *l,unsigned n){const css_kw_list_t *k=l;if(!k)return NULL;while(n--){k=k->next;if(!k)k=l;}return k;}
static const css_pos_list_t *nth_pos(const css_pos_list_t *l,unsigned n){const css_pos_list_t *k=l;if(!k)return NULL;while(n--){k=k->next;if(!k)k=l;}return k;}
static web_round_t part(const web_round_t *r,int which,const float e[4],const float d[4]){ /* 0 border, 1 padding, 2 content box */
    return which==0?*r:which==1?web_round_inset(*r,e[0],e[1],e[2],e[3]):web_round_inset(*r,e[0]+d[0],e[1]+d[1],e[2]+d[2],e[3]+d[3]);
}
static void fill_area(web_paint_t *p,const web_frame_t *f,const web_round_t *area,const web_path_t *text,const web_brush_t *b){
    if(text)web_fill_path(p->to,&p->clip,text,&p->m,0,b,p->op);else web_fill_round(p,f,area,b);
}
static void image_layer(web_paint_t *p,const web_box_t *box,const css_style_t *s,const css_image_t *g,unsigned i,const web_round_t *origin,const web_round_t *area,const web_frame_t *f,const web_path_t *text){
    const css_pos_list_t *size=nth_pos(s->bg_size,i),*pos=nth_pos(s->bg_position,i);const css_kw_list_t *rep=nth_kw(s->bg_repeat,i);
    int rx=rep?rep->a:0,ry=rep?rep->b:0;float k=f->k,ow=origin->w,oh=origin->h,nw=0,nh=0,ratio=0,w,h;
    if(g->type==CSS_IMG_URL){if(!p->p->natural||!p->p->natural(p->p->ctx,g->url,&nw,&nh,&ratio))return;nw*=k;nh*=k;if(!ratio&&nw>0&&nh>0)ratio=nw/nh;}
    else if(g->type==CSS_IMG_NONE)return;
    int kind=size?size->kind:CSS_SIZE_AUTO;
    if(kind==CSS_SIZE_COVER||kind==CSS_SIZE_CONTAIN){w=ow;h=oh;if(ratio>0){int wide=ow>oh*ratio;if(wide==(kind==CSS_SIZE_COVER))h=ow/ratio;else w=oh*ratio;}}
    else{
        int aw=kind!=CSS_SIZE_LEN||size->x.t==CSS_AUTO,ah=kind!=CSS_SIZE_LEN||size->y.t==CSS_AUTO;w=aw?-1:css_len(&size->x,ow/k)*k;h=ah?-1:css_len(&size->y,oh/k)*k;
        if(aw&&ah){w=nw>0?nw:nh>0&&ratio>0?nh*ratio:-1;h=nh>0?nh:nw>0&&ratio>0?nw/ratio:-1;if(w<0&&h<0&&ratio>0){w=min_f(ow,oh*ratio);h=w/ratio;}}
        else if(aw)w=ratio>0?h*ratio:nw>0?nw:-1;
        else if(ah)h=ratio>0?w/ratio:nh>0?nh:-1;
        if(w<0)w=ow;
        if(h<0)h=oh;
    }
    if(f->straight){w=w<1&&w>0?1:roundf(w);h=h<1&&h>0?1:roundf(h);}
    if(w<=0||h<=0)return;
    if(rx==CSS_REPEAT_ROUND){float n=max_f(1,roundf(ow/w));float old=w;w=ow/n;if(size&&kind==CSS_SIZE_LEN&&size->y.t==CSS_AUTO)h*=w/old;}
    if(ry==CSS_REPEAT_ROUND){float n=max_f(1,roundf(oh/h));h=oh/n;}
    float x=origin->x+(pos?css_len(&pos->x,(ow-w)/k)*k:0),y=origin->y+(pos?css_len(&pos->y,(oh-h)/k)*k:0),gx=0,gy=0;
    if(rx==CSS_REPEAT_SPACE){int n=(int)floorf(ow/w);if(n>1){x=origin->x;gx=(ow-w*(float)n)/(float)(n-1);}else rx=CSS_NO_REPEAT;}
    if(ry==CSS_REPEAT_SPACE){int n=(int)floorf(oh/h);if(n>1){y=origin->y;gy=(oh-h*(float)n)/(float)(n-1);}else ry=CSS_NO_REPEAT;}
    if(f->straight){x=roundf(x);y=roundf(y);}
    int covers=x<=area->x&&y<=area->y&&x+w>=area->x+area->w&&y+h>=area->y+area->h;uint32_t table[WEB_TABLE_SIZE];
    int once=covers||(rx==CSS_NO_REPEAT&&ry==CSS_NO_REPEAT);web_matrix_t inv;
    float ax0=max_f(x,area->x),ay0=max_f(y,area->y),ax1=min_f(x+w,area->x+area->w),ay1=min_f(y+h,area->y+area->h);
    web_round_t dest={ax0,ay0,ax1-ax0,ay1-ay0,{0}};
    web_clip_t keep=p->clip;uint8_t *own=NULL;
    if(!covers&&(has_round(area)||text)&&once){web_path_t q={0};if(!text)outline_of(&q,area);p->clip=web_clip_path(p->clip,text?text:&q,text?&p->m:&f->m,0,&own);web_path_free(&q);}
    if(g->type!=CSS_IMG_URL){
        if(once){web_brush_t b=web_gradient(g,x,y,w,h,k,&f->m,table);if(covers)fill_area(p,f,area,text,&b);else if(dest.w>0&&dest.h>0)web_fill_round(p,f,&dest,&b);}
        else{
            web_surface_t t;int tw=(int)ceilf(w),th=(int)ceilf(h);if(web_surface_init(&t,tw,th)){
                web_matrix_t one=WEB_IDENTITY;web_brush_t b=web_gradient(g,0,0,w,h,k,&one,table);web_fill_rect(&t,NULL,0,0,tw,th,&b,WEB_OP_COPY);
                web_image_t im={.width=tw,.height=th,.px=t.px};b=(web_brush_t){.type=WEB_BRUSH_IMAGE,.alpha=1,.image=&im,.tile_x=rx==CSS_NO_REPEAT?WEB_TILE_NONE:WEB_TILE_REPEAT,.tile_y=ry==CSS_NO_REPEAT?WEB_TILE_NONE:WEB_TILE_REPEAT};
                if(gx>0||gy>0){web_surface_t u;if(web_surface_init(&u,(int)roundf(w+gx),(int)roundf(h+gy))){web_fill_surface(&u,NULL,0,0,&t,1,WEB_OP_COPY);web_surface_free(&t);t=u;im=(web_image_t){.width=u.width,.height=u.height,.px=u.px};}}
                if(web_matrix_invert(f->m,&inv)){b.to_brush=web_matrix_mul(web_matrix_mul((web_matrix_t){(double)im.width/(w+gx),0,0,(double)im.height/(h+gy),0,0},(web_matrix_t){1,0,0,1,-x,-y}),inv);fill_area(p,f,area,text,&b);}
                web_image_free(&im);
            }
        }
    }else{
        float scale=f->straight?1:(float)web_matrix_scale(&f->m);web_image_t *im=p->p->image(p->p->ctx,box->node,g->url,(int)ceilf(w*scale),(int)ceilf(h*scale));
        if(im&&web_matrix_invert(f->m,&inv)){
            web_brush_t b={.type=WEB_BRUSH_IMAGE,.alpha=1,.image=im,.pixelated=box->style->image_rendering==1||box->style->image_rendering==2};b.to_brush=web_matrix_mul(web_matrix_mul((web_matrix_t){im->width/w,0,0,im->height/h,0,0},(web_matrix_t){1,0,0,1,-x,-y}),inv);
            if(once){if(covers)fill_area(p,f,area,text,&b);else if(dest.w>0&&dest.h>0)web_fill_round(p,f,&dest,&b);}
            else if(gx>0||gy>0){
                web_path_t q={0};if(!text)outline_of(&q,area);p->clip=web_clip_path(p->clip,text?text:&q,text?&p->m:&f->m,0,&own);web_path_free(&q);
                for(float ty=ry==CSS_NO_REPEAT?y:y-ceilf((y-area->y)/(h+gy))*(h+gy);ty<area->y+area->h;ty+=h+gy){for(float tx=rx==CSS_NO_REPEAT?x:x-ceilf((x-area->x)/(w+gx))*(w+gx);tx<area->x+area->w;tx+=w+gx){web_round_t d={tx,ty,w,h,{0}};b.to_brush=web_matrix_mul(web_matrix_mul((web_matrix_t){im->width/w,0,0,im->height/h,0,0},(web_matrix_t){1,0,0,1,-tx,-ty}),inv);web_fill_round(p,f,&d,&b);if(rx==CSS_NO_REPEAT)break;}if(ry==CSS_NO_REPEAT)break;}
            }else{b.tile_x=rx==CSS_NO_REPEAT?WEB_TILE_NONE:WEB_TILE_REPEAT;b.tile_y=ry==CSS_NO_REPEAT?WEB_TILE_NONE:WEB_TILE_REPEAT;fill_area(p,f,area,text,&b);}
        }
    }
    p->clip=keep;free(own);
}
static void text_outline(web_paint_t *p,const web_box_t *b,web_path_t *o){ /* of all text in the box, for background-clip: text */
    const web_box_t *c=b;if(b->inner==BOX_INLINE)while(c&&c->inner==BOX_INLINE)c=c->parent;
    if(!c)return;
    for(uint32_t i=0;i<c->frag_count;i++){
        const web_frag_t *f=&c->frags[i];if(f->type!=FRAG_TEXT||f->ellipsis==2)continue;
        if(c!=b){const web_box_t *q=f->box;while(q&&q!=b&&q->inner!=BOX_FLOW)q=q->parent;if(q!=b)continue;}
        web_run_t r={f->space,f->reversed};float y=c->ay+f->y+f->baseline;if(web_frame_of(p).straight)y=(float)((floor(y*p->m.d+p->m.f+0.5)-p->m.f)/p->m.d); /* on whole pixels, like text */
        web_font_path(p->p->fonts,f->box->style,f->box->text+f->start,f->length,c->ax+f->x,y,&r,o);
    }
    if(c==b)for(const web_box_t *k=b->first;k;k=k->next)if(k->inner!=BOX_TEXT&&k->inner!=BOX_INLINE)text_outline(p,k,o);
}
static void background(web_paint_t *p,const web_box_t *box,const css_style_t *s,const web_round_t *outer,const web_frame_t *f,const float edge[4],const float pad[4],const web_path_t *text,int canvas){
    float e[4],d[4];for(int i=0;i<4;i++){e[i]=edge[i]*f->k;if(f->straight)e[i]=roundf(e[i]);d[i]=pad[i]*f->k;}
    web_round_t all={(float)p->clip.x0,(float)p->clip.y0,(float)(p->clip.x1-p->clip.x0),(float)(p->clip.y1-p->clip.y0),{0}};
    unsigned n=0;for(const css_image_list_t *k=s->bg_image;k;k=k->next)n++;
    web_path_t letters={0};const css_kw_list_t *c=nth_kw(s->bg_clip,n?n-1:0);int clip=c?c->a:0;
    if(s->bg_color>>24){
        web_brush_t b=web_brush_color(s->bg_color);const web_path_t *t=NULL;if(clip==CSS_BGCLIP_TEXT&&!canvas){text_outline(p,box,&letters);t=&letters;}
        web_round_t a=canvas?all:part(outer,clip==CSS_BGCLIP_TEXT||clip>3?0:clip,e,d);
        /* under an opaque border of the same shape the color would show at the smooth edge */
        fill_area(p,f,&a,t?t:text,&b);
    }
    for(unsigned i=n;i--;){
        const css_image_list_t *k=s->bg_image;for(unsigned q=0;q<i;q++)k=k->next;
        const css_kw_list_t *o=nth_kw(s->bg_origin,i),*at=nth_kw(s->bg_attachment,i);c=nth_kw(s->bg_clip,i);clip=c?c->a:0;const web_path_t *t=text;
        if(clip==CSS_BGCLIP_TEXT&&!canvas){if(!letters.count)text_outline(p,box,&letters);t=&letters;}
        web_round_t a=canvas?all:part(outer,clip==CSS_BGCLIP_TEXT||clip>3?0:clip,e,d),from=part(outer,o?(o->a==CSS_BGORIGIN_BORDER?0:o->a==CSS_BGORIGIN_CONTENT?2:1):1,e,d);
        if(at&&at->a==1&&f->straight)from=(web_round_t){0,0,p->s->width*p->v->zoom,p->s->height*p->v->zoom,{0}};
        const css_kw_list_t *mix=nth_kw(s->bg_blend,i);p->op=mix?mix->a:WEB_OP_OVER;if(a.w>0&&a.h>0)image_layer(p,box,s,&k->image,i,&from,&a,f,t);
        p->op=WEB_OP_OVER;
    }
    web_path_free(&letters);
}
void web_draw_background(web_paint_t *p,const web_box_t *box,const css_style_t *s,const web_round_t *outer,const web_frame_t *f,const float edge[4],const float pad[4],const web_path_t *text,int canvas){
    int mix=0;for(const css_kw_list_t *k=s->bg_image?s->bg_blend:NULL;k;k=k->next)mix|=k->a;
    if(!mix){background(p,box,s,outer,f,edge,pad,text,canvas);return;}
    /* The pictures are mixed with one another and the color, not with what is below. */
    web_clip_t c=p->clip,keep=c;if(f->straight&&!canvas)c=web_clip_rect(c,(int)floorf(outer->x),(int)floorf(outer->y),(int)ceilf(outer->x+outer->w),(int)ceilf(outer->y+outer->h));
    web_surface_t own,*to=p->to;if(web_clip_empty(&c)||!web_surface_init(&own,c.x1-c.x0,c.y1-c.y0))return;
    own.x=c.x0;own.y=c.y0;p->to=&own;p->clip=(web_clip_t){c.x0,c.y0,c.x1,c.y1,NULL,0};background(p,box,s,outer,f,edge,pad,text,canvas);
    p->to=to;p->clip=keep;web_fill_surface(to,&c,c.x0,c.y0,&own,1,WEB_OP_OVER);web_surface_free(&own);
}
/* ---- borders ---- */
/* border-image: the picture is cut by four lines into corners, sides and the middle. */
static void slice(web_paint_t *p,const web_frame_t *f,web_image_t *im,const float s[4],float x,float y,float w,float h,float tw,float th,int rx,int ry){ /* s: x y w h in the picture; tw, th: size of one tile */
    if(w<=0||h<=0||s[2]<=0||s[3]<=0||tw<=0||th<=0)return;
    float gx=0,gy=0,ox=x,oy=y;web_matrix_t inv;if(!web_matrix_invert(f->m,&inv))return;
    if(rx==CSS_BI_STRETCH)tw=w;else if(rx==CSS_BI_ROUND)tw=w/max_f(1,roundf(w/tw));else if(rx==CSS_BI_SPACE){int n=(int)(w/tw);if(!n)return;gx=(w-tw*(float)n)/(float)(n+1);ox=x+gx;}else ox=x+(w-tw)/2-ceilf((w-tw)/2/tw)*tw;
    if(ry==CSS_BI_STRETCH)th=h;else if(ry==CSS_BI_ROUND)th=h/max_f(1,roundf(h/th));else if(ry==CSS_BI_SPACE){int n=(int)(h/th);if(!n)return;gy=(h-th*(float)n)/(float)(n+1);oy=y+gy;}else oy=y+(h-th)/2-ceilf((h-th)/2/th)*th;
    if(w/tw>2000||h/th>2000)return;
    web_brush_t b={.type=WEB_BRUSH_IMAGE,.alpha=1,.image=im};
    for(float v=oy;v<y+h-0.01f;v+=th+gy)for(float u=ox;u<x+w-0.01f;u+=tw+gx){
        float x0=max_f(u,x),y0=max_f(v,y),x1=min_f(u+tw,x+w),y1=min_f(v+th,y+h);web_round_t d={x0,y0,x1-x0,y1-y0,{0}};
        b.to_brush=web_matrix_mul((web_matrix_t){s[2]/tw,0,0,s[3]/th,s[0]-u*s[2]/tw,s[1]-v*s[3]/th},inv);web_fill_round(p,f,&d,&b);
    }
}
static int border_image(web_paint_t *p,const web_box_t *box,const web_frame_t *f,const web_round_t *r,const float e[4],const css_border_image_t *b){ /* e in pixels; 0: there is no picture yet */
    float o[4],w[4],k=f->k,x=r->x,y=r->y,W=r->w,H=r->h,nw=0,nh=0,ratio=0;
    for(int i=0;i<4;i++)o[i]=b->outset_n>>i&1?b->outset[i].px*e[i]:css_len(&b->outset[i],0)*k;
    x-=o[3];y-=o[0];W+=o[1]+o[3];H+=o[0]+o[2];if(W<=0||H<=0)return 1;
    web_image_t own={0},*im=&own;web_surface_t t;uint32_t table[WEB_TABLE_SIZE];
    if(b->image.type==CSS_IMG_URL){
        if(!p->p->natural||!p->p->natural(p->p->ctx,b->image.url,&nw,&nh,&ratio))return 0;
        if(nw<=0||nh<=0){nw=W/k;nh=H/k;}
        im=p->p->image(p->p->ctx,box->node,b->image.url,(int)ceilf(nw),(int)ceilf(nh));if(!im)return 0;
    }else{
        nw=W/k;nh=H/k;int tw=(int)ceilf(W),th=(int)ceilf(H);if(!web_surface_init(&t,tw,th))return 0;
        web_matrix_t one=WEB_IDENTITY;web_brush_t g=web_gradient(&b->image,0,0,W,H,k,&one,table);web_fill_rect(&t,NULL,0,0,tw,th,&g,WEB_OP_COPY);own=(web_image_t){.width=tw,.height=th,.px=t.px};
    }
    float sx=(float)im->width/nw,sy=(float)im->height/nh,c[4];for(int i=0;i<4;i++){int up=!(i&1);float size=up?nh:nw,v=b->slice_pct>>i&1?b->slice[i]*size/100:b->slice[i];c[i]=max_f(0,min_f(v,size))*(up?sy:sx);w[i]=b->width_n>>i&1?b->width[i].px*e[i]:css_len(&b->width[i],(up?H:W)/k)*k;if(f->straight)w[i]=roundf(w[i]);}
    float fit=1;if(w[0]+w[2]>H)fit=min_f(fit,H/(w[0]+w[2]));if(w[1]+w[3]>W)fit=min_f(fit,W/(w[1]+w[3]));
    for(int i=0;i<4;i++)w[i]*=fit;
    float iw=(float)im->width,ih=(float)im->height,mw=iw-c[1]-c[3],mh=ih-c[0]-c[2],cw=W-w[1]-w[3],ch=H-w[0]-w[2];int rx=b->repeat[0],ry=b->repeat[1];
#define CUT(a0,a1,a2,a3) ((const float[4]){a0,a1,a2,a3})
    slice(p,f,im,CUT(0,0,c[3],c[0]),x,y,w[3],w[0],w[3],w[0],0,0);slice(p,f,im,CUT(iw-c[1],0,c[1],c[0]),x+W-w[1],y,w[1],w[0],w[1],w[0],0,0);
    slice(p,f,im,CUT(0,ih-c[2],c[3],c[2]),x,y+H-w[2],w[3],w[2],w[3],w[2],0,0);slice(p,f,im,CUT(iw-c[1],ih-c[2],c[1],c[2]),x+W-w[1],y+H-w[2],w[1],w[2],w[1],w[2],0,0);
#define ALONG(size,cut,wide) ((cut)>0?(size)*(wide)/(cut):0) /* a side keeps the shape of its piece */
    slice(p,f,im,CUT(c[3],0,mw,c[0]),x+w[3],y,cw,w[0],ALONG(mw,c[0],w[0]),w[0],rx,0);slice(p,f,im,CUT(c[3],ih-c[2],mw,c[2]),x+w[3],y+H-w[2],cw,w[2],ALONG(mw,c[2],w[2]),w[2],rx,0);
    slice(p,f,im,CUT(0,c[0],c[3],mh),x,y+w[0],w[3],ch,w[3],ALONG(mh,c[3],w[3]),0,ry);slice(p,f,im,CUT(iw-c[1],c[0],c[1],mh),x+W-w[1],y+w[0],w[1],ch,w[1],ALONG(mh,c[1],w[1]),0,ry);
    if(b->fill){float kx=c[0]>0?w[0]/c[0]:c[2]>0?w[2]/c[2]:k/sx,ky=c[3]>0?w[3]/c[3]:c[1]>0?w[1]/c[1]:k/sy;slice(p,f,im,CUT(c[3],c[0],mw,mh),x+w[3],y+w[0],cw,ch,mw*kx,mh*ky,rx,ry);}
#undef CUT
#undef ALONG
    if(own.px)web_image_free(&own);
    return 1;
}
static uint32_t shade(uint32_t c,float by){ /* for the two halves of inset, outset, groove and ridge */
    float r=(float)((c>>16)&255)/255,g=(float)((c>>8)&255)/255,b=(float)(c&255)/255,v=max_f(r,max_f(g,b));if(v<=0)return (c&0xff000000u)|(by<0?0x545454u:0xa8a8a8u);
    if(by<0&&r>=1&&g>=1&&b>=1)return (c&0xff000000u)|0xababab;
    float k=max_f(0,min_f(1,v+by))/v;
    return (c&0xff000000u)|(uint32_t)(min_f(1,r*k)*255+0.5f)<<16|(uint32_t)(min_f(1,g*k)*255+0.5f)<<8|(uint32_t)(min_f(1,b*k)*255+0.5f);
}
static uint32_t darker(uint32_t c){return shade(c,-0.33f);}
static uint32_t lighter(uint32_t c){return shade(c,0.33f);}
static void side_shape(web_path_t *o,const web_round_t *a,const web_round_t *b,int i){ /* the part of the frame that belongs to one side */
    float x0=a->x,y0=a->y,x1=a->x+a->w,y1=a->y+a->h,u0=b->x,v0=b->y,u1=b->x+b->w,v1=b->y+b->h;
    if(has_round(a)){ /* as far as the middle, along the line between both corners */
        float mx=(x0+x1)/2,my=(y0+y1)/2,l=u0-x0,r=x1-u1,t=v0-y0,d=y1-v1;
#define REACH(px,py,dx,dy,cx,cy) do{float k=max_f((dx)>0?fabsf((cx)-(px))/(dx):0,(dy)>0?fabsf((cy)-(py))/(dy):0);float ka=(dx)>0?fabsf(mx-(px))/(dx):1e9f,kb=(dy)>0?fabsf(my-(py))/(dy):1e9f;k=min_f(ka,kb);if(k<1e8f){cx=(px)+((cx)>(px)?1:-1)*(dx)*k;cy=(py)+((cy)>(py)?1:-1)*(dy)*k;}}while(0)
        float ax=mx,ay=my,bx=mx,by=my,cx=mx,cy=my,ex=mx,ey=my;REACH(x0,y0,l,t,ax,ay);REACH(x1,y0,r,t,bx,by);REACH(x1,y1,r,d,cx,cy);REACH(x0,y1,l,d,ex,ey);
#undef REACH
        u0=ax;v0=ay;
        float q[4][8]={{x0,y0,x1,y0,bx,by,ax,ay},{x1,y0,x1,y1,cx,cy,bx,by},{x1,y1,x0,y1,ex,ey,cx,cy},{x0,y1,x0,y0,ax,ay,ex,ey}};
        for(int k=0;k<8;k+=2){if(k)web_path_line(o,q[i][k],q[i][k+1]);else web_path_move(o,q[i][0],q[i][1]);}
        web_path_close(o);return;
    }
    float q[4][8]={{x0,y0,x1,y0,u1,v0,u0,v0},{x1,y0,x1,y1,u1,v1,u1,v0},{x1,y1,x0,y1,u0,v1,u1,v1},{x0,y1,x0,y0,u0,v0,u0,v1}};
    for(int k=0;k<8;k+=2){if(k)web_path_line(o,q[i][k],q[i][k+1]);else web_path_move(o,q[i][0],q[i][1]);}
    web_path_close(o);
}
static void dashes(web_paint_t *p,const web_frame_t *f,const web_clip_t *c,const web_round_t *a,int i,const float e[4],int style,uint32_t color,int all){
    float w=e[i];int round=style==CSS_LINE_DOTTED&&w>2.5f;float half=w/2,x0=a->x,y0=a->y,x1=a->x+a->w,y1=a->y+a->h;web_path_t q={0},o={0};web_stroke_t s={.width=w,.cap=round?WEB_CAP_ROUND:WEB_CAP_BUTT};float length;
    if(all){web_round_t m=web_round_inset(*a,half,half,half,half);outline_of(&q,&m);length=web_path_length(&q);}
    else{
        float in=round?half:0;
        if(i==0||i==2){float y=i?y1-half:y0+half;web_path_move(&q,x0+in,y);web_path_line(&q,x1-in,y);length=x1-x0-2*in;}else{float x=i==1?x1-half:x0+half;web_path_move(&q,x,y0+in);web_path_line(&q,x,y1-in);length=y1-y0-2*in;}
    }
    float d[2];
    if(round){float n=max_f(1,roundf(length/(2*w)));d[0]=0.001f;d[1]=length/n-0.001f-0.002f/n;}
    else if(style==CSS_LINE_DOTTED){float n=max_f(1,roundf((length-w)/(2*w)));d[0]=w;d[1]=(length-w)/n-w;if(all)d[1]=length/max_f(1,roundf(length/(2*w)))-w;if(d[1]<=0)d[1]=w;}
    else{float on=w*(w>=3?2:3),gap=w*(w>=3?1:2),n=floorf((length+gap)/(on+gap));if(n<1)n=1;d[0]=on;d[1]=n>1?(length-n*on)/(n-1):length;if(all&&n>1)d[1]=(length-n*on)/n;if(d[1]<=0)d[1]=0.01f;}
    s.dash=d;s.dash_count=2;web_path_stroke(&q,&s,1,&o);web_brush_t b=web_brush_color(color);web_fill_path(p->to,c,&o,&f->m,0,&b,WEB_OP_OVER);web_path_free(&q);web_path_free(&o);
}
static web_round_t between(const web_round_t *a,const float e[4],float k){return web_round_inset(*a,e[0]*k,e[1]*k,e[2]*k,e[3]*k);}
static void draw_side(web_paint_t *p,const web_frame_t *f,const web_clip_t *c,const web_round_t *a,const web_round_t *b,const float e[4],int i,int style,uint32_t color,int all){
    switch(style){
    case CSS_LINE_DASHED:case CSS_LINE_DOTTED:dashes(p,f,c,a,i,e,style,color,all);break;
    case CSS_LINE_DOUBLE:if(e[i]>=3){web_round_t m=between(a,e,1/3.0f),n=between(a,e,2/3.0f);if(f->straight&&!has_round(a)){for(int q=0;q<1;q++){m=web_round_inset(*a,ceilf(e[0]/3),ceilf(e[1]/3),ceilf(e[2]/3),ceilf(e[3]/3));n=web_round_inset(*a,e[0]-ceilf(e[0]/3),e[1]-ceilf(e[1]/3),e[2]-ceilf(e[2]/3),e[3]-ceilf(e[3]/3));}}fill_ring(p,f,c,a,&m,color);fill_ring(p,f,c,&n,b,color);break;}fill_ring(p,f,c,a,b,color);break;
    case CSS_LINE_GROOVE:case CSS_LINE_RIDGE:{int top=i==0||i==3;uint32_t d=darker(color),l=lighter(color);int in=(style==CSS_LINE_GROOVE)==top;uint32_t x=in?d:l,y=in?l:d;web_round_t m=between(a,e,0.5f);fill_ring(p,f,c,a,&m,x);fill_ring(p,f,c,&m,b,y);break;}
    case CSS_LINE_INSET:fill_ring(p,f,c,a,b,i==0||i==3?darker(color):lighter(color));break;
    case CSS_LINE_OUTSET:fill_ring(p,f,c,a,b,i==0||i==3?lighter(color):darker(color));break;
    default:fill_ring(p,f,c,a,b,color);
    }
}
static void draw_frame(web_paint_t *p,const web_frame_t *f,const web_round_t *a,const float e[4],const uint8_t style[4],const uint32_t color[4]){
    web_round_t b=web_round_inset(*a,e[0],e[1],e[2],e[3]);int first=-1,same=1,plain=1;
    for(int i=0;i<4;i++){
        if(!(e[i]>0)||style[i]<=CSS_LINE_HIDDEN)continue;
        if(first<0){first=i;}else if(style[i]!=style[first]||color[i]!=color[first])same=0;
        if(style[i]!=CSS_LINE_SOLID&&style[i]!=CSS_LINE_DOUBLE)plain=0;
    }
    if(first<0)return;
    if(same&&plain&&(style[first]==CSS_LINE_SOLID||(e[0]==e[1]&&e[1]==e[2]&&e[2]==e[3]))){
        if(style[first]==CSS_LINE_SOLID&&f->straight&&!has_round(a)&&whole(a)&&whole(&b)){
            web_brush_t k=web_brush_color(color[first]);int x0=(int)a->x,y0=(int)a->y,x1=(int)(a->x+a->w),y1=(int)(a->y+a->h),u0=(int)b.x,v0=(int)b.y,u1=(int)(b.x+b.w),v1=(int)(b.y+b.h);if(b.h<=0){v0=v1=y1;}if(b.w<=0){u0=u1=x1;}
            web_fill_rect(p->to,&p->clip,x0,y0,x1,v0,&k,WEB_OP_OVER);web_fill_rect(p->to,&p->clip,x0,v1,x1,y1,&k,WEB_OP_OVER);web_fill_rect(p->to,&p->clip,x0,v0,u0,v1,&k,WEB_OP_OVER);web_fill_rect(p->to,&p->clip,u1,v0,x1,v1,&k,WEB_OP_OVER);return;
        }
        draw_side(p,f,&p->clip,a,&b,e,first,style[first],color[first],1);return;
    }
    if(same&&has_round(a)&&e[0]==e[1]&&e[1]==e[2]&&e[2]==e[3]&&(style[first]==CSS_LINE_DASHED||style[first]==CSS_LINE_DOTTED)){dashes(p,f,&p->clip,a,0,e,style[0],color[0],1);return;}
    for(int i=0;i<4;i++){
        if(!(e[i]>0)||style[i]<=CSS_LINE_HIDDEN||!(color[i]>>24))continue;
        /* A side with nothing beside it is a rectangle. */
        int alone=!has_round(a)&&(style[(i+1)%4]<=CSS_LINE_HIDDEN||!(e[(i+1)%4]>0))&&(style[(i+3)%4]<=CSS_LINE_HIDDEN||!(e[(i+3)%4]>0));
        int line=style[i]==CSS_LINE_DASHED||style[i]==CSS_LINE_DOTTED;
        if(!has_round(a)&&(alone||line||style[i]==CSS_LINE_SOLID)){
            if(line){dashes(p,f,&p->clip,a,i,e,style[i],color[i],0);continue;}
            if(alone){web_round_t q=*a;float only[4]={0};only[i]=e[i];if(style[i]==CSS_LINE_SOLID||style[i]==CSS_LINE_INSET||style[i]==CSS_LINE_OUTSET){int dark=style[i]!=CSS_LINE_SOLID&&(i==0||i==3)==(style[i]==CSS_LINE_INSET);if(i==0)q.h=e[0];else if(i==1){q.x=a->x+a->w-e[1];q.w=e[1];}else if(i==2){q.y=a->y+a->h-e[2];q.h=e[2];}else q.w=e[3];web_brush_t k=web_brush_color(dark?darker(color[i]):style[i]==CSS_LINE_SOLID?color[i]:lighter(color[i]));web_fill_round(p,f,&q,&k);}else{web_round_t in=web_round_inset(*a,only[0],only[1],only[2],only[3]);draw_side(p,f,&p->clip,a,&in,only,i,style[i],color[i],0);}continue;}
            web_path_t q={0};side_shape(&q,a,&b,i);web_brush_t k=web_brush_color(color[i]);web_fill_path(p->to,&p->clip,&q,&f->m,0,&k,WEB_OP_OVER);web_path_free(&q);continue;
        }
        web_path_t q={0};side_shape(&q,a,&b,i);uint8_t *own;web_clip_t c=web_clip_path(p->clip,&q,&f->m,0,&own);web_path_free(&q);
        if(!web_clip_empty(&c))draw_side(p,f,&c,a,&b,e,i,style[i],color[i],0);
        free(own);
    }
}
void web_draw_outline(web_paint_t *p,const css_style_t *s,float x,float y,float w,float h){
    float o=s->outline_offset,t=s->outline_width;int style=s->outline_style;uint32_t c=s->outline_color;if(style<=CSS_LINE_HIDDEN)return;
    if(style>CSS_LINE_OUTSET){style=CSS_LINE_SOLID;t=max_f(t,2);}
    if(!(t>0)||!(c>>24))return;
    web_frame_t f=web_frame_of(p);web_round_t r=web_round_of(&f,p,s,x,y,w,h,1,1);float e=-(o+t)*f.k;if(f.straight)e=-roundf(-e);r=web_round_inset(r,e,e,e,e);
    if(s->outline_style>CSS_LINE_OUTSET&&!has_round(&r))for(int i=0;i<8;i++)r.r[i]=2*f.k;
    float q=max_f(f.straight?roundf(t*f.k):t*f.k,1),b[4]={q,q,q,q};const uint8_t st[4]={(uint8_t)style,(uint8_t)style,(uint8_t)style,(uint8_t)style};const uint32_t co[4]={c,c,c,c};draw_frame(p,&f,&r,b,st,co);
}
void web_draw_box(web_paint_t *p,const web_box_t *b,float x,float y,float w,float h,int first,int last,const web_path_t *text){
    const css_style_t *s=b->style;int any=(s->bg_color>>24)||s->bg_image||s->box_shadow,line=0;
    for(int i=0;i<4;i++)if(b->border[i]>0&&s->border_style[i]>CSS_LINE_HIDDEN&&(s->border_color[i]>>24||s->border_image))line=1;
    if(b->node&&b->node->local_name==LXB_TAG_OPTION&&b->node->parent&&b->node->parent->type==LXB_DOM_NODE_TYPE_ELEMENT&&web_option_chosen(p,b->node)){web_frame_t o=web_frame_of(p);web_round_t q=web_round_of(&o,p,s,x,y,w,h,1,1);web_brush_t c=web_brush_color(0xffcececeu);web_fill_round(p,&o,&q,&c);return;}
    if((!any&&!line)||w<=0||h<=0)return;
    if(s->native&&b->control&&b->control!=CONTROL_LIST)return; /* drawn with the control */
    web_frame_t f=web_frame_of(p);web_round_t r=web_round_of(&f,p,s,x,y,w,h,first,last);
    float e[4];uint8_t st[4];for(int i=0;i<4;i++){int off=(i==3&&!first)||(i==1&&!last);e[i]=off?0:b->border[i];st[i]=off?0:s->border_style[i];}
    if(s->box_shadow)outer_shadows(p,&f,s,&r);
    if((s->bg_color>>24)||s->bg_image)web_draw_background(p,b,s,&r,&f,e,b->padding,text,0);
    if(s->box_shadow){web_round_t pad=web_round_inset(r,e[0]*f.k,e[1]*f.k,e[2]*f.k,e[3]*f.k);inner_shadows(p,&f,s,&pad);}
    if(!line)return;
    float d[4];for(int i=0;i<4;i++){d[i]=e[i]*f.k;if(f.straight&&d[i]>0){
        if(b->collapsed_borders){ /* two cells share a line: each takes its half, odd pixels go to one of them */
            float all=max_f(1,roundf(2*d[i]));d[i]=i==0||i==3?floorf(all/2):ceilf(all/2);}
        else d[i]=max_f(1,floorf(d[i]+0.01f));}}
    if(s->border_image&&first&&last&&border_image(p,b,&f,&r,d,s->border_image))return;
    draw_frame(p,&f,&r,d,st,s->border_color);
}
/* ---- pictures ---- */
void web_draw_picture(web_paint_t *p,const web_box_t *b){
    const css_style_t *s=b->style;float x=b->ax+content_x(b),y=b->ay+content_y(b),w=b->w-box_hpad(b),h=b->h-box_vpad(b);if(w<=0||h<=0)return;
    if(b->svg){
        web_clip_t keep=p->clip;web_frame_t f=web_frame_of(p);
        if(s->overflow_x!=CSS_OVERFLOW_VISIBLE){web_round_t r=place(&f,p,x,y,w,h);web_path_t q={0};uint8_t *own;outline_of(&q,&r);if(f.straight)p->clip=web_clip_rect(p->clip,(int)r.x,(int)r.y,(int)(r.x+r.w),(int)(r.y+r.h));else{p->clip=web_clip_path(p->clip,&q,&f.m,0,&own);web_path_free(&q);web_matrix_t m=web_matrix_mul(p->m,(web_matrix_t){1,0,0,1,x,y});web_svg_draw(p,b->svg,w,h,&m);free(own);p->clip=keep;return;}web_path_free(&q);}
        web_matrix_t m=web_matrix_mul(p->m,(web_matrix_t){1,0,0,1,x,y});web_svg_draw(p,b->svg,w,h,&m);p->clip=keep;return;
    }
    float scale=(float)web_matrix_scale(&p->m),nw=b->nat_w,nh=b->nat_h,dw=w,dh=h,dx=0,dy=0;
    if(nw>0&&nh>0&&s->object_fit!=CSS_FIT_FILL){
        float k=s->object_fit==CSS_FIT_CONTAIN?min_f(w/nw,h/nh):s->object_fit==CSS_FIT_COVER?max_f(w/nw,h/nh):s->object_fit==CSS_FIT_NONE?1:min_f(1,min_f(w/nw,h/nh));
        dw=nw*k;dh=nh*k;dx=s->object_position?css_len(&s->object_position->x,w-dw):(w-dw)/2;dy=s->object_position?css_len(&s->object_position->y,h-dh):(h-dh)/2;
    }
    web_image_t *im=p->p->image?p->p->image(p->p->ctx,b->node,NULL,(int)ceilf(dw*scale),(int)ceilf(dh*scale)):NULL;if(!im)return;
    web_frame_t f=web_frame_of(p);web_round_t outer=web_round_of(&f,p,s,b->ax,b->ay,b->w,b->h,1,1),box=web_round_inset(outer,content_y(b)*f.k,(b->padding[1]+b->border[1])*f.k,(b->padding[2]+b->border[2])*f.k,content_x(b)*f.k),dest;
    if(f.straight){web_round_t q=place(&f,p,x,y,w,h);box.x=q.x;box.y=q.y;box.w=q.w;box.h=q.h;}
    dest=place(&f,p,x+dx,y+dy,dw,dh);web_matrix_t inv;if(dest.w<=0||dest.h<=0||!web_matrix_invert(f.m,&inv))return;
    web_brush_t k={.type=WEB_BRUSH_IMAGE,.alpha=1,.image=im,.pixelated=s->image_rendering==1||s->image_rendering==2};k.to_brush=web_matrix_mul(web_matrix_mul((web_matrix_t){im->width/dest.w,0,0,im->height/dest.h,0,0},(web_matrix_t){1,0,0,1,-dest.x,-dest.y}),inv);
    if(dest.x<=box.x&&dest.y<=box.y&&dest.x+dest.w>=box.x+box.w&&dest.y+dest.h>=box.y+box.h){web_fill_round(p,&f,&box,&k);return;}
    web_clip_t keep=p->clip;uint8_t *own=NULL;if(has_round(&box)){web_path_t q={0};outline_of(&q,&box);p->clip=web_clip_path(p->clip,&q,&f.m,0,&own);web_path_free(&q);}
    float x0=max_f(dest.x,box.x),y0=max_f(dest.y,box.y),x1=min_f(dest.x+dest.w,box.x+box.w),y1=min_f(dest.y+dest.h,box.y+box.h);web_round_t d={x0,y0,x1-x0,y1-y0,{0}};web_fill_round(p,&f,&d,&k);p->clip=keep;free(own);
}
