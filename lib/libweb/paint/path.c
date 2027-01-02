/* Outlines: building, measuring, stroking. Interface: raster.h. */
#include "raster.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#define PI 3.14159265358979323846

web_matrix_t web_matrix_mul(web_matrix_t m,web_matrix_t n){
    return (web_matrix_t){m.a*n.a+m.c*n.b,m.b*n.a+m.d*n.b,m.a*n.c+m.c*n.d,m.b*n.c+m.d*n.d,m.a*n.e+m.c*n.f+m.e,m.b*n.e+m.d*n.f+m.f};
}
int web_matrix_invert(web_matrix_t m,web_matrix_t *o){
    double det=m.a*m.d-m.b*m.c;if(!(fabs(det)>1e-12)||!isfinite(det))return 0;
    *o=(web_matrix_t){m.d/det,-m.b/det,-m.c/det,m.a/det,(m.c*m.f-m.d*m.e)/det,(m.b*m.e-m.a*m.f)/det};return 1;
}
double web_matrix_scale(const web_matrix_t *m){return sqrt(fabs(m->a*m->d-m->b*m->c));}

void web_path_free(web_path_t *p){free(p->cmd);free(p->v);*p=(web_path_t){0};}
void web_path_clear(web_path_t *p){p->count=p->used=0;p->x=p->y=p->sx=p->sy=0;p->open=p->failed=0;}
static float *put(web_path_t *p,int cmd,unsigned n){
    if(p->count+1>p->cmd_cap){uint32_t c=p->cmd_cap?p->cmd_cap*2:16;uint8_t *k=realloc(p->cmd,c);if(!k){p->failed=1;return NULL;}p->cmd=k;p->cmd_cap=c;}
    if(p->used+n>p->v_cap){uint32_t c=p->v_cap?p->v_cap*2:64;float *k=realloc(p->v,c*sizeof(*k));if(!k){p->failed=1;return NULL;}p->v=k;p->v_cap=c;}
    p->cmd[p->count++]=(uint8_t)cmd;p->used+=n;return p->v+p->used-n;
}
void web_path_move(web_path_t *p,float x,float y){
    if(p->count&&p->cmd[p->count-1]=='M'){p->v[p->used-2]=x;p->v[p->used-1]=y;}
    else{float *v=put(p,'M',2);if(!v)return;v[0]=x;v[1]=y;}
    p->x=p->sx=x;p->y=p->sy=y;p->open=1;
}
static int started(web_path_t *p,float x,float y){if(!p->open)web_path_move(p,p->count?p->sx:x,p->count?p->sy:y);return !p->failed;}
void web_path_line(web_path_t *p,float x,float y){if(!started(p,x,y))return;float *v=put(p,'L',2);if(!v)return;v[0]=p->x=x;v[1]=p->y=y;}
void web_path_quad(web_path_t *p,float x1,float y1,float x,float y){if(!started(p,x1,y1))return;float *v=put(p,'Q',4);if(!v)return;v[0]=x1;v[1]=y1;v[2]=p->x=x;v[3]=p->y=y;}
void web_path_cubic(web_path_t *p,float x1,float y1,float x2,float y2,float x,float y){if(!started(p,x1,y1))return;float *v=put(p,'C',6);if(!v)return;v[0]=x1;v[1]=y1;v[2]=x2;v[3]=y2;v[4]=p->x=x;v[5]=p->y=y;}
void web_path_close(web_path_t *p){if(!p->open)return;if(!put(p,'Z',0))return;p->x=p->sx;p->y=p->sy;p->open=0;}
void web_path_arc(web_path_t *p,float cx,float cy,float rx,float ry,float rot,float from,float to,int back){
    double sweep=to-from;
    if(!back){if(sweep>=2*PI-1e-6)sweep=2*PI;else{sweep=fmod(sweep,2*PI);if(sweep<0)sweep+=2*PI;}}
    else{if(sweep<=-2*PI+1e-6)sweep=-2*PI;else{sweep=fmod(sweep,2*PI);if(sweep>0)sweep-=2*PI;}}
    double cr=cos(rot),sr=sin(rot);int n=(int)ceil(fabs(sweep)/(PI/2)-1e-9);
    double a=from,x=rx*cos(a),y=ry*sin(a);float px=(float)(cx+x*cr-y*sr),py=(float)(cy+x*sr+y*cr);
    if(p->open)web_path_line(p,px,py);else web_path_move(p,px,py);
    if(n<1)return;
    double step=sweep/n,k=4.0/3*tan(step/4);
    for(int i=0;i<n;i++,a+=step){
        double c0=cos(a),s0=sin(a),c1=cos(a+step),s1=sin(a+step),q[6]={rx*(c0-k*s0),ry*(s0+k*c0),rx*(c1+k*s1),ry*(s1-k*c1),rx*c1,ry*s1};float o[6];
        for(int j=0;j<6;j+=2){o[j]=(float)(cx+q[j]*cr-q[j+1]*sr);o[j+1]=(float)(cy+q[j]*sr+q[j+1]*cr);}
        web_path_cubic(p,o[0],o[1],o[2],o[3],o[4],o[5]);
    }
}
void web_path_arc_to(web_path_t *p,float rxf,float ryf,float rot,int large,int sweep,float xf,float yf){
    double rx=fabs(rxf),ry=fabs(ryf),x0=p->x,y0=p->y,x1=xf,y1=yf;
    if(rx<1e-9||ry<1e-9||(x0==x1&&y0==y1)){web_path_line(p,xf,yf);return;}
    double c=cos(rot),s=sin(rot),dx=(x0-x1)/2,dy=(y0-y1)/2,u=c*dx+s*dy,v=-s*dx+c*dy,l=u*u/(rx*rx)+v*v/(ry*ry);
    if(l>1){l=sqrt(l);rx*=l;ry*=l;}
    double q=(rx*rx*ry*ry-rx*rx*v*v-ry*ry*u*u)/(rx*rx*v*v+ry*ry*u*u);q=q<0?0:sqrt(q);if(large==sweep)q=-q;
    double cu=q*rx*v/ry,cv=-q*ry*u/rx,cx=c*cu-s*cv+(x0+x1)/2,cy=s*cu+c*cv+(y0+y1)/2;
    double a=atan2((v-cv)/ry,(u-cu)/rx),b=atan2((-v-cv)/ry,(-u-cu)/rx);
    web_path_arc(p,(float)cx,(float)cy,(float)rx,(float)ry,rot,(float)a,(float)b,!sweep);
    if(p->used>=2&&!p->failed){p->v[p->used-2]=p->x=xf;p->v[p->used-1]=p->y=yf;}
}
void web_path_rect(web_path_t *p,float x,float y,float w,float h){web_path_move(p,x,y);web_path_line(p,x+w,y);web_path_line(p,x+w,y+h);web_path_line(p,x,y+h);web_path_close(p);}
void web_path_round_rect(web_path_t *p,float x,float y,float w,float h,const float in[8]){
    float r[8],k=1;int any=0;for(int i=0;i<8;i++){r[i]=in[i]>0?in[i]:0;}
    for(int i=0;i<8;i+=2){if(r[i]<=0||r[i+1]<=0)r[i]=r[i+1]=0;else any=1;}
    if(!any){web_path_rect(p,x,y,w,h);return;}
#define LIMIT(sum,room) if((sum)>(room)&&(sum)>0&&(room)/(sum)<k)k=(room)/(sum)
    LIMIT(r[0]+r[2],w);LIMIT(r[6]+r[4],w);LIMIT(r[1]+r[7],h);LIMIT(r[3]+r[5],h);
#undef LIMIT
    for(int i=0;i<8;i++)r[i]*=k;
    const float c=0.44771525f; /* 1 - the handle of a quarter circle */
    float x1=x+w,y1=y+h;
    web_path_move(p,x+r[0],y);web_path_line(p,x1-r[2],y);if(r[2]>0)web_path_cubic(p,x1-r[2]*c,y,x1,y+r[3]*c,x1,y+r[3]);
    web_path_line(p,x1,y1-r[5]);if(r[4]>0)web_path_cubic(p,x1,y1-r[5]*c,x1-r[4]*c,y1,x1-r[4],y1);
    web_path_line(p,x+r[6],y1);if(r[6]>0)web_path_cubic(p,x+r[6]*c,y1,x,y1-r[7]*c,x,y1-r[7]);
    web_path_line(p,x,y+r[1]);if(r[0]>0)web_path_cubic(p,x,y+r[1]*c,x+r[0]*c,y,x+r[0],y);
    web_path_close(p);
}
static unsigned values(int c){return c=='M'||c=='L'?2:c=='Q'?4:c=='C'?6:0;}
void web_path_add(web_path_t *p,const web_path_t *q,const web_matrix_t *m){
    for(uint32_t i=0,at=0;i<q->count;i++){
        unsigned n=values(q->cmd[i]);float *v=put(p,q->cmd[i],n);if(!v)return;
        for(unsigned k=0;k<n;k+=2){double x=q->v[at+k],y=q->v[at+k+1];if(m)web_matrix_point(m,x,y,&x,&y);v[k]=(float)x;v[k+1]=(float)y;}
        if(q->cmd[i]=='M'){p->sx=v[0];p->sy=v[1];p->open=1;}
        if(n){p->x=v[n-2];p->y=v[n-1];}else{p->x=p->sx;p->y=p->sy;p->open=0;}
        at+=n;
    }
}
int web_path_bounds(const web_path_t *p,const web_matrix_t *m,float b[4]){
    b[0]=b[1]=INFINITY;b[2]=b[3]=-INFINITY;
    for(uint32_t i=0;i+1<p->used;i+=2){double x=p->v[i],y=p->v[i+1];if(m)web_matrix_point(m,x,y,&x,&y);if(x<b[0])b[0]=(float)x;if(y<b[1])b[1]=(float)y;if(x>b[2])b[2]=(float)x;if(y>b[3])b[3]=(float)y;}
    return b[0]<=b[2]&&b[1]<=b[3];
}
/* ---- straight pieces ---- */
typedef struct {float *v;uint32_t n,cap;int failed;} points_t; /* x, y; a new outline starts after NAN, closed */
static void point(points_t *o,float x,float y){
    if(o->n+2>o->cap){uint32_t c=o->cap?o->cap*2:128;float *k=realloc(o->v,c*sizeof(*k));if(!k){o->failed=1;return;}o->v=k;o->cap=c;}
    o->v[o->n++]=x;o->v[o->n++]=y;
}
static void curve(points_t *o,double x0,double y0,const float *v,int cubic,double scale){
    double ax,ay,bx,by;
    if(cubic){ax=v[2]-2*v[0]+x0;ay=v[3]-2*v[1]+y0;bx=v[4]-2*v[2]+v[0];by=v[5]-2*v[3]+v[1];}else{ax=bx=v[2]-2*v[0]+x0;ay=by=v[3]-2*v[1]+y0;}
    double big=fmax(ax*ax+ay*ay,bx*bx+by*by),steps=ceil(sqrt(sqrt(big)*scale*(cubic?6:2)/8/0.1));int n=steps<1?1:steps>256?256:(int)steps;
    for(int i=1;i<=n;i++){
        double t=(double)i/n,u=1-t,x,y;
        if(cubic){x=u*u*u*x0+3*u*u*t*v[0]+3*u*t*t*v[2]+t*t*t*v[4];y=u*u*u*y0+3*u*u*t*v[1]+3*u*t*t*v[3]+t*t*t*v[5];}
        else{x=u*u*x0+2*u*t*v[0]+t*t*v[2];y=u*u*y0+2*u*t*v[1]+t*t*v[3];}
        point(o,(float)x,(float)y);
    }
}
/* Each outline: points, then NAN and 1 when it was closed. */
static void flatten(const web_path_t *p,double scale,points_t *o){
    double x=0,y=0,sx=0,sy=0;int open=0;
    for(uint32_t i=0,at=0;i<p->count;i++){
        const float *v=p->v+at;int c=p->cmd[i];at+=values(c);
        if(c=='M'){if(open)point(o,NAN,0);point(o,v[0],v[1]);x=sx=v[0];y=sy=v[1];open=1;continue;}
        if(c=='Z'){if(open)point(o,NAN,1);open=0;x=sx;y=sy;continue;}
        if(!open){point(o,(float)x,(float)y);open=1;}
        if(c=='L'){point(o,v[0],v[1]);x=v[0];y=v[1];}
        else if(c=='Q'){curve(o,x,y,v,0,scale);x=v[2];y=v[3];}
        else{curve(o,x,y,v,1,scale);x=v[4];y=v[5];}
    }
    if(open)point(o,NAN,0);
}
float *web_path_points(const web_path_t *p,const web_matrix_t *m,uint32_t *n){
    points_t o={0};flatten(p,m?fmax(hypot(m->a,m->b),hypot(m->c,m->d)):1,&o);*n=o.n;
    if(m)for(uint32_t i=0;i<o.n;i+=2)if(!isnan(o.v[i])){double x,y;web_matrix_point(m,o.v[i],o.v[i+1],&x,&y);o.v[i]=(float)x;o.v[i+1]=(float)y;}
    return o.v;
}
float web_path_length(const web_path_t *p){
    points_t o={0};flatten(p,1,&o);double all=0;
    for(uint32_t i=0,from=0;i<o.n;i+=2){
        if(isnan(o.v[i])){if(o.v[i+1]!=0&&i>from)all+=hypot(o.v[i-2]-o.v[from],o.v[i-1]-o.v[from+1]);from=i+2;continue;}
        if(i>from)all+=hypot(o.v[i]-o.v[i-2],o.v[i+1]-o.v[i-1]);
    }
    free(o.v);return (float)all;
}
int web_path_contains(const web_path_t *p,const web_matrix_t *m,float x,float y,int even_odd){
    points_t o={0};o.v=web_path_points(p,m,&o.n);int wind=0;
    for(uint32_t i=0,from=0;i<o.n;i+=2){
        uint32_t a=i,b=i+2;if(isnan(o.v[i])){from=i+2;continue;}if(isnan(o.v[b]))b=from;
        float x0=o.v[a],y0=o.v[a+1],x1=o.v[b],y1=o.v[b+1];
        if((y0<=y)!=(y1<=y)){float cross=x0+(y-y0)*(x1-x0)/(y1-y0);if(cross>x)wind+=y1>y0?1:-1;}
    }
    free(o.v);return even_odd?wind&1:wind!=0;
}
/* ---- strokes ---- */
typedef struct {web_path_t *out;double r,miter,step;int cap,join;} pen_t;
static void fan(pen_t *p,double x,double y,double a,double b){ /* a piece of a circle, a to b the short way */
    double d=b-a;while(d>PI)d-=2*PI;while(d<-PI)d+=2*PI;
    int n=(int)ceil(fabs(d)/p->step);web_path_move(p->out,(float)x,(float)y);
    for(int i=0;i<=n;i++){double t=a+d*i/(n?n:1);web_path_line(p->out,(float)(x+p->r*cos(t)),(float)(y+p->r*sin(t)));}
    web_path_close(p->out);
}
static void quad4(web_path_t *o,double ax,double ay,double bx,double by,double cx,double cy,double dx,double dy){
    /* always the same way round, so that pieces add up */
    double area=(bx-ax)*(cy-ay)-(by-ay)*(cx-ax)+(cx-ax)*(dy-ay)-(cy-ay)*(dx-ax);
    web_path_move(o,(float)ax,(float)ay);
    if(area>=0){web_path_line(o,(float)bx,(float)by);web_path_line(o,(float)cx,(float)cy);web_path_line(o,(float)dx,(float)dy);}
    else{web_path_line(o,(float)dx,(float)dy);web_path_line(o,(float)cx,(float)cy);web_path_line(o,(float)bx,(float)by);}
    web_path_close(o);
}
static void join(pen_t *p,double x,double y,double ax,double ay,double bx,double by){ /* unit directions before and after */
    double cross=ax*by-ay*bx,dot=ax*bx+ay*by;if(fabs(cross)<1e-6&&dot>0)return;
    double s=cross>0?-1:1; /* the outer side */
    double nx0=-ay*s*p->r,ny0=ax*s*p->r,nx1=-by*s*p->r,ny1=bx*s*p->r;
    if(p->join==WEB_JOIN_ROUND){
        double a=atan2(ny0,nx0),b=atan2(ny1,nx1),d=b-a;while(d>PI)d-=2*PI;while(d<-PI)d+=2*PI;
        if(d>=0)fan(p,x,y,a,b);else fan(p,x,y,b,a);
        return;
    }
    if(p->join==WEB_JOIN_MITER){
        double half=sqrt((1+dot)/2); /* sine of half the inner angle */
        if(half>1e-6&&1/half<=p->miter){double mx=nx0+nx1,my=ny0+ny1,l=hypot(mx,my);if(l>1e-9){double k=p->r/half/l;quad4(p->out,x,y,x+nx0,y+ny0,x+mx*k,y+my*k,x+nx1,y+ny1);return;}}
    }
    quad4(p->out,x,y,x+nx0,y+ny0,x+nx1,y+ny1,x,y);
}
static void line_piece(pen_t *p,const float *v,uint32_t n,int closed){ /* n points, no two alike in a row */
    if(n==1){
        float x=v[0],y=v[1];double r=p->r;if(p->cap==WEB_CAP_BUTT)return;
        if(p->cap==WEB_CAP_SQUARE)web_path_rect(p->out,(float)(x-r),(float)(y-r),(float)(2*r),(float)(2*r));
        else{fan(p,x,y,0,PI-1e-9);fan(p,x,y,PI,2*PI-1e-9);}
        return;
    }
    double px=0,py=0,fx=0,fy=0;uint32_t segs=closed?n:n-1;
    for(uint32_t i=0;i<segs;i++){
        const float *a=v+i*2,*b=v+(i+1)%n*2;double dx=b[0]-a[0],dy=b[1]-a[1],l=hypot(dx,dy);dx/=l;dy/=l;
        double x0=a[0],y0=a[1],x1=b[0],y1=b[1],nx=-dy*p->r,ny=dx*p->r;
        if(i)join(p,a[0],a[1],px,py,dx,dy);else{fx=dx;fy=dy;}
        if(!closed&&p->cap==WEB_CAP_SQUARE){if(i==0){x0-=dx*p->r;y0-=dy*p->r;}if(i==segs-1){x1+=dx*p->r;y1+=dy*p->r;}}
        quad4(p->out,x0+nx,y0+ny,x0-nx,y0-ny,x1-nx,y1-ny,x1+nx,y1+ny);
        if(!closed&&p->cap==WEB_CAP_ROUND){double t=atan2(dy,dx);if(i==0){fan(p,a[0],a[1],t+PI/2,t+PI);fan(p,a[0],a[1],t+PI,t+PI*3/2);}if(i==segs-1){fan(p,b[0],b[1],t-PI/2,t);fan(p,b[0],b[1],t,t+PI/2);}}
        px=dx;py=dy;
    }
    if(closed)join(p,v[0],v[1],px,py,fx,fy);
}
static void dashed(pen_t *p,const float *v,uint32_t n,int closed,const web_stroke_t *s){
    double all=0;for(unsigned i=0;i<s->dash_count;i++)all+=s->dash[i]>0?s->dash[i]:0;
    if(!(all>1e-4)){line_piece(p,v,n,closed);return;}
    unsigned odd=s->dash_count&1,count=s->dash_count,at=0;double phase=fmod(s->dash_offset,all*(odd?2:1));if(phase<0)phase+=all*(odd?2:1);
    int on=1;while(phase>=s->dash[at%count]){phase-=s->dash[at%count];at++;on=!on;if(at>count*4)break;}
    double left=s->dash[at%count]-phase;points_t o={0};if(on)point(&o,v[0],v[1]);
    uint32_t segs=closed?n:n-1,budget=100000;
    for(uint32_t i=0;i<segs;i++){
        const float *a=v+i*2,*b=v+(i+1)%n*2;double l=hypot(b[0]-a[0],b[1]-a[1]),t=0;
        while(l-t>left&&budget--){
            t+=left;float x=(float)(a[0]+(b[0]-a[0])*t/l),y=(float)(a[1]+(b[1]-a[1])*t/l);
            if(on){if(o.n<2||o.v[o.n-2]!=x||o.v[o.n-1]!=y)point(&o,x,y);line_piece(p,o.v,o.n/2,0);o.n=0;}else{o.n=0;point(&o,x,y);}
            on=!on;at++;left=s->dash[at%count];
        }
        left-=l-t;if(on&&(o.n<2||o.v[o.n-2]!=b[0]||o.v[o.n-1]!=b[1]))point(&o,b[0],b[1]);
    }
    if(on&&o.n>=4)line_piece(p,o.v,o.n/2,0);
    free(o.v);
}
void web_path_stroke(const web_path_t *in,const web_stroke_t *s,double scale,web_path_t *out){
    if(!(s->width>0))return;
    pen_t p={.out=out,.r=s->width/2,.miter=s->miter>0?s->miter:10,.cap=s->cap,.join=s->join};
    double px=p.r*scale;p.step=px<0.5?PI/2:2*acos(1-0.1/px);if(!(p.step>0.05))p.step=0.05;if(p.step>PI/4)p.step=PI/4;
    points_t o={0};flatten(in,scale*(1+px/8),&o);uint32_t w=0,from=0;
    for(uint32_t i=0;i<o.n;i+=2){
        if(!isnan(o.v[i])){if(w==from||o.v[w-2]!=o.v[i]||o.v[w-1]!=o.v[i+1]){o.v[w]=o.v[i];o.v[w+1]=o.v[i+1];w+=2;}continue;}
        int closed=o.v[i+1]!=0;uint32_t n=(w-from)/2;
        if(closed&&n>1&&o.v[from]==o.v[w-2]&&o.v[from+1]==o.v[w-1])n--;
        if(n){if(s->dash_count&&n>1)dashed(&p,o.v+from,n,closed&&n>2,s);else line_piece(&p,o.v+from,n,closed&&n>1);}
        from=w=i+2;
    }
    free(o.v);
}
/* ---- the d attribute ---- */
static int number(const char **p,const char *end,float *out){
    const char *s=*p;while(s<end&&(*s==' '||*s==','||*s=='\n'||*s=='\t'||*s=='\r'))s++;
    const char *at=s;double v=0,sign=1,f=0.1;int any=0;
    if(s<end&&(*s=='-'||*s=='+'))sign=*s++=='-'?-1:1;
    while(s<end&&*s>='0'&&*s<='9'){v=v*10+(*s++-'0');any=1;}
    if(s<end&&*s=='.'){s++;while(s<end&&*s>='0'&&*s<='9'){v+=f*(*s++-'0');f/=10;any=1;}}
    if(!any){*p=at;return 0;}
    if(s+1<end&&(*s=='e'||*s=='E')&&((s[1]>='0'&&s[1]<='9')||(s+2<end&&(s[1]=='-'||s[1]=='+')&&s[2]>='0'&&s[2]<='9'))){int neg=0,e=0;s++;if(*s=='-'||*s=='+')neg=*s++=='-';while(s<end&&*s>='0'&&*s<='9'){if(e<99)e=e*10+(*s-'0');s++;}v*=pow(10,neg?-e:e);}
    *p=s;*out=(float)(v*sign);return 1;
}
static int flag(const char **p,const char *end,int *out){
    const char *s=*p;while(s<end&&(*s==' '||*s==','||*s=='\n'||*s=='\t'||*s=='\r'))s++;
    if(s>=end||(*s!='0'&&*s!='1'))return 0;
    *out=*s-'0';*p=s+1;return 1;
}
int web_path_parse(web_path_t *o,const char *s,size_t n){
    const char *p=s,*end=s+n;char c=0,last=0;float cx=0,cy=0;
    while(p<end){
        while(p<end&&(*p==' '||*p==','||*p=='\n'||*p=='\t'||*p=='\r'))p++;
        if(p>=end)break;
        if((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z'))c=*p++;else if(!c||c=='z'||c=='Z')return 0;
        int rel=c>='a';char k=rel?(char)(c-32):c;float v[7];float bx=rel?o->x:0,by=rel?o->y:0;
#define GET(n) for(int i=0;i<(n);i++)if(!number(&p,end,&v[i]))return 0
        switch(k){
        case 'Z':web_path_close(o);last=k;c=c=='z'?'z':'Z';continue;
        case 'M':GET(2);web_path_move(o,bx+v[0],by+v[1]);c=rel?'l':'L';break;
        case 'L':GET(2);web_path_line(o,bx+v[0],by+v[1]);break;
        case 'H':GET(1);web_path_line(o,bx+v[0],o->y);break;
        case 'V':GET(1);web_path_line(o,o->x,by+v[0]);break;
        case 'C':GET(6);cx=bx+v[2];cy=by+v[3];web_path_cubic(o,bx+v[0],by+v[1],cx,cy,bx+v[4],by+v[5]);break;
        case 'S':{GET(4);float x1=last=='C'||last=='S'?2*o->x-cx:o->x,y1=last=='C'||last=='S'?2*o->y-cy:o->y;cx=bx+v[0];cy=by+v[1];web_path_cubic(o,x1,y1,cx,cy,bx+v[2],by+v[3]);break;}
        case 'Q':GET(4);cx=bx+v[0];cy=by+v[1];web_path_quad(o,cx,cy,bx+v[2],by+v[3]);break;
        case 'T':GET(2);if(last=='Q'||last=='T'){cx=2*o->x-cx;cy=2*o->y-cy;}else{cx=o->x;cy=o->y;}web_path_quad(o,cx,cy,bx+v[0],by+v[1]);break;
        case 'A':{int large,sweep;GET(3);if(!flag(&p,end,&large)||!flag(&p,end,&sweep)||!number(&p,end,&v[3])||!number(&p,end,&v[4]))return 0;web_path_arc_to(o,v[0],v[1],(float)(v[2]*PI/180),large,sweep,bx+v[3],by+v[4]);break;}
        default:return 0;
        }
#undef GET
        last=k;
    }
    return !o->failed;
}
