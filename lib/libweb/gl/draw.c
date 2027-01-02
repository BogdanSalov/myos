/* Drawing of WebGL: vertices through their shader, clipping, triangles in
 * blocks of 8 x 4 pixels through the other one, tests and blending. Rows
 * are shared among threads in bands. Interface: gl.h. */
#include "gl.h"
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define EACH for(int l=0;l<GL_LANES;l++)
#define HEAD 8 /* of a vertex: x y z w, the size of a point, x y z on the picture; then the varyings */
#define SUB 256 /* steps in a pixel */
enum { MOST=8, BAND=16 };
/* ---- threads ---- */
struct gl_pool {
    pthread_t id[MOST]; int count,waiting,end; unsigned turn; pthread_mutex_t lock; pthread_cond_t go,done; void (*work)(void *,int); void *ctx;
    struct { gl_lane_t *r; size_t room; void *stack; size_t stack_room; } own[MOST+1]; /* registers; the last one: for vertices */
};
typedef struct { gl_pool_t *p; int index; } thread_t;
static void *helper(void *v){
    thread_t t=*(thread_t *)v;free(v);gl_pool_t *p=t.p;unsigned seen=0;
    pthread_mutex_lock(&p->lock);
    for(;;){
        while(p->turn==seen&&!p->end)pthread_cond_wait(&p->go,&p->lock);
        if(p->end)break;
        seen=p->turn;pthread_mutex_unlock(&p->lock);p->work(p->ctx,t.index);pthread_mutex_lock(&p->lock);if(!--p->waiting)pthread_cond_signal(&p->done);
    }
    pthread_mutex_unlock(&p->lock);return NULL;
}
static gl_pool_t *pool_of(web_gl_t *g){
    if(g->pool)return g->pool;
    gl_pool_t *p=calloc(1,sizeof(*p));if(!p)return NULL;
    pthread_mutex_init(&p->lock,NULL);pthread_cond_init(&p->go,NULL);pthread_cond_init(&p->done,NULL);long n=sysconf(_SC_NPROCESSORS_ONLN);int want=n>MOST?MOST:n<1?1:(int)n;p->count=1;
    for(int i=1;i<want;i++){thread_t *t=malloc(sizeof(*t));if(!t)break;*t=(thread_t){p,i};if(pthread_create(&p->id[i],NULL,helper,t)){free(t);break;}p->count++;}
    return g->pool=p;
}
void gl_pool_free(gl_pool_t *p){
    if(!p)return;
    pthread_mutex_lock(&p->lock);p->end=1;pthread_cond_broadcast(&p->go);pthread_mutex_unlock(&p->lock);for(int i=1;i<p->count;i++)pthread_join(p->id[i],NULL);
    for(int i=0;i<=MOST;i++){free(p->own[i].r);free(p->own[i].stack);}
    pthread_mutex_destroy(&p->lock);pthread_cond_destroy(&p->go);pthread_cond_destroy(&p->done);free(p);
}
static void together(gl_pool_t *p,void (*work)(void *,int),void *ctx){
    if(p->count>1){pthread_mutex_lock(&p->lock);p->work=work;p->ctx=ctx;p->waiting=p->count-1;p->turn++;pthread_cond_broadcast(&p->go);pthread_mutex_unlock(&p->lock);}
    work(ctx,0);
    if(p->count>1){pthread_mutex_lock(&p->lock);while(p->waiting)pthread_cond_wait(&p->done,&p->lock);pthread_mutex_unlock(&p->lock);}
}
/* ---- a drawing ---- */
typedef struct { uint32_t v[3],flat; int x0,y0,x1,y1; uint8_t front; int32_t point; } tri_t; /* point: its vertex, -1: none */
typedef struct {
    web_gl_t *g; gl_program_t *p; gl_pool_t *pool; gl_sampler_view_t units[128]; float *v; size_t stride,count,room; tri_t *t; size_t tri_count,tri_room; int failed;
    gl_target_t color[8],depth,stencil; int colors,has_depth,has_stencil,cut[4],threads,offset; uint64_t passed[MOST];
} draw_t;
static gl_lane_t *registers(draw_t *d,int who,const gl_shader_t *s,int pixel){
    gl_pool_t *o=d->pool;if(o->own[who].room<(size_t)s->regs+1){void *q=NULL;free(o->own[who].r);o->own[who].r=NULL;o->own[who].room=0;if(posix_memalign(&q,64,((size_t)s->regs+1)*sizeof(gl_lane_t)))return NULL;o->own[who].r=q;o->own[who].room=(size_t)s->regs+1;}
    gl_lane_t *r=o->own[who].r;memset(r,0,(size_t)(s->regs-s->consts)*sizeof(*r));memcpy(r+s->regs-s->consts,s->values,(size_t)s->consts*sizeof(*r));
    for(int i=0;i<d->p->uniform_count;i++){
        const gl_uniform_t *u=&d->p->uniforms[i];int at=pixel?u->pixel:u->vertex,n=u->size*u->parts;if(at<0)continue;
        if(u->block<0){const uint32_t *v=d->p->values+u->offset;for(int k=0;k<n;k++)EACH r[at+k].u[l]=v[k];continue;}
        int bind=d->p->blocks[u->block].binding;const gl_buffer_t *b=bind<24?gl_of(&d->g->buffers,d->g->uniform_at[bind].buffer):NULL;if(!b)continue;
        size_t from=d->g->uniform_at[bind].offset+(size_t)u->offset;
        for(int q=0;q<u->size;q++)for(int k=0;k<u->parts;k++){
            size_t w=from+(size_t)(q*u->stride)+(size_t)(u->step?k/u->type.rows*u->step+k%u->type.rows*4:k*4);uint32_t v=0;if(w+4<=b->size)memcpy(&v,b->data+w,4);
            if(u->type.base==GL_T_BOOL)v=v?~0u:0;
            EACH r[at+q*u->parts+k].u[l]=v;
        }
    }
    return r;
}
static float half_to(uint32_t h){int e=(int)(h>>10&31);float m=(float)(h&1023),v=e==31?(m!=0?NAN:INFINITY):e?ldexpf(1024+m,e-25):ldexpf(m,-24);return h&0x8000?-v:v;}
static int bytes_of(uint32_t type){return type==0x1400||type==0x1401?1:type==0x1402||type==0x1403||type==0x140b?2:4;}
static void attribute(const draw_t *d,const gl_attribute_t *a,int at,const uint32_t *index,int n,gl_lane_t *o,int parts){
    const web_gl_t *g=d->g;
    if(!a->on){for(int k=0;k<parts;k++)EACH o[k].f[l]=g->attribute[at][k];return;}
    const gl_buffer_t *b=gl_of(&g->buffers,a->buffer);int size=bytes_of(a->type),packed=a->type==0x8d9f||a->type==0x8368;size_t step=a->stride?(size_t)a->stride:(size_t)(packed?4:size*a->size);
    for(int l=0;l<n;l++){
        size_t w=a->offset+index[l]*step;if(!b||w+(size_t)(packed?4:size*a->size)>b->size){for(int k=0;k<parts;k++)o[k].u[l]=0;continue;}
        const uint8_t *s=b->data+w;
        if(a->type==0x1406&&!a->whole){int k=0;for(;k<a->size&&k<parts;k++)memcpy(&o[k].f[l],s+4*k,4);for(;k<parts;k++)o[k].f[l]=k==3;continue;}
        if(packed){uint32_t u;memcpy(&u,s,4);for(int k=0;k<parts;k++){int bits=k==3?2:10;float v;if(a->type==0x8d9f){int32_t q=(int32_t)(u<<(k==3?0:22-10*k))>>(32-bits);v=(float)q;if(a->normal)v=fmaxf(-1,v/(float)((1<<(bits-1))-1));}else{uint32_t q=u>>(10*k)&((1u<<bits)-1);v=(float)q;if(a->normal)v/=(float)((1<<bits)-1);}o[k].f[l]=v;}continue;}
        for(int k=0;k<parts;k++){
            if(k>=a->size){if(a->whole)o[k].u[l]=k==3;else o[k].f[l]=k==3;continue;}
            int64_t v=0;float most=1;switch(a->type){case 0x1400:v=(int8_t)s[k];most=127;break;case 0x1401:v=s[k];most=255;break;case 0x1402:{int16_t q;memcpy(&q,s+2*k,2);v=q;most=32767;break;}case 0x1403:{uint16_t q;memcpy(&q,s+2*k,2);v=q;most=65535;break;}
            case 0x1404:{int32_t q;memcpy(&q,s+4*k,4);v=q;most=2147483647.f;break;}case 0x1405:{uint32_t q;memcpy(&q,s+4*k,4);v=q;most=4294967295.f;break;}case 0x140b:{uint16_t q;memcpy(&q,s+2*k,2);o[k].f[l]=half_to(q);continue;}default:{float q;memcpy(&q,s+4*k,4);o[k].f[l]=q;continue;}}
            if(a->whole)o[k].i[l]=(int32_t)v;else o[k].f[l]=a->normal?fmaxf(-1,(float)v/most):(float)v;
        }
    }
}
static void placed(const draw_t *d,float *v){ /* on the picture */
    const web_gl_t *g=d->g;if(v[3]<=0){v[5]=v[6]=v[7]=0;return;}
    float k=1/v[3];v[5]=(float)g->view[0]+(v[0]*k+1)*0.5f*(float)g->view[2];v[6]=(float)g->view[1]+(v[1]*k+1)*0.5f*(float)g->view[3];v[7]=g->near+(v[2]*k+1)*0.5f*(g->far-g->near);
}
static float *more(draw_t *d,size_t n){if(WEB_GROW(d->v,d->room,(d->count+n)*d->stride)){d->failed=1;return NULL;}float *o=d->v+d->count*d->stride;d->count+=n;return o;}
static int vertices(draw_t *d,const uint32_t *index,size_t n,int instance,const gl_array_t *a){ /* index: of every vertex to be made */
    const gl_shader_t *s=d->p->vs;gl_pool_t *o=d->pool;gl_lane_t *r=o->own[MOST].r;gl_run_t run={.r=r,.units=d->units,.stack=o->own[MOST].stack,.stack_room=o->own[MOST].stack_room};
    float *v=more(d,n);if(!v)return 0;
    for(size_t at=0;at<n;at+=GL_LANES){
        int k=n-at>GL_LANES?GL_LANES:(int)(n-at);
        for(int i=0;i<d->p->input_count;i++){
            const gl_input_t *q=&d->p->inputs[i];int cols=q->type.cols*(q->type.array>0?q->type.array:1);
            for(int c=0;c<cols;c++){const gl_attribute_t *w=&a->a[q->location+c];uint32_t same[GL_LANES];const uint32_t *x=index+at;if(w->divisor){for(int l=0;l<k;l++)same[l]=(uint32_t)instance/w->divisor;x=same;}attribute(d,w,q->location+c,x,k,r+q->reg+c*q->type.rows,q->type.rows);}
        }
        if(s->vertex_id>=0)for(int l=0;l<k;l++)r[s->vertex_id].i[l]=(int32_t)index[at+(size_t)l];
        if(s->instance_id>=0)EACH r[s->instance_id].i[l]=instance;
        EACH run.alive[l]=l<k?~0u:0;
        gl_run(s->code,&run);
        for(int l=0;l<k;l++,v+=d->stride){
            for(int c=0;c<4;c++)v[c]=s->position>=0?r[s->position+c].f[l]:0;
            v[4]=s->point_size>=0?r[s->point_size].f[l]:1;placed(d,v);float *w=v+HEAD;
            for(int i=0;i<d->p->link_count;i++){const gl_link_t *q=&d->p->links[i];for(int c=0;c<q->n;c++)*w++=r[q->from+c].f[l];}
            if(d->g->feeding)for(int i=0;i<d->p->capture_count;i++)for(int c=0;c<d->p->captures[i].n;c++)*w++=r[d->p->captures[i].reg+c].f[l];
        }
    }
    o->own[MOST].stack=run.stack;o->own[MOST].stack_room=run.stack_room;return 1;
}
static void add(draw_t *d,uint32_t a,uint32_t b,uint32_t c,uint32_t flat,int front,int32_t point){
    const float *v[3]={d->v+a*d->stride,d->v+b*d->stride,d->v+c*d->stride};float x0=INFINITY,y0=INFINITY,x1=-INFINITY,y1=-INFINITY;
    for(int i=0;i<3;i++){x0=fminf(x0,v[i][5]);x1=fmaxf(x1,v[i][5]);y0=fminf(y0,v[i][6]);y1=fmaxf(y1,v[i][6]);}
    if(!(x0>-1e6f&&y0>-1e6f&&x1<1e6f&&y1<1e6f))return;
    tri_t t={{a,b,c},flat,(int)floorf(x0),(int)floorf(y0),(int)ceilf(x1)+1,(int)ceilf(y1)+1,(uint8_t)front,point};
    if(t.x0<d->cut[0])t.x0=d->cut[0];
    if(t.y0<d->cut[1])t.y0=d->cut[1];
    if(t.x1>d->cut[2])t.x1=d->cut[2];
    if(t.y1>d->cut[3])t.y1=d->cut[3];
    if(t.x0>=t.x1||t.y0>=t.y1)return;
    if(WEB_GROW(d->t,d->tri_room,d->tri_count+1)){d->failed=1;return;}
    d->t[d->tri_count++]=t;
}
static void facing(draw_t *d,uint32_t a,uint32_t b,uint32_t c,uint32_t flat){
    const web_gl_t *g=d->g;const float *p=d->v+a*d->stride,*q=d->v+b*d->stride,*r=d->v+c*d->stride;float area=(q[5]-p[5])*(r[6]-p[6])-(r[5]-p[5])*(q[6]-p[6]);if(area==0||area!=area)return;
    int front=(area>0)==(g->front==0x901);if(g->cull&&(g->cull_face==0x408||(g->cull_face==0x404)==front))return;
    if(area>0)add(d,a,b,c,flat,front,-1);else add(d,a,c,b,flat,front,-1);
}
static float outside(const float *v,int plane,float gx,float gy){switch(plane){case 0:return v[3]-1e-6f;case 1:return v[3]+v[2];case 2:return v[3]-v[2];case 3:return gx*v[3]+v[0];case 4:return gx*v[3]-v[0];case 5:return gy*v[3]+v[1];default:return gy*v[3]-v[1];}}
static int between(draw_t *d,uint32_t a,uint32_t b,float t,uint32_t *o){
    float *n=more(d,1);if(!n)return 0;
    const float *p=d->v+a*d->stride,*q=d->v+b*d->stride;for(size_t i=0;i<d->stride;i++)n[i]=p[i]+(q[i]-p[i])*t;
    placed(d,n);*o=(uint32_t)(d->count-1);return 1;
}
static void guards(const draw_t *d,float *gx,float *gy){const web_gl_t *g=d->g;*gx=16000/((float)g->view[2]*0.5f+1);*gy=16000/((float)g->view[3]*0.5f+1);if(*gx<1)*gx=1;if(*gy<1)*gy=1;}
static void triangle(draw_t *d,uint32_t a,uint32_t b,uint32_t c){
    uint32_t p[12]={a,b,c},q[12];int n=3;float gx,gy;guards(d,&gx,&gy);
    for(int plane=0;plane<7&&n;plane++){
        float e[12];int out=0;for(int i=0;i<n;i++){e[i]=outside(d->v+p[i]*d->stride,plane,gx,gy);if(!(e[i]>=0))out++;}
        if(!out)continue;
        if(out==n)return;
        int m=0;for(int i=0;i<n;i++){int k=(i+1)%n;if(e[i]>=0)q[m++]=p[i];if((e[i]>=0)!=(e[k]>=0)){if(!between(d,p[i],p[k],e[i]/(e[i]-e[k]),&q[m]))return;m++;}}
        n=m;memcpy(p,q,sizeof(p));
    }
    for(int i=2;i<n;i++)facing(d,p[0],p[i-1],p[i],c);
}
static void line(draw_t *d,uint32_t a,uint32_t b){
    uint32_t flat=b;float gx,gy;guards(d,&gx,&gy);
    for(int plane=0;plane<7;plane++){float x=outside(d->v+a*d->stride,plane,gx,gy),y=outside(d->v+b*d->stride,plane,gx,gy);if(x<0&&y<0)return;if(x<0){if(!between(d,a,b,x/(x-y),&a))return;}else if(y<0&&!between(d,a,b,x/(x-y),&b))return;}
    float *o=more(d,4);if(!o)return;
    const float *p=d->v+a*d->stride,*q=d->v+b*d->stride;float w=d->g->line<1?0.5f:d->g->line*0.5f,dx=q[5]-p[5],dy=q[6]-p[6];int flat_=fabsf(dx)>=fabsf(dy);size_t s=d->stride;uint32_t k=(uint32_t)(d->count-4);
    for(int i=0;i<4;i++){memcpy(o+(size_t)i*s,i==0||i==3?p:q,s*sizeof(*o));o[(size_t)i*s+(flat_?6:5)]+=(i<2?-w:w);}
    float turn=flat_?dx:-dy;if(turn>=0){add(d,k,k+1,k+2,flat,1,-1);add(d,k,k+2,k+3,flat,1,-1);}else{add(d,k,k+2,k+1,flat,1,-1);add(d,k,k+3,k+2,flat,1,-1);}
}
static void dot(draw_t *d,uint32_t a){
    const float *p=d->v+a*d->stride;if(p[3]<=0||fabsf(p[2])>p[3]||fabsf(p[0])>p[3]*2||fabsf(p[1])>p[3]*2)return;
    float *o=more(d,4);if(!o)return;
    p=d->v+a*d->stride;float w=p[4]<1?0.5f:(p[4]>1024?1024:p[4])*0.5f;uint32_t k=(uint32_t)(d->count-4);
    for(int i=0;i<4;i++){memcpy(o+(size_t)i*d->stride,p,d->stride*sizeof(*o));o[(size_t)i*d->stride+5]+=i==1||i==2?w:-w;o[(size_t)i*d->stride+6]+=i>1?w:-w;}
    add(d,k,k+1,k+2,a,1,(int32_t)a);add(d,k,k+2,k+3,a,1,(int32_t)a);
}
/* ---- pixels ---- */
static int passes(uint32_t func,uint32_t a,uint32_t b){switch(func){case 0x200:return 0;case 0x201:return a<b;case 0x202:return a==b;case 0x203:return a<=b;case 0x204:return a>b;case 0x205:return a!=b;case 0x206:return a>=b;default:return 1;}}
static uint8_t changed(uint32_t op,uint8_t v,uint32_t ref){switch(op){case 0:return 0;case 0x1e01:return (uint8_t)ref;case 0x1e02:return v<255?v+1:255;case 0x1e03:return v?v-1:0;case 0x150a:return (uint8_t)~v;case 0x8507:return (uint8_t)(v+1);case 0x8508:return (uint8_t)(v-1);default:return v;}}
static int tests(draw_t *d,int bx,int by,uint32_t *m,const float *z,int front){ /* stencil and depth -> is anything left */
    const web_gl_t *g=d->g;uint32_t any=0;float *dz=d->has_depth?(float *)d->depth.image->px+(size_t)d->depth.layer*(size_t)d->depth.image->w*(size_t)d->depth.image->h:NULL;
    if(d->has_stencil){
        const gl_stencil_t *s=&g->stencil[!front];uint8_t *t=d->stencil.image->stencil+(size_t)d->stencil.layer*(size_t)d->stencil.image->w*(size_t)d->stencil.image->h;uint32_t ref=s->ref&255;
        EACH if(m[l]){
            size_t x=(size_t)(bx+(l&7)),y=(size_t)(by+(l>>3));uint8_t *v=t+y*(size_t)d->stencil.image->w+x;int ok=passes(s->func,ref&s->read,*v&s->read&255);uint32_t op=s->fail;
            if(ok){op=s->pass;if(dz){float *q=dz+y*(size_t)d->depth.image->w+x;int k=g->depth_func==0x207||(g->depth_func==0x201?z[l]<*q:g->depth_func==0x203?z[l]<=*q:g->depth_func==0x202?z[l]==*q:g->depth_func==0x204?z[l]>*q:g->depth_func==0x205?z[l]!=*q:g->depth_func==0x206?z[l]>=*q:0);if(!k){op=s->zfail;ok=0;}else if(g->depth_write)*q=z[l];}}
            *v=(uint8_t)((*v&~s->write)|(changed(op,*v,ref)&s->write));if(!ok)m[l]=0;any|=m[l];
        }
        return any!=0;
    }
    if(dz){
        int w=d->depth.image->w;
#define ROWS(test) for(int y=0;y<4;y++){float *q=dz+(size_t)(by+y)*(size_t)w+bx;for(int x=0;x<8;x++){int l=y*8+x;if(m[l]){if(test){if(g->depth_write)q[x]=z[l];}else m[l]=0;any|=m[l];}}}break
        switch(g->depth_func){case 0x200:ROWS(0);case 0x201:ROWS(z[l]<q[x]);case 0x202:ROWS(z[l]==q[x]);case 0x203:ROWS(z[l]<=q[x]);case 0x204:ROWS(z[l]>q[x]);case 0x205:ROWS(z[l]!=q[x]);case 0x206:ROWS(z[l]>=q[x]);default:ROWS(1);}
#undef ROWS
        return any!=0;
    }
    EACH any|=m[l];
    return any!=0;
}
static inline float factor(uint32_t f,int c,const float s[4],const float d[4],const float k[4]){
    switch(f){case 0:return 0;case 1:return 1;case 0x300:return s[c];case 0x301:return 1-s[c];case 0x302:return s[3];case 0x303:return 1-s[3];case 0x304:return d[3];case 0x305:return 1-d[3];case 0x306:return d[c];case 0x307:return 1-d[c];
    case 0x308:return c==3?1:s[3]<1-d[3]?s[3]:1-d[3];case 0x8001:return k[c];case 0x8002:return 1-k[c];case 0x8003:return k[3];case 0x8004:return 1-k[3];default:return 0;}
}
static inline float joined(uint32_t op,float s,float a,float d,float b){return op==0x8007?(s<d?s:d):op==0x8008?(s>d?s:d):op==0x800a?s*a-d*b:op==0x800b?d*b-s*a:s*a+d*b;}
/* 0..1 to a byte, halves go to the even one as in graphics cards. */
static inline uint8_t byte_of(float v){union { float f; uint32_t u; } k={(v>0?v<1?v:1:0)*255+12582912.f};return (uint8_t)k.u;}
static float srgb(float v){return v<=0.0031308f?v*12.92f:1.055f*powf(v,1/2.4f)-0.055f;}
static float linear(float v){return v<=0.04045f?v/12.92f:powf((v+0.055f)/1.055f,2.4f);}
static void merge(const web_gl_t *g,const gl_target_t *t,int bx,int by,const uint32_t *m,const gl_lane_t *c,int n){
    const gl_image_t *i=t->image;size_t layer=(size_t)t->layer*(size_t)i->w*(size_t)i->h;const gl_blend_t *b=&g->blend;uint8_t mask=(uint8_t)(g->color_mask&t->format->parts);
    if(t->format->kind==GL_KIND_BYTE){
        int over=b->on&&b->rgb==0x8006&&b->alpha==0x8006&&b->dst_rgb==0x303&&b->dst_alpha==0x303&&(b->src_rgb==1||b->src_rgb==0x302)&&b->src_alpha==1&&n==4&&!t->format->srgb;
        uint8_t out[GL_LANES][4];
        if(!b->on||over){
            for(int k=0;k<4;k++)if(k<n)EACH out[l][k]=byte_of(c[k].f[l]);else EACH out[l][k]=k==3?255:0;
            if(t->format->srgb)EACH if(m[l])for(int k=0;k<3&&k<n;k++){float v=c[k].f[l];out[l][k]=byte_of(srgb(v>0?v<1?v:1:0));}
        }
        EACH if(m[l]){
            uint8_t *p=(uint8_t *)i->px+(layer+(size_t)(by+(l>>3))*(size_t)i->w+(size_t)(bx+(l&7)))*4;
            if(over){
                float a=c[3].f[l];a=a>0?a<1?a:1:0;if(a==0&&b->src_rgb==0x302)continue;
                for(int k=0;k<3;k++){float v=c[k].f[l];v=v>0?v<1?v:1:0;out[l][k]=(uint8_t)(fminf(255,v*255*(b->src_rgb==1?1:a)+(float)p[k]*(1-a))+0.5f);}
                out[l][3]=(uint8_t)(a*255+(float)p[3]*(1-a)+0.5f);
            }else if(b->on){
                float s[4]={0,0,0,1},q[4],o[4];for(int k=0;k<n;k++){float v=c[k].f[l];s[k]=v>0?v<1?v:1:0;}
                for(int k=0;k<4;k++)q[k]=(float)p[k]/255;
                if(t->format->srgb)for(int k=0;k<3;k++)q[k]=linear(q[k]);
                for(int k=0;k<4;k++){float v=k<3?joined(b->rgb,s[k],factor(b->src_rgb,k,s,q,g->blend_color),q[k],factor(b->dst_rgb,k,s,q,g->blend_color)):joined(b->alpha,s[3],factor(b->src_alpha,3,s,q,g->blend_color),q[3],factor(b->dst_alpha,3,s,q,g->blend_color));o[k]=v>0?v<1?v:1:0;if(t->format->srgb&&k<3)o[k]=srgb(o[k]);out[l][k]=byte_of(o[k]);}
            }
            if(mask==15)memcpy(p,out[l],4);else for(int k=0;k<4;k++)if(mask>>k&1)p[k]=out[l][k];
        }
        return;
    }
    EACH if(m[l]){
        uint32_t *p=(uint32_t *)i->px+(layer+(size_t)(by+(l>>3))*(size_t)i->w+(size_t)(bx+(l&7)))*4;
        if(t->format->kind>GL_KIND_FLOAT){for(int k=0;k<4&&k<n;k++)if(mask>>k&1)p[k]=c[k].u[l];continue;}
        float s[4]={0,0,0,1},q[4];memcpy(q,p,16);for(int k=0;k<n;k++)s[k]=c[k].f[l];
        for(int k=0;k<4;k++)if(mask>>k&1){float v=!b->on?s[k]:k<3?joined(b->rgb,s[k],factor(b->src_rgb,k,s,q,g->blend_color),q[k],factor(b->dst_rgb,k,s,q,g->blend_color)):joined(b->alpha,s[3],factor(b->src_alpha,3,s,q,g->blend_color),q[3],factor(b->dst_alpha,3,s,q,g->blend_color));if(t->format->internal==0x8059){v=v>0?v<1?v:1:0;if(k==3)v=rintf(v*3)/3;}memcpy(p+k,&v,4);}
    }
}
typedef struct { float at,dx,dy; } plane_t;
static plane_t plane(const float *a,const float *b,const float *c,float x,float y,float z,float k){ /* a value with x, y, z at the three; k: 1/area */
    float x1=b[5]-a[5],y1=b[6]-a[6],x2=c[5]-a[5],y2=c[6]-a[6],u=y-x,v=z-x;plane_t p={x,(u*y2-v*y1)*k,(v*x1-u*x2)*k};return p;
}
static void raster(draw_t *d,const tri_t *t,int who,gl_run_t *run){
    const web_gl_t *g=d->g;const gl_shader_t *f=d->p->fs;const float *v[3]={d->v+t->v[0]*d->stride,d->v+t->v[1]*d->stride,d->v+t->v[2]*d->stride},*flat=d->v+t->flat*d->stride;gl_lane_t *r=run->r;
    int64_t x[3],y[3];for(int i=0;i<3;i++){x[i]=llrintf(v[i][5]*SUB);y[i]=llrintf(v[i][6]*SUB);}
    int64_t area2=(x[1]-x[0])*(y[2]-y[0])-(x[2]-x[0])*(y[1]-y[0]);if(area2<=0)return;
    float real=(v[1][5]-v[0][5])*(v[2][6]-v[0][6])-(v[2][5]-v[0][5])*(v[1][6]-v[0][6]);if(real<=0)return;
    float k=1/real,ox=v[0][5],oy=v[0][6];
    int64_t A[3],B[3],C[3];for(int i=0;i<3;i++){int j=(i+1)%3;A[i]=y[i]-y[j];B[i]=x[j]-x[i];C[i]=-(A[i]*x[i]+B[i]*y[i]);if(!(A[i]>0||(A[i]==0&&B[i]<0)))C[i]--;}
    plane_t z=plane(v[0],v[1],v[2],v[0][7],v[1][7],v[2][7],k),w=plane(v[0],v[1],v[2],1/v[0][3],1/v[1][3],1/v[2][3],k);
    if(d->offset){float sx=fabsf(z.dx),sy=fabsf(z.dy);z.at+=g->factor*(sx>sy?sx:sy)+g->units_offset*(1/8388608.f);}
    plane_t a[128];int n=0;for(int i=0;i<d->p->link_count;i++){const gl_link_t *q=&d->p->links[i];for(int c=0;c<q->n;c++,n++){if(q->flat||t->point>=0)a[n]=(plane_t){flat[HEAD+n],0,0};else a[n]=plane(v[0],v[1],v[2],v[0][HEAD+n]/v[0][3],v[1][HEAD+n]/v[1][3],v[2][HEAD+n]/v[2][3],k);}}
    int late=f->discards||f->depth>=0||g->alpha_coverage,same_w=w.dx==0&&w.dy==0;
    for(int by=t->y0&~3;by<t->y1;by+=4){
        if(d->threads>1&&(by/BAND)%d->threads!=who)continue;
        for(int bx=t->x0&~7;bx<t->x1;bx+=8){
            int32_t e[3];int skip=0,whole=1;
            for(int i=0;i<3&&!skip;i++){int64_t q=(A[i]*(bx*SUB+SUB/2)+B[i]*(by*SUB+SUB/2)+C[i])>>8,hi=q+(A[i]>0?7*A[i]:0)+(B[i]>0?3*B[i]:0),lo=q+(A[i]<0?7*A[i]:0)+(B[i]<0?3*B[i]:0);if(hi<0)skip=1;if(lo<0)whole=0;e[i]=(int32_t)(q>1<<30?1<<30:q);}
            if(skip)continue;
            uint32_t m[GL_LANES];int32_t a0=(int32_t)A[0],a1=(int32_t)A[1],a2=(int32_t)A[2],b0=(int32_t)B[0],b1=(int32_t)B[1],b2=(int32_t)B[2];
            if(whole)memset(m,255,sizeof(m));else EACH{int px=l&7,py=l>>3;m[l]=(uint32_t)~(((e[0]+a0*px+b0*py)|(e[1]+a1*px+b1*py)|(e[2]+a2*px+b2*py))>>31);}
            if(bx<t->x0||by<t->y0||bx+8>t->x1||by+4>t->y1)EACH{int px=bx+(l&7),py=by+(l>>3);if(px<t->x0||px>=t->x1||py<t->y0||py>=t->y1)m[l]=0;}
            float fx[GL_LANES],fy[GL_LANES],depth[GL_LANES],iw[GL_LANES];EACH{fx[l]=(float)(bx+(l&7))+0.5f;fy[l]=(float)(by+(l>>3))+0.5f;}
            EACH{float q=z.at+z.dx*(fx[l]-ox)+z.dy*(fy[l]-oy);depth[l]=q>0?q<1?q:1:0;}
            if(!late){if(!tests(d,bx,by,m,depth,t->front))continue;}
            else{uint32_t any=0;EACH any|=m[l];if(!any)continue;}
            for(int l=0;l<GL_LANES;l++){int q=l&~9;run->alive[l]=m[q]|m[q+1]|m[q+8]|m[q+9];}
            if(same_w)EACH iw[l]=v[0][3];else EACH iw[l]=1/(w.at+w.dx*(fx[l]-ox)+w.dy*(fy[l]-oy));
            if(f->coord>=0)EACH{r[f->coord].f[l]=fx[l];r[f->coord+1].f[l]=fy[l];r[f->coord+2].f[l]=depth[l];r[f->coord+3].f[l]=1/iw[l];}
            if(f->facing>=0)EACH r[f->facing].u[l]=t->front?~0u:0;
            if(f->point>=0){float cx=0,cy=0,size=1;if(t->point>=0){const float *q=d->v+(size_t)t->point*d->stride;cx=q[5];cy=q[6];size=q[4]<1?1:q[4]>1024?1024:q[4];}EACH{r[f->point].f[l]=(fx[l]-cx)/size+0.5f;r[f->point+1].f[l]=0.5f-(fy[l]-cy)/size;}}
            int at=0;for(int i=0;i<d->p->link_count;i++){
                const gl_link_t *q=&d->p->links[i];for(int c=0;c<q->n;c++,at++){gl_lane_t *o=r+q->to+c;const plane_t *s=&a[at];if(q->flat||t->point>=0){EACH o->f[l]=s->at;}else EACH o->f[l]=(s->at+s->dx*(fx[l]-ox)+s->dy*(fy[l]-oy))*iw[l];}
            }
            gl_run(f->code,run);
            if(late){
                if(f->discards){uint32_t any=0;EACH{m[l]&=run->alive[l];any|=m[l];}if(!any)continue;}
                if(g->alpha_coverage&&d->p->out_count)EACH if(r[d->p->outs[0].reg+3].f[l]<0.5f)m[l]=0;
                if(f->depth>=0)EACH{float q=r[f->depth].f[l];depth[l]=q>0?q<1?q:1:0;}
                if(!tests(d,bx,by,m,depth,t->front))continue;
            }
            EACH d->passed[who]+=m[l]&1;
            for(int i=0;i<d->p->out_count;i++){int q=d->p->outs[i].location;if(q<8&&d->color[q].image)merge(g,&d->color[q],bx,by,m,r+d->p->outs[i].reg,d->p->outs[i].n);}
        }
    }
}
static void pixels(void *ctx,int who){
    draw_t *d=ctx;if(who>=d->threads)return;
    gl_lane_t *r=registers(d,who,d->p->fs,1);if(!r)return;
    gl_run_t run={.r=r,.units=d->units,.stack=d->pool->own[who].stack,.stack_room=d->pool->own[who].stack_room};
    for(size_t i=0;i<d->tri_count;i++)raster(d,&d->t[i],who,&run);
    d->pool->own[who].stack=run.stack;d->pool->own[who].stack_room=run.stack_room;
}
static int feed(draw_t *d,const uint32_t *v,size_t n){ /* transform feedback: what the vertices gave */
    web_gl_t *g=d->g;int all=0;for(int i=0;i<d->p->capture_count;i++)all+=d->p->captures[i].n;
    for(size_t q=0;q<n;q++,g->fed++){
        const float *s=d->v+v[q]*d->stride+HEAD+d->p->varyings;int at=0;
        for(int i=0;i<d->p->capture_count;i++){
            int w=d->p->capture_apart?i:0,k=d->p->captures[i].n;size_t step=(size_t)(d->p->capture_apart?k:all)*4,to=g->feedback_at[w&3].offset+g->fed*step+(size_t)(d->p->capture_apart?0:at)*4;gl_buffer_t *b=gl_of(&g->buffers,g->feedback_at[w&3].buffer);
            if(!b||w>3||to+(size_t)k*4>b->size)return 0;
            memcpy(b->data+to,s+at,(size_t)k*4);at+=k;
        }
    }
    return 1;
}
static void primitives(draw_t *d,uint32_t mode,const uint32_t *v,size_t n){ /* v: places of the vertices */
    switch(mode){
    case 0:for(size_t i=0;i<n;i++)dot(d,v[i]);break;
    case 1:for(size_t i=0;i+1<n;i+=2)line(d,v[i],v[i+1]);break;
    case 2:case 3:for(size_t i=0;i+1<n;i++)line(d,v[i],v[i+1]);if(mode==2&&n>1)line(d,v[n-1],v[0]);break;
    case 4:for(size_t i=0;i+2<n;i+=3)triangle(d,v[i],v[i+1],v[i+2]);break;
    case 5:for(size_t i=0;i+2<n;i++)if(i&1)triangle(d,v[i+1],v[i],v[i+2]);else triangle(d,v[i],v[i+1],v[i+2]);break;
    default:for(size_t i=1;i+1<n;i++)triangle(d,v[0],v[i],v[i+1]);
    }
}
void gl_fresh(web_gl_t *g){ /* the picture was shown: start with an empty one */
    if(!g->shown||g->frame_draw)return;
    g->shown=0;size_t n=(size_t)g->w*(size_t)g->h;uint8_t *p=g->back.px;memset(p,0,n*4);if(!g->alpha)for(size_t i=0;i<n;i++)p[i*4+3]=255;
    for(size_t i=0;i<n;i++)((float *)g->deep.px)[i]=1;
    if(g->deep.stencil)memset(g->deep.stencil,0,n);
}
void gl_draw(web_gl_t *g,uint32_t mode,int first,int count,uint32_t type,size_t offset,int instances){
    if(mode>6){gl_fail(g,0x500);return;}
    if(first<0||count<0||instances<0){gl_fail(g,0x501);return;}
    gl_program_t *p=gl_of(&g->programs,g->program);if(!p||!p->linked){gl_fail(g,0x502);return;}
    if(gl_frame_status(g,g->frame_draw)!=0x8cd5){gl_fail(g,0x506);return;}
    const gl_array_t *a=gl_of(&g->arrays,g->array);if(!a)a=&g->first;
    if(!count||!instances)return;
    for(int i=0;i<p->input_count;i++)for(int c=0;c<p->inputs[i].type.cols;c++){const gl_attribute_t *q=&a->a[p->inputs[i].location+c];if(q->on&&!gl_of(&g->buffers,q->buffer)){gl_fail(g,0x502);return;}}
    draw_t *d=calloc(1,sizeof(*d));if(!d)return;
    *d=(draw_t){.g=g,.p=p,.pool=pool_of(g)};int captured=0;if(g->feeding)for(int i=0;i<p->capture_count;i++)captured+=p->captures[i].n;
    d->stride=(size_t)(HEAD+p->varyings+captured);uint32_t *index=malloc((size_t)count*4+4),*at=malloc((size_t)count*4+4),*use=NULL;size_t many=0;if(!d->pool||!index||!at)goto out;
    /* which vertices: each of them goes through the shader once */
    if(type){
        const gl_buffer_t *b=gl_of(&g->buffers,a->elements);size_t size=type==0x1401?1:type==0x1403?2:4;if(!b||(type!=0x1401&&type!=0x1403&&type!=0x1405)||offset%size||offset>b->size||(size_t)count*size>b->size-offset){gl_fail(g,0x502);goto out;}
        const uint8_t *s=b->data+offset;uint32_t lo=~0u,hi=0,cut=g->version>1?(size==1?255:size==2?65535:~0u):~0u;
        for(int i=0;i<count;i++){uint32_t v;if(size==1)v=s[i];else if(size==2){uint16_t q;memcpy(&q,s+i*2,2);v=q;}else memcpy(&v,s+(size_t)i*4,4);if(v==cut&&(g->version>1||size==4))v=~0u;index[i]=v;if(v==~0u)continue;if(v<lo)lo=v;if(v>hi)hi=v;}
        if(lo>hi)goto out;
        if((uint64_t)hi-lo<(uint64_t)count*8+1024){ /* a table over all of them */
            uint32_t *map=calloc((size_t)(hi-lo)+1,4);if(!map)goto out;
            use=malloc(((size_t)(hi-lo)+2)*4);if(!use){free(map);goto out;}
            for(int i=0;i<count;i++)if(index[i]!=~0u)map[index[i]-lo]=1;
            for(uint32_t i=0;i<=hi-lo;i++)if(map[i]){map[i]=(uint32_t)many;use[many++]=lo+i;}
            for(int i=0;i<count;i++)at[i]=index[i]==~0u?~0u:map[index[i]-lo];
            free(map);
        }else{use=malloc((size_t)count*4);if(!use)goto out;for(int i=0;i<count;i++){if(index[i]==~0u){at[i]=~0u;continue;}at[i]=(uint32_t)many;use[many++]=index[i];}}
    }else{use=index;index=NULL;many=(size_t)count;for(int i=0;i<count;i++){use[i]=(uint32_t)(first+i);at[i]=(uint32_t)i;}}
    gl_fresh(g);
    for(int i=0;i<p->uniform_count;i++){const gl_uniform_t *u=&p->uniforms[i];if(u->type.base==GL_T_SAMPLER)for(int k=0;k<u->size;k++){uint32_t q=p->values[u->offset+k];int form=u->type.sampler&3;if(q<32)d->units[q+32u*(unsigned)form]=gl_view_of(g,(int)q,form);}}
    int w=INT32_MAX,h=INT32_MAX;for(int i=0;i<8;i++)if(gl_target_of(g,1,i,&d->color[i])){if(d->color[i].image->w<w)w=d->color[i].image->w;if(d->color[i].image->h<h)h=d->color[i].image->h;}else d->color[i].image=NULL;
    if(gl_target_of(g,1,-1,&d->depth)){if(d->depth.image->w<w)w=d->depth.image->w;if(d->depth.image->h<h)h=d->depth.image->h;d->has_depth=g->depth_test;}
    if(gl_target_of(g,1,-2,&d->stencil)){if(d->stencil.image->w<w)w=d->stencil.image->w;if(d->stencil.image->h<h)h=d->stencil.image->h;d->has_stencil=g->stencil_test;}
    if(w==INT32_MAX)goto out;
    d->cut[2]=w;d->cut[3]=h;if(g->scissor){int *c=d->cut;const int *s=g->cut;if(s[0]>c[0])c[0]=s[0];if(s[1]>c[1])c[1]=s[1];if((int64_t)s[0]+s[2]<c[2])c[2]=s[0]+s[2];if((int64_t)s[1]+s[3]<c[3])c[3]=s[1]+s[3];}
    if(g->view[0]>d->cut[0])d->cut[0]=g->view[0];
    if(g->view[1]>d->cut[1])d->cut[1]=g->view[1];
    if((int64_t)g->view[0]+g->view[2]<d->cut[2])d->cut[2]=g->view[0]+g->view[2];
    if((int64_t)g->view[1]+g->view[3]<d->cut[3])d->cut[3]=g->view[1]+g->view[3];
    d->offset=g->offset_fill&&mode>3;if(!registers(d,MOST,p->vs,0))goto out;
    for(int n=0;n<instances&&!d->failed;n++){
        size_t base=d->count;if(!vertices(d,use,many,n,a))break;
        if(base)for(int i=0;i<count;i++)if(at[i]!=~0u)at[i]+=(uint32_t)base;
        if(g->feeding&&!feed(d,at,(size_t)count)){gl_fail(g,0x502);break;}
        if(!g->discard&&d->cut[0]<d->cut[2]&&d->cut[1]<d->cut[3])for(int i=0;i<count;){int k=i;while(k<count&&at[k]!=~0u)k++;primitives(d,mode,at+i,(size_t)(k-i));i=k+1;}
        if(base)for(int i=0;i<count;i++)if(at[i]!=~0u)at[i]-=(uint32_t)base;
        if(d->count*d->stride>1u<<23||n==instances-1){ /* draw what is there, before it gets too big */
            uint64_t area=0;for(size_t i=0;i<d->tri_count;i++)area+=(uint64_t)(d->t[i].x1-d->t[i].x0)*(uint64_t)(d->t[i].y1-d->t[i].y0);
            if(d->tri_count){d->threads=area>20000?d->pool->count:1;if(d->threads>1)together(d->pool,pixels,d);else pixels(d,0);}
            d->tri_count=0;d->count=0;
        }
    }
    for(int i=0;i<MOST;i++)g->passed+=d->passed[i];
    if(!g->frame_draw)g->drawn=1;
    if(d->failed)gl_fail(g,0x505);
out:free(index);free(at);free(use);free(d->v);free(d->t);free(d);
}
/* ---- clearing ---- */
static void box_of(const web_gl_t *g,const gl_image_t *i,int o[4]){o[0]=o[1]=0;o[2]=i->w;o[3]=i->h;if(!g->scissor)return;const int *s=g->cut;if(s[0]>0)o[0]=s[0];if(s[1]>0)o[1]=s[1];if((int64_t)s[0]+s[2]<o[2])o[2]=s[0]+s[2];if((int64_t)s[1]+s[3]<o[3])o[3]=s[1]+s[3];}
void gl_clear_target(web_gl_t *g,const gl_target_t *t,const void *value,int kind){
    const gl_image_t *i=t->image;int o[4];box_of(g,i,o);(void)kind;uint8_t b[4];const float *v=value;int k=t->format->kind;uint8_t mask=(uint8_t)(g->color_mask&t->format->parts);
    if(k==GL_KIND_BYTE)for(int c=0;c<4;c++){float q=v[c]>0?v[c]<1?v[c]:1:0;if(t->format->srgb&&c<3)q=srgb(q);b[c]=byte_of(q);}
    for(int y=o[1];y<o[3];y++){
        size_t row=((size_t)t->layer*(size_t)i->h+(size_t)y)*(size_t)i->w;
        for(int x=o[0];x<o[2];x++){if(k==GL_KIND_BYTE){uint8_t *p=(uint8_t *)i->px+(row+(size_t)x)*4;for(int c=0;c<4;c++)if(mask>>c&1)p[c]=b[c];}else{uint32_t *p=(uint32_t *)i->px+(row+(size_t)x)*4;for(int c=0;c<4;c++)if(mask>>c&1)memcpy(p+c,v+c,4);}}
    }
}
void gl_clear(web_gl_t *g,unsigned what){
    if(gl_frame_status(g,g->frame_draw)!=0x8cd5){gl_fail(g,0x506);return;}
    if(g->shown&&!g->frame_draw)gl_fresh(g);
    gl_target_t t;int o[4];
    if(what&1)for(int i=0;i<8;i++)if(gl_target_of(g,1,i,&t)){if(t.format->kind>GL_KIND_FLOAT){gl_fail(g,0x502);continue;}gl_clear_target(g,&t,g->clear,0);}
    if(what&2&&g->depth_write&&gl_target_of(g,1,-1,&t)){box_of(g,t.image,o);for(int y=o[1];y<o[3];y++){float *p=(float *)t.image->px+((size_t)t.layer*(size_t)t.image->h+(size_t)y)*(size_t)t.image->w;for(int x=o[0];x<o[2];x++)p[x]=g->clear_depth;}}
    if(what&4&&gl_target_of(g,1,-2,&t)){box_of(g,t.image,o);uint32_t m=g->stencil[0].write&255;for(int y=o[1];y<o[3];y++){uint8_t *p=t.image->stencil+((size_t)t.layer*(size_t)t.image->h+(size_t)y)*(size_t)t.image->w;for(int x=o[0];x<o[2];x++)p[x]=(uint8_t)((p[x]&~m)|((uint32_t)g->clear_stencil&m));}}
    if(!g->frame_draw)g->drawn=1;
}
