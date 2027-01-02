/* Runs the code of shaders on GL_LANES lanes at once. Values of lanes that
 * don't take part are computed too, nobody sees them; only what stays
 * (MOVM, STOREX) looks at the mask. Interface: shader.h. */
#include "shader.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define EACH for(int l=0;l<GL_LANES;l++)
typedef struct { uint8_t kind; uint32_t saved[GL_LANES],gone[GL_LANES],waiting[GL_LANES]; unsigned turns; } frame_t; /* gone: of an if: where the condition holds; of a loop: those that left it; of a call: those that returned */
enum { F_IF, F_LOOP, F_CALL };

static inline float floor_(float x){float t=(float)(int32_t)(x>2e9f||x<-2e9f?0:x);t-=t>x;return x>8388608.f||x<-8388608.f||x!=x?x:t;}
static inline float sine(float x,float add){ /* add: quarters of a turn */
    float q=floor_(x*0.636619772f+0.5f),r=x-q*1.5703125f;r-=q*4.83751296997e-4f;r-=q*7.5495336e-8f;
    float z=q+add,m=z-4*floor_(z*0.25f),s=r*r,a=r+r*s*(-1.6666654611e-1f+s*(8.3321608736e-3f-s*1.9515295891e-4f)),b=1-0.5f*s+s*s*(4.166664568e-2f+s*(-1.388731625e-3f+s*2.443315712e-5f));
    float v=m==1||m==3?b:a;return m>=2?-v:v;
}
static inline float log2_(float x){
    union { float f; int32_t i; } u={x};int32_t e=(u.i>>23)-127;u.i=(u.i&0x7fffff)|0x3f800000;float m=u.f,k=(float)e;k+=m>1.41421356f;m=m>1.41421356f?m*0.5f:m;
    float f=m-1,s=f/(2+f),z=s*s,r=2.88539115f*s+s*z*(0.961811f+z*(0.5767868f+z*(0.42345f+z*0.3f)));r=k+r;
    return x>0?(x>3.4e38f?x:r):x==0?-INFINITY:NAN;
}
static inline float exp2_(float x){
    float c=x<-126.99f?-126.99f:x>128?128:x,f=floor_(c+0.5f),r=c-f;f=c>=128?127:f;
    float p=1+r*(0.693147182f+r*(0.240226462f+r*(0.0555032194f+r*(0.00961817801f+r*(0.00133987645f+r*0.000154697f)))));
    union { int32_t i; float f; } u={.i=((int32_t)f+127)<<23};return x>=128?INFINITY:x<-126.99f?0:x!=x?x:p*u.f;
}
static inline float pow_(float x,float y){return y==0?1:x==0?(y>0?0:INFINITY):exp2_(y*log2_(x));}
static inline float near(float x){float r=floor_(x+0.5f);return r-x==0.5f&&floor_(r*0.5f)*2!=r?r-1:r;}
static inline int32_t to_int(float x){return x>=2147483648.f?INT32_MAX:x<-2147483648.f||x!=x?INT32_MIN:(int32_t)x;}
static inline uint32_t to_uint(float x){return x>=4294967296.f?UINT32_MAX:x!=x?0:x<0?(uint32_t)to_int(x):x<2147483648.f?(uint32_t)(int32_t)x:(uint32_t)(int32_t)(x-2147483648.f)+2147483648u;}
static uint32_t half_of(float f){
    union { float f; uint32_t u; } v={f};uint32_t s=v.u>>16&0x8000,m=v.u&0x7fffff;int e=(int)(v.u>>23&255)-112;if((v.u>>23&255)==255)return s|0x7c00|(m?0x200:0);
    if(e>=31)return s|0x7c00;
    if(e<=0){if(e<-10)return s;m|=0x800000;int k=14-e;uint32_t h=m>>k;if(m>>(k-1)&1)h++;return s|h;}
    uint32_t h=s|(uint32_t)e<<10|m>>13;if(m&0x1000)h++;return h;
}
static float half_to(uint32_t h){int e=(int)(h>>10&31);float m=(float)(h&1023),v=e==31?(m!=0?NAN:INFINITY):e?ldexpf(1024+m,e-25):ldexpf(m,-24);return h&0x8000?-v:v;}
static void pack(gl_lane_t *d,const gl_lane_t *a,int kind){
    EACH{
        float x=a[0].f[l],y=kind&1?0:a[1].f[l];uint32_t u=a[0].u[l];
#define UNIT(v,lo) (v>1?1:v>lo?v:lo)
        switch(kind){
        case 0:d->u[l]=((uint32_t)(int32_t)rintf(UNIT(x,-1)*32767)&65535)|(uint32_t)(int32_t)rintf(UNIT(y,-1)*32767)<<16;break;
        case 1:{float p=(float)(int16_t)(u&65535)/32767,q=(float)(int16_t)(u>>16)/32767;d[0].f[l]=UNIT(p,-1);d[1].f[l]=UNIT(q,-1);break;}
        case 2:d->u[l]=(uint32_t)rintf(UNIT(x,0)*65535)|(uint32_t)rintf(UNIT(y,0)*65535)<<16;break;
        case 3:d[0].f[l]=(float)(u&65535)/65535;d[1].f[l]=(float)(u>>16)/65535;break;
        case 4:d->u[l]=half_of(x)|half_of(y)<<16;break;
        default:d[0].f[l]=half_to(u&65535);d[1].f[l]=half_to(u>>16);
        }
    }
}
#define A(c_,r_) a[(c_)*n+(r_)].f[l]
static void determinant(gl_lane_t *d,const gl_lane_t *a,int n){
    EACH{
        if(n==2)d->f[l]=A(0,0)*A(1,1)-A(1,0)*A(0,1);
        else if(n==3)d->f[l]=A(0,0)*(A(1,1)*A(2,2)-A(2,1)*A(1,2))-A(1,0)*(A(0,1)*A(2,2)-A(2,1)*A(0,2))+A(2,0)*(A(0,1)*A(1,2)-A(1,1)*A(0,2));
        else{float p=A(2,2)*A(3,3)-A(3,2)*A(2,3),q=A(2,1)*A(3,3)-A(3,1)*A(2,3),r=A(2,1)*A(3,2)-A(3,1)*A(2,2),s=A(2,0)*A(3,3)-A(3,0)*A(2,3),t=A(2,0)*A(3,2)-A(3,0)*A(2,2),u=A(2,0)*A(3,1)-A(3,0)*A(2,1);
            d->f[l]=A(0,0)*(A(1,1)*p-A(1,2)*q+A(1,3)*r)-A(0,1)*(A(1,0)*p-A(1,2)*s+A(1,3)*t)+A(0,2)*(A(1,0)*q-A(1,1)*s+A(1,3)*u)-A(0,3)*(A(1,0)*r-A(1,1)*t+A(1,2)*u);}
    }
}
static void inverse(gl_lane_t *d,const gl_lane_t *a,int n){
    EACH{
        double m[4][8]={{0}};for(int r=0;r<n;r++)for(int c=0;c<n;c++){m[r][c]=(double)A(c,r);m[r][n+c]=r==c;}
        for(int c=0;c<n;c++){
            int p=c;for(int r=c+1;r<n;r++)if(fabs(m[r][c])>fabs(m[p][c]))p=r;
            for(int k=0;k<2*n;k++){double t=m[c][k];m[c][k]=m[p][k];m[p][k]=t;}
            double v=1/m[c][c];for(int k=0;k<2*n;k++)m[c][k]*=v;
            for(int r=0;r<n;r++)if(r!=c){double w=m[r][c];for(int k=0;k<2*n;k++)m[r][k]-=w*m[c][k];}
        }
        for(int r=0;r<n;r++)for(int c=0;c<n;c++)d[c*n+r].f[l]=(float)m[r][n+c];
    }
}
#undef A
static int any(const uint32_t *m){uint32_t v=0;EACH v|=m[l];return v!=0;}
static frame_t *push(gl_run_t *t,size_t *n,int kind,const uint32_t *m){
    if(*n==t->stack_room){size_t r=*n?*n*2:16;void *v=realloc(t->stack,r*sizeof(frame_t));if(!v)return NULL;t->stack=v;t->stack_room=r;}
    frame_t *f=(frame_t *)t->stack+(*n)++;f->kind=(uint8_t)kind;f->turns=0;memcpy(f->saved,m,sizeof(f->saved));memset(f->gone,0,sizeof(f->gone));memset(f->waiting,0,sizeof(f->waiting));return f;
}
void gl_run(const gl_ins_t *code,gl_run_t *t){
    gl_lane_t *const r=t->r;uint32_t m[GL_LANES],dead[GL_LANES]={0};memcpy(m,t->alive,sizeof(m));size_t deep=0;const gl_ins_t *i=code;
#define PA const gl_lane_t *a=r+i->a;int sa=!(i->flat&1)
#define PB const gl_lane_t *b=r+i->b;int sb=!(i->flat&2)
#define PC const gl_lane_t *c=r+i->c;int sc=!(i->flat&4)
#define ONE(op,out,in,expr) case op:{PA;gl_lane_t *d=r+i->d;for(int k=i->n;k--;d++,a+=sa)EACH{__typeof__(a->in[0]) x=a->in[l];d->out[l]=(expr);}break;}
#define TWO(op,out,in,expr) case op:{PA;PB;gl_lane_t *d=r+i->d;for(int k=i->n;k--;d++,a+=sa,b+=sb)EACH{__typeof__(a->in[0]) x=a->in[l],y=b->in[l];d->out[l]=(expr);}break;}
#define THREE(op,expr) case op:{PA;PB;PC;gl_lane_t *d=r+i->d;for(int k=i->n;k--;d++,a+=sa,b+=sb,c+=sc)EACH{float x=a->f[l],y=b->f[l],z=c->f[l];d->f[l]=(expr);}break;}
#define T(x) ((x)?~0u:0u)
    for(;;i++)switch(i->op){
    case GL_MOV:{PA;gl_lane_t *d=r+i->d;if(sa)memcpy(d,a,(size_t)i->n*sizeof(*d));else for(int k=0;k<i->n;k++)d[k]=*a;break;}
    case GL_MOVM:{PA;gl_lane_t *d=r+i->d;for(int k=i->n;k--;d++,a+=sa)EACH d->u[l]=(a->u[l]&m[l])|(d->u[l]&~m[l]);break;}
    case GL_LOADX:{PA;PB;(void)sa;(void)sb;gl_lane_t *d=r+i->d;int32_t at[GL_LANES];EACH at[l]=b->i[l]<0?0:b->i[l]>i->x?i->x:b->i[l];for(int k=0;k<i->n;k++)EACH d[k].u[l]=a[k+at[l]].u[l];break;}
    case GL_STOREX:{PA;PC;(void)sa;(void)sc;gl_lane_t *d=r+i->d;EACH if(m[l]){int at=c->i[l]<0?0:c->i[l]>i->x?i->x:c->i[l];for(int k=0;k<i->n;k++)d[k+at].u[l]=a[k].u[l];}break;}
    TWO(GL_ADD,f,f,x+y) TWO(GL_SUB,f,f,x-y) TWO(GL_MUL,f,f,x*y) TWO(GL_DIV,f,f,x/y) TWO(GL_MOD,f,f,x-y*floor_(x/y)) TWO(GL_MIN,f,f,y<x?y:x) TWO(GL_MAX,f,f,x<y?y:x) TWO(GL_POW,f,f,pow_(x,y)) TWO(GL_ATAN2,f,f,atan2f(x,y)) TWO(GL_STEP,f,f,y<x?0:1)
    THREE(GL_MAD,x*y+z) THREE(GL_CLAMP,(x<y?y:x)>z?z:(x<y?y:x)) THREE(GL_MIX,x+(y-x)*z)
    case GL_SMOOTH:{PA;PB;PC;gl_lane_t *d=r+i->d;for(int k=i->n;k--;d++,a+=sa,b+=sb,c+=sc)EACH{float q=(c->f[l]-a->f[l])/(b->f[l]-a->f[l]);q=q<0?0:q>1?1:q;d->f[l]=q*q*(3-2*q);}break;}
    ONE(GL_NEG,f,f,-x) ONE(GL_ABS,f,f,x<0?-x:x+0) ONE(GL_SIGN,f,f,(float)(x>0)-(float)(x<0)) ONE(GL_FLOOR,f,f,floor_(x)) ONE(GL_CEIL,f,f,-floor_(-x)) ONE(GL_TRUNC,f,f,x<0?-floor_(-x):floor_(x)) ONE(GL_ROUND,f,f,near(x)) ONE(GL_FRACT,f,f,x-floor_(x))
    ONE(GL_SQRT,f,f,__builtin_sqrtf(x)) ONE(GL_RSQRT,f,f,1/__builtin_sqrtf(x)) ONE(GL_SIN,f,f,sine(x,0)) ONE(GL_COS,f,f,sine(x,1)) ONE(GL_TAN,f,f,sine(x,0)/sine(x,1)) ONE(GL_ASIN,f,f,asinf(x)) ONE(GL_ACOS,f,f,acosf(x)) ONE(GL_ATAN,f,f,atanf(x))
    ONE(GL_SINH,f,f,sinhf(x)) ONE(GL_COSH,f,f,coshf(x)) ONE(GL_TANH,f,f,tanhf(x)) ONE(GL_ASINH,f,f,asinhf(x)) ONE(GL_ACOSH,f,f,acoshf(x)) ONE(GL_ATANH,f,f,atanhf(x))
    ONE(GL_EXP,f,f,exp2_(x*1.44269504f)) ONE(GL_LOG,f,f,log2_(x)*0.693147181f) ONE(GL_EXP2,f,f,exp2_(x)) ONE(GL_LOG2,f,f,log2_(x))
    case GL_DOT:{PA;PB;float s[GL_LANES]={0};for(int k=i->n;k--;a+=sa,b+=sb)EACH s[l]+=a->f[l]*b->f[l];memcpy(r+i->d,s,sizeof(s));break;}
    case GL_LENGTH:{PA;float s[GL_LANES]={0};for(int k=i->n;k--;a+=sa)EACH s[l]+=a->f[l]*a->f[l];EACH r[i->d].f[l]=__builtin_sqrtf(s[l]);break;}
    case GL_NORMALIZE:{PA;float s[GL_LANES]={0};for(int k=0;k<i->n;k++)EACH s[l]+=a[k*sa].f[l]*a[k*sa].f[l];EACH s[l]=s[l]>0?1/__builtin_sqrtf(s[l]):0;for(int k=0;k<i->n;k++)EACH r[i->d+k].f[l]=a[k*sa].f[l]*s[l];break;}
    case GL_CROSS:{const gl_lane_t *a=r+i->a,*b=r+i->b;gl_lane_t *d=r+i->d;EACH{float x=a[1].f[l]*b[2].f[l]-a[2].f[l]*b[1].f[l],y=a[2].f[l]*b[0].f[l]-a[0].f[l]*b[2].f[l],z=a[0].f[l]*b[1].f[l]-a[1].f[l]*b[0].f[l];d[0].f[l]=x;d[1].f[l]=y;d[2].f[l]=z;}break;}
    case GL_MATMUL:{
        int cols=i->x&15,rows=i->x>>4&15,mid=i->x>>8&15;const gl_lane_t *a=r+i->a,*b=r+i->b;gl_lane_t *d=r+i->d;
        for(int q=0;q<cols;q++)for(int w=0;w<rows;w++,d++){const gl_lane_t *x=a+w,*y=b+q*mid;EACH d->f[l]=x->f[l]*y->f[l];for(int k=1;k<mid;k++){const gl_lane_t *u=x+k*rows,*v=y+k;EACH d->f[l]+=u->f[l]*v->f[l];}}
        break;}
    case GL_DET:determinant(r+i->d,r+i->a,i->x);break;
    case GL_INVERSE:inverse(r+i->d,r+i->a,i->x);break;
    TWO(GL_LT,u,f,T(x<y)) TWO(GL_LE,u,f,T(x<=y)) TWO(GL_EQ,u,f,T(x==y)) TWO(GL_NE,u,f,T(x!=y)) TWO(GL_ILT,u,i,T(x<y)) TWO(GL_ILE,u,i,T(x<=y)) TWO(GL_IEQ,u,i,T(x==y)) TWO(GL_INE,u,i,T(x!=y)) TWO(GL_ULT,u,u,T(x<y)) TWO(GL_ULE,u,u,T(x<=y))
    case GL_ANY:{PA;uint32_t s[GL_LANES]={0};for(int k=i->n;k--;a+=sa)EACH s[l]|=a->u[l];memcpy(r+i->d,s,sizeof(s));break;}
    case GL_ALL:{PA;uint32_t s[GL_LANES];memset(s,255,sizeof(s));for(int k=i->n;k--;a+=sa)EACH s[l]&=a->u[l];memcpy(r+i->d,s,sizeof(s));break;}
    ONE(GL_ISNAN,u,f,T(x!=x)) ONE(GL_ISINF,u,f,T(x==INFINITY||x==-INFINITY))
    TWO(GL_IADD,u,u,x+y) TWO(GL_ISUB,u,u,x-y) TWO(GL_IMUL,u,u,x*y) TWO(GL_IDIV,i,i,y==0?0:y==-1?(int32_t)-(uint32_t)x:x/y) TWO(GL_IMOD,i,i,y==0||y==-1?0:x%y) TWO(GL_UDIV,u,u,y?x/y:~0u) TWO(GL_UMOD,u,u,y?x%y:x)
    ONE(GL_INEG,u,u,-x) ONE(GL_IABS,i,i,x<0?(int32_t)-(uint32_t)x:x) ONE(GL_ISIGN,i,i,(x>0)-(x<0)) TWO(GL_IMIN,i,i,x<y?x:y) TWO(GL_IMAX,i,i,x>y?x:y) TWO(GL_UMIN,u,u,x<y?x:y) TWO(GL_UMAX,u,u,x>y?x:y)
    TWO(GL_AND,u,u,x&y) TWO(GL_OR,u,u,x|y) TWO(GL_XOR,u,u,x^y) ONE(GL_NOT,u,u,~x) TWO(GL_SHL,u,u,x<<(y&31)) TWO(GL_SHR,i,i,x>>(y&31)) TWO(GL_USHR,u,u,x>>(y&31))
    ONE(GL_F2I,i,f,to_int(x)) ONE(GL_F2U,u,f,to_uint(x)) ONE(GL_I2F,f,i,(float)x) ONE(GL_U2F,f,u,(float)x) ONE(GL_B2F,f,u,x?1:0) ONE(GL_B2I,u,u,x&1) ONE(GL_F2B,u,f,T(x!=0)) ONE(GL_I2B,u,u,T(x!=0))
    case GL_SELECT:{PA;PB;PC;gl_lane_t *d=r+i->d;for(int k=i->n;k--;d++,a+=sa,b+=sb,c+=sc)EACH d->u[l]=(a->u[l]&c->u[l])|(b->u[l]&~c->u[l]);break;}
    case GL_DDX:{PA;gl_lane_t *d=r+i->d;for(int k=i->n;k--;d++,a+=sa)for(int l=0;l<GL_LANES;l+=2){float v=a->f[l+1]-a->f[l];d->f[l]=d->f[l+1]=v;}break;}
    case GL_DDY:{PA;gl_lane_t *d=r+i->d;for(int k=i->n;k--;d++,a+=sa)for(int y=0;y<GL_LANES;y+=16)for(int l=y;l<y+8;l++){float v=a->f[l+8]-a->f[l];d->f[l]=d->f[l+8]=v;}break;}
    case GL_TEX:gl_sample(t->units,i,t);break;
    case GL_TEXSIZE:gl_sample_size(t->units,i,t);break;
    case GL_PACK:{gl_lane_t d[2];pack(d,r+i->a,i->x);memcpy(r+i->d,d,(size_t)(i->x&1?2:1)*sizeof(*d));break;}
    case GL_IF:{
        frame_t *f=push(t,&deep,F_IF,m);if(!f)return;
        const uint32_t *a=r[i->a].u;EACH{f->gone[l]=a[l];m[l]&=a[l];}
        if(!any(m))i=code+i->x-1;
        break;}
    case GL_ELSE:{const frame_t *f=(frame_t *)t->stack+deep-1;EACH m[l]=f->saved[l]&~f->gone[l]&~dead[l];if(!any(m))i=code+i->x-1;break;}
    case GL_END:{const frame_t *f=(frame_t *)t->stack+--deep;EACH m[l]=f->saved[l]&~dead[l];break;}
    case GL_LOOP:if(!push(t,&deep,F_LOOP,m))return;
        break;
    case GL_BREAKIF:{frame_t *f=(frame_t *)t->stack+deep-1;const uint32_t *a=r[i->a].u;EACH{uint32_t q=m[l]&~a[l];f->gone[l]|=q;dead[l]|=q;m[l]&=a[l];}if(!any(m))i=code+i->x-1;break;}
    case GL_BREAK:case GL_CONTINUE:{
        frame_t *f=(frame_t *)t->stack+deep-1;int skip=i->op==GL_CONTINUE?i->x:0;while(f->kind!=F_LOOP||skip--)f--;
        uint32_t *q=i->op==GL_BREAK?f->gone:f->waiting;EACH{q[l]|=m[l];dead[l]|=m[l];m[l]=0;}break;}
    case GL_NEXT:{frame_t *f=(frame_t *)t->stack+deep-1;EACH{dead[l]&=~f->waiting[l];f->waiting[l]=0;m[l]=f->saved[l]&~dead[l];}break;}
    case GL_AGAIN:{
        frame_t *f=(frame_t *)t->stack+deep-1;if(i->x>=0&&any(m)&&++f->turns<1u<<20){i=code+i->x-1;break;}
        EACH{dead[l]&=~f->gone[l];m[l]=f->saved[l]&~dead[l];}deep--;break;}
    case GL_CALL:if(!push(t,&deep,F_CALL,m))return;
        break;
    case GL_RETURN:{frame_t *f=(frame_t *)t->stack+deep-1;while(f->kind!=F_CALL)f--;EACH{f->gone[l]|=m[l];dead[l]|=m[l];m[l]=0;}break;}
    case GL_CALLED:{frame_t *f=(frame_t *)t->stack+--deep;EACH{dead[l]&=~f->gone[l];m[l]=f->saved[l]&~dead[l];}break;}
    case GL_DISCARD:EACH{t->alive[l]&=~m[l];dead[l]|=m[l];m[l]=0;}
        if(!any(t->alive))return;
        break;
    case GL_STOP:return;
    default:break;
    }
}
