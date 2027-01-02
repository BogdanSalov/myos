/* The <filter> element of SVG: a list of steps over finished pixels, used by
 * filter="url(#id)" and by the CSS property. Interface: paint.h.
 * Lights, pictures and displacement are not here: their step changes nothing. */
#include "paint.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { FE_COPY, FE_BLUR, FE_OFFSET, FE_FLOOD, FE_MATRIX, FE_TRANSFER, FE_MERGE, FE_COMPOSITE, FE_BLEND, FE_SHADOW, FE_MORPH, FE_NOISE };
enum { IN_PREVIOUS=-1, IN_SOURCE=-2, IN_ALPHA=-3 };
typedef struct step { uint8_t type,mode,linear; short in,in2; const short *merge; unsigned merge_count; uint32_t color; float v[20]; const uint8_t *table; } step_t;
struct web_svg_filter { step_t *steps; unsigned count; uint8_t user,prim_box; float box[4]; };

static const char *attr(const lxb_dom_node_t *n,const char *name,size_t *k){ /* the parser may have kept the case or not */
    *k=0;const char *v=css_attr(n,name,k);if(v)return v;
    char b[40];size_t i=0;for(;name[i]&&i<39;i++)b[i]=(char)(name[i]>='A'&&name[i]<='Z'?name[i]+32:name[i]);
    b[i]=0;return css_attr(n,b,k);
}
static unsigned numbers(const lxb_dom_node_t *n,const char *name,float *o,unsigned max){
    size_t k;const char *v=attr(n,name,&k);if(!v)return 0;
    char *b=strndup(v,k);if(!b)return 0;
    unsigned c=0;for(char *p=b;c<max;){while(*p&&strchr(" ,\t\r\n",*p))p++;char *e;float f=strtof(p,&e);if(e==p||!isfinite(f))break;if(*e=='%'){f/=100;e++;}o[c++]=f;p=e;}
    free(b);return c;
}
static float number(const lxb_dom_node_t *n,const char *name,float other){float v;return numbers(n,name,&v,1)?v:other;}
static int is(const lxb_dom_node_t *n,const char *name){size_t k;const char *t=(const char *)lxb_dom_element_local_name(lxb_dom_interface_element((lxb_dom_node_t *)(uintptr_t)n),&k);return t&&css_word(t,k,name);}
static int word(const lxb_dom_node_t *n,const char *name,const char *const *words,int count,int other){size_t k;const char *v=attr(n,name,&k);for(int i=0;v&&i<count;i++)if(css_word(v,k,words[i]))return i;return other;}
static uint32_t flood(const lxb_dom_node_t *n){ /* the attribute or the same in style="" */
    css_color_t c=0xff000000u;float a=number(n,"flood-opacity",1);size_t k;const char *v=attr(n,"flood-color",&k),*s;size_t m;
    if(v)css_parse_color(v,k,NULL,&c);
    if((s=attr(n,"style",&m))){
        const char *q=memmem(s,m,"flood-color:",12);if(q){q+=12;const char *e=memchr(q,';',(size_t)(s+m-q));css_parse_color(q,(size_t)((e?e:s+m)-q),NULL,&c);}
        q=memmem(s,m,"flood-opacity:",14);if(q)a=strtof(q+14,NULL);
    }
    return (c&0xffffff)|(uint32_t)((float)(c>>24)*max_f(0,min_f(1,a))+0.5f)<<24;
}
static const uint8_t *transfer(const lxb_dom_node_t *n,web_arena_t *a){ /* four tables of 256: r g b a */
    uint8_t *t=web_arena_alloc(a,1024);if(!t)return NULL;
    for(int i=0;i<1024;i++)t[i]=(uint8_t)i;
    for(const lxb_dom_node_t *k=n->first_child;k;k=k->next){
        if(k->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;
        int c=is(k,"fefuncr")?0:is(k,"fefuncg")?1:is(k,"fefuncb")?2:is(k,"fefunca")?3:-1;if(c<0)continue;
        static const char *const types[]={"identity","table","discrete","linear","gamma"};int type=word(k,"type",types,5,0);float v[64];unsigned m=type==1||type==2?numbers(k,"tableValues",v,64):0;
        float s=number(k,"slope",1),b=number(k,"intercept",0),am=number(k,"amplitude",1),ex=number(k,"exponent",1),off=number(k,"offset",0);
        for(int i=0;i<256;i++){
            float x=(float)i/255,y=x;
            if(type==1&&m>1){float at=x*(float)(m-1);unsigned q=(unsigned)at;if(q>m-2)q=m-2;y=v[q]+(at-(float)q)*(v[q+1]-v[q]);}
            else if(type==2&&m){unsigned q=(unsigned)(x*(float)m);if(q>m-1)q=m-1;y=v[q];}
            else if(type==3)y=s*x+b;else if(type==4)y=am*powf(x,ex)+off;
            t[c*256+i]=(uint8_t)(max_f(0,min_f(1,y))*255+0.5f);
        }
    }
    return t;
}
static const lxb_dom_node_t *find(const lxb_dom_node_t *n,const char *id){
    while(n->parent)n=n->parent;
    const lxb_dom_node_t *top=n;size_t len=strlen(id);
    for(const lxb_dom_node_t *k=top;k;){
        if(k->type==LXB_DOM_NODE_TYPE_ELEMENT){size_t m;const char *v=css_attr(k,"id",&m);if(v&&m==len&&!memcmp(v,id,m))return k;}
        if(k->first_child){k=k->first_child;continue;}
        while(k&&k!=top&&!k->next)k=k->parent;
        if(!k||k==top)break;
        k=k->next;
    }
    return NULL;
}
web_svg_filter_t *web_svg_filter_find(const lxb_dom_node_t *n,const char *url,web_arena_t *a){
    const char *id=url?strchr(url,'#'):NULL;const lxb_dom_node_t *f=id?find(n,id+1):NULL;if(!f||!is(f,"filter"))return NULL;
    web_svg_filter_t *o=WEB_NEW(a,web_svg_filter_t);unsigned n_steps=0;for(const lxb_dom_node_t *k=f->first_child;k;k=k->next)n_steps+=k->type==LXB_DOM_NODE_TYPE_ELEMENT;
    if(!o||n_steps>200)return NULL;
    o->steps=WEB_NEW_N(a,step_t,n_steps+1);const char **names=WEB_NEW_N(a,const char *,n_steps+1);size_t *lens=WEB_NEW_N(a,size_t,n_steps+1);if(!o->steps||!names||!lens)return NULL;
    size_t k;const char *v=attr(f,"filterUnits",&k);o->user=v&&css_word(v,k,"userspaceonuse");v=attr(f,"primitiveUnits",&k);o->prim_box=v&&css_word(v,k,"objectboundingbox");
    o->box[0]=number(f,"x",-0.1f);o->box[1]=number(f,"y",-0.1f);o->box[2]=number(f,"width",1.2f);o->box[3]=number(f,"height",1.2f);
    v=attr(f,"color-interpolation-filters",&k);int linear=!(v&&css_word(v,k,"srgb"));
    for(const lxb_dom_node_t *e=f->first_child;e;e=e->next){
        if(e->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;
        step_t *s=&o->steps[o->count];v=attr(e,"color-interpolation-filters",&k);s->linear=(uint8_t)(v?!css_word(v,k,"srgb"):linear);
#define INPUT(node,name) ({short at_=IN_PREVIOUS;size_t m_;const char *w_=attr(node,name,&m_);if(w_){if(css_word(w_,m_,"sourcegraphic"))at_=IN_SOURCE;else if(css_word(w_,m_,"sourcealpha"))at_=IN_ALPHA;else for(unsigned i_=o->count;i_--;)if(names[i_]&&lens[i_]==m_&&!memcmp(names[i_],w_,m_)){at_=(short)i_;break;}}at_;})
        s->in=INPUT(e,"in");s->in2=INPUT(e,"in2");
        if(is(e,"fegaussianblur")){s->type=FE_BLUR;if(numbers(e,"stdDeviation",s->v,2)==1)s->v[1]=s->v[0];}
        else if(is(e,"feoffset")){s->type=FE_OFFSET;s->v[0]=number(e,"dx",0);s->v[1]=number(e,"dy",0);}
        else if(is(e,"feflood")){s->type=FE_FLOOD;s->color=flood(e);}
        else if(is(e,"fecolormatrix")){
            static const char *const types[]={"matrix","saturate","huerotate","luminancetoalpha"};int t=word(e,"type",types,4,0);float *m=s->v,x[20];unsigned c=numbers(e,"values",x,20);s->type=FE_MATRIX;
            m[0]=m[6]=m[12]=m[18]=1;if(t==0&&c==20)memcpy(m,x,sizeof(x));
            else if(t==1)web_matrix_saturate(m,c?x[0]:1);else if(t==2)web_matrix_hue(m,c?x[0]:0);else if(t==3){memset(m,0,20*sizeof(*m));m[15]=0.2125f;m[16]=0.7154f;m[17]=0.0721f;}
        }else if(is(e,"fecomponenttransfer")){s->table=transfer(e,a);s->type=s->table?FE_TRANSFER:FE_COPY;}
        else if(is(e,"femerge")){
            unsigned c=0;for(const lxb_dom_node_t *q=e->first_child;q;q=q->next)c+=q->type==LXB_DOM_NODE_TYPE_ELEMENT;
            short *m=WEB_NEW_N(a,short,c+1);if(!m)return NULL;
            s->type=FE_MERGE;s->merge=m;for(const lxb_dom_node_t *q=e->first_child;q;q=q->next)if(q->type==LXB_DOM_NODE_TYPE_ELEMENT)m[s->merge_count++]=INPUT(q,"in");
        }else if(is(e,"fecomposite")){
            static const char *const ops[]={"over","in","out","atop","xor","lighter","arithmetic"};static const uint8_t to[]={WEB_OP_OVER,WEB_OP_IN,WEB_OP_OUT,WEB_OP_ATOP,WEB_OP_XOR,WEB_OP_LIGHTER,255};
            s->type=FE_COMPOSITE;s->mode=to[word(e,"operator",ops,7,0)];s->v[0]=number(e,"k1",0);s->v[1]=number(e,"k2",0);s->v[2]=number(e,"k3",0);s->v[3]=number(e,"k4",0);
        }else if(is(e,"feblend")){
            static const char *const modes[]={"normal","multiply","screen","overlay","darken","lighten","color-dodge","color-burn","hard-light","soft-light","difference","exclusion","hue","saturation","color","luminosity"};
            s->type=FE_BLEND;s->mode=(uint8_t)word(e,"mode",modes,16,0);
        }else if(is(e,"fedropshadow")){s->type=FE_SHADOW;s->v[0]=s->v[1]=2;if(numbers(e,"stdDeviation",s->v,2)==1)s->v[1]=s->v[0];s->v[2]=number(e,"dx",2);s->v[3]=number(e,"dy",2);s->color=flood(e);}
        else if(is(e,"femorphology")){static const char *const ops[]={"erode","dilate"};s->type=FE_MORPH;if(numbers(e,"radius",s->v,2)==1)s->v[1]=s->v[0];s->mode=(uint8_t)word(e,"operator",ops,2,0);}
        else if(is(e,"feturbulence")){static const char *const types[]={"turbulence","fractalnoise"};s->type=FE_NOISE;s->mode=(uint8_t)word(e,"type",types,2,0);if(numbers(e,"baseFrequency",s->v,2)==1)s->v[1]=s->v[0];s->v[2]=max_f(1,min_f(10,number(e,"numOctaves",1)));s->v[3]=number(e,"seed",0);}
#undef INPUT
        names[o->count]=attr(e,"result",&lens[o->count]);o->count++;
    }
    return o;
}
/* ---- colors ---- */
static uint8_t to_linear[256],to_srgb[256];
static void tables(void){
    static int ready;if(__atomic_load_n(&ready,__ATOMIC_ACQUIRE))return;
    for(int i=0;i<256;i++){double v=i/255.0;to_linear[i]=(uint8_t)((v<=0.04045?v/12.92:pow((v+0.055)/1.055,2.4))*255+0.5);to_srgb[i]=(uint8_t)((v<=0.0031308?v*12.92:1.055*pow(v,1/2.4)-0.055)*255+0.5);}
    __atomic_store_n(&ready,1,__ATOMIC_RELEASE);
}
static void through(web_surface_t *s,const uint8_t *r,const uint8_t *g,const uint8_t *b,const uint8_t *al){ /* tables for values that are not premultiplied */
    for(size_t i=0,n=(size_t)s->stride*(size_t)s->height;i<n;i++){
        uint32_t c=s->px[i],a=c>>24;if(!a&&!(al&&al[0]))continue;
        uint32_t v[3]={0,0,0};if(a)for(int q=0;q<3;q++){v[q]=(((c>>(16-8*q))&255)*255+a/2)/a;if(v[q]>255)v[q]=255;}
        if(al)a=al[a];
        s->px[i]=web_premultiply(a<<24|(uint32_t)r[v[0]]<<16|(uint32_t)g[v[1]]<<8|b[v[2]]);
    }
}
static void curve(web_surface_t *s,const uint8_t *t){through(s,t,t,t,NULL);}
/* ---- noise: the algorithm is the one in the specification, so that the picture is the same everywhere ---- */
typedef struct { int lattice[514]; double grad[4][514][2]; } noise_t;
static int64_t next_random(int64_t s){int64_t r=16807*(s%127773)-2836*(s/127773);return r<=0?r+2147483647:r;}
static noise_t *noise_make(float seed_){
    noise_t *t=malloc(sizeof(*t));if(!t)return NULL;
    int64_t seed=(int64_t)seed_;if(seed<=0)seed=-(seed%2147483646)+1;
    if(seed>2147483646)seed=2147483646;
    for(int k=0;k<4;k++)for(int i=0;i<256;i++){t->lattice[i]=i;double g[2];for(int j=0;j<2;j++){seed=next_random(seed);g[j]=(double)((seed%512)-256)/256;}double l=hypot(g[0],g[1]);if(l==0)l=1;t->grad[k][i][0]=g[0]/l;t->grad[k][i][1]=g[1]/l;}
    for(int i=255;i>0;i--){int k=t->lattice[i];seed=next_random(seed);int j=(int)(seed%256);t->lattice[i]=t->lattice[j];t->lattice[j]=k;}
    for(int i=0;i<258;i++){t->lattice[256+i]=t->lattice[i];for(int k=0;k<4;k++){t->grad[k][256+i][0]=t->grad[k][i][0];t->grad[k][256+i][1]=t->grad[k][i][1];}}
    return t;
}
static double noise_at(const noise_t *t,int c,double x,double y){
    x+=4096;y+=4096;int x0=(int)x,y0=(int)y;double rx=x-x0,ry=y-y0,sx=rx*rx*(3-2*rx),sy=ry*ry*(3-2*ry);int i=t->lattice[x0&255],j=t->lattice[(x0+1)&255];
#define DOT(at,dx,dy) (t->grad[c][t->lattice[at]][0]*(dx)+t->grad[c][t->lattice[at]][1]*(dy))
    double u=DOT(i+(y0&255),rx,ry),v=DOT(j+(y0&255),rx-1,ry),a=u+sx*(v-u);u=DOT(i+((y0+1)&255),rx,ry-1);v=DOT(j+((y0+1)&255),rx-1,ry-1);double b=u+sx*(v-u);
#undef DOT
    return a+sy*(b-a);
}
static void noise(web_surface_t *o,const step_t *s,const web_matrix_t *m){
    noise_t *t=noise_make(s->v[3]);web_matrix_t inv;if(!t)return;
    if(web_matrix_invert(*m,&inv))for(int y=0;y<o->height;y++)for(int x=0;x<o->width;x++){
        double px,py;web_matrix_point(&inv,o->x+x,o->y+y,&px,&py);uint32_t c=0;
        for(int k=0;k<4;k++){
            double sum=0,f=1;for(int q=0;q<(int)s->v[2];q++){double v=noise_at(t,k,px*s->v[0]*f,py*s->v[1]*f)/f;sum+=s->mode?v:fabs(v);f*=2;}
            if(s->mode)sum=(sum+1)/2;
            uint32_t v=(uint32_t)(max_f(0,min_f(1,(float)sum))*255+0.5f);c|=v<<(k==3?24:16-8*k);
        }
        o->px[(size_t)y*(size_t)o->stride+(size_t)x]=web_premultiply(c);
    }
    free(t);
}
static void morph(web_surface_t *s,int rx,int ry,int grow){
    uint8_t *line=malloc((size_t)(s->width>s->height?s->width:s->height));if(!line)return;
    for(int pass=0;pass<2;pass++){
        int r=pass?ry:rx,n=pass?s->height:s->width,lines=pass?s->width:s->height;size_t step=pass?(size_t)s->stride*4:4,next=pass?4:(size_t)s->stride*4;if(r<=0)continue;
        for(int i=0;i<lines;i++)for(int c=0;c<4;c++){
            uint8_t *p=(uint8_t *)s->px+(size_t)i*next+c;for(int k=0;k<n;k++)line[k]=p[(size_t)k*step];
            for(int k=0;k<n;k++){int v=grow?0:k-r<0||k+r>=n?0:255;for(int q=k-r<0?0:k-r;q<=k+r&&q<n;q++)v=grow?(line[q]>v?line[q]:v):(line[q]<v?line[q]:v);p[(size_t)k*step]=(uint8_t)v;}
        }
    }
    free(line);
}
/* ---- the steps ---- */
static int region(const web_svg_filter_t *f,const float box[4],const web_matrix_t *m,int o[4]){ /* pixels the filter may touch */
    float b[4]={f->box[0],f->box[1],f->box[2],f->box[3]},w=box[2]-box[0],h=box[3]-box[1];if(!f->user){b[0]=box[0]+b[0]*w;b[1]=box[1]+b[1]*h;b[2]*=w;b[3]*=h;}
    web_path_t q={0};float d[4];web_path_rect(&q,b[0],b[1],b[2],b[3]);int ok=web_path_bounds(&q,m,d);web_path_free(&q);if(!ok)return 0;
    for(int i=0;i<4;i++){float v=max_f(-1e6f,min_f(1e6f,d[i]));o[i]=(int)(i<2?floorf(v):ceilf(v));}
    return o[2]>o[0]&&o[3]>o[1];
}
int web_svg_filter_region(const web_svg_filter_t *f,const float box[4],const web_matrix_t *m,web_clip_t *c){ /* the part of the clip that is needed, with what the blur brings in from outside */
    int r[4];if(!region(f,box,m,r))return 0;
    float far=0,k=(float)web_matrix_scale(m);for(unsigned i=0;i<f->count;i++){const step_t *s=&f->steps[i];const float *v=s->v;if(s->type==FE_BLUR||s->type==FE_MORPH)far+=3*max_f(v[0],v[1]);else if(s->type==FE_OFFSET)far+=max_f(fabsf(v[0]),fabsf(v[1]));else if(s->type==FE_SHADOW)far+=3*max_f(v[0],v[1])+max_f(fabsf(v[2]),fabsf(v[3]));}
    int e=(int)ceilf(min_f(far*k,2000))+1;*c=(web_clip_t){c->x0-e,c->y0-e,c->x1+e,c->y1+e,NULL,0};*c=web_clip_rect(*c,r[0],r[1],r[2],r[3]);return !web_clip_empty(c);
}
void web_svg_filter_apply(const web_svg_filter_t *f,web_surface_t *s,const web_matrix_t *m,const float box[4]){
    size_t bytes=(size_t)s->stride*(size_t)s->height*4;int r[4];if(!region(f,box,m,r)||!f->count){memset(s->px,0,bytes);return;}
    tables();web_surface_t *v=calloc(f->count,sizeof(*v)),alpha={0};if(!v)return;
    float w=f->prim_box?box[2]-box[0]:1,h=f->prim_box?box[3]-box[1]:1,sx=(float)hypot(m->a,m->b)*w,sy=(float)hypot(m->c,m->d)*h;unsigned done=0;web_clip_t lim=web_clip_rect((web_clip_t){s->x,s->y,s->x+s->width,s->y+s->height,NULL,0},r[0],r[1],r[2],r[3]);
    for(;done<f->count;done++){
        const step_t *e=&f->steps[done];web_surface_t *o=&v[done];if(!web_surface_init(o,s->width,s->height))break;
        o->x=s->x;o->y=s->y;
#define SOURCE(i) ({int i_=(i);const web_surface_t *p_=i_==IN_SOURCE?s:i_>=0?&v[i_]:done?&v[done-1]:s;\
            if(i_==IN_ALPHA){if(!alpha.px&&web_surface_init(&alpha,s->width,s->height)){alpha.x=s->x;alpha.y=s->y;for(size_t q_=0;q_<bytes/4;q_++)alpha.px[q_]=s->px[q_]&0xff000000u;}p_=alpha.px?&alpha:s;}p_;})
        const web_surface_t *in=SOURCE(e->in);int lin=e->linear&&(e->type==FE_BLUR||e->type==FE_MATRIX||e->type==FE_TRANSFER||e->type==FE_BLEND||(e->type==FE_COMPOSITE&&e->mode==255));
        if(e->type!=FE_FLOOD&&e->type!=FE_NOISE&&e->type!=FE_OFFSET&&e->type!=FE_MERGE&&e->type!=FE_COMPOSITE&&e->type!=FE_BLEND)memcpy(o->px,in->px,bytes);
        if(lin&&e->type!=FE_BLEND&&e->type!=FE_COMPOSITE)curve(o,to_linear);
        switch(e->type){
        case FE_BLUR:web_blur(o,e->v[0]*sx,e->v[1]*sy);break;
        case FE_OFFSET:{int dx=(int)lrint(e->v[0]*w*m->a+e->v[1]*h*m->c),dy=(int)lrint(e->v[0]*w*m->b+e->v[1]*h*m->d);web_fill_surface(o,NULL,s->x+dx,s->y+dy,in,1,WEB_OP_COPY);break;}
        case FE_FLOOD:{web_brush_t b=web_brush_color(e->color);web_fill_rect(o,&lim,lim.x0,lim.y0,lim.x1,lim.y1,&b,WEB_OP_COPY);break;}
        case FE_MATRIX:web_color_matrix(o,e->v);break;
        case FE_TRANSFER:through(o,e->table,e->table+256,e->table+512,e->table+768);break;
        case FE_MERGE:for(unsigned i=0;i<e->merge_count;i++)web_fill_surface(o,NULL,s->x,s->y,SOURCE(e->merge[i]),1,WEB_OP_OVER);break;
        case FE_COMPOSITE:case FE_BLEND:{
            const web_surface_t *under=SOURCE(e->in2);memcpy(o->px,under->px,bytes);web_surface_t t;if(!web_surface_init(&t,s->width,s->height))break;
            t.x=s->x;t.y=s->y;memcpy(t.px,in->px,bytes);if(lin){curve(o,to_linear);curve(&t,to_linear);}
            if(e->mode!=255)web_fill_surface(o,NULL,s->x,s->y,&t,1,e->mode);
            else for(size_t i=0;i<bytes/4;i++){uint32_t c=0,al=0;for(int q=24;q>=0;q-=8){float a=(float)((t.px[i]>>q)&255)/255,b=(float)((o->px[i]>>q)&255)/255,x=e->v[0]*a*b+e->v[1]*a+e->v[2]*b+e->v[3];uint32_t z=(uint32_t)(max_f(0,min_f(1,x))*255+0.5f);if(q==24)al=z;else if(z>al)z=al;c|=z<<q;}o->px[i]=c;}
            web_surface_free(&t);break;
        }
        case FE_SHADOW:{css_filter_t k={.fn=CSS_F_SHADOW};k.shadow.color=e->color;k.shadow.x=(float)(e->v[2]*w*m->a+e->v[3]*h*m->c);k.shadow.y=(float)(e->v[2]*w*m->b+e->v[3]*h*m->d);k.shadow.blur=e->v[0]*sx;web_filter(o,&k,1);break;}
        case FE_MORPH:morph(o,(int)lrintf(e->v[0]*sx),(int)lrintf(e->v[1]*sy),e->mode);break;
        case FE_NOISE:noise(o,e,m);if(e->linear)curve(o,to_srgb);break;
        default:break;
        }
        if(lin)curve(o,to_srgb);
#undef SOURCE
    }
    memset(s->px,0,bytes);if(done==f->count)web_fill_surface(s,&lim,s->x,s->y,&v[done-1],1,WEB_OP_OVER);
    for(unsigned i=0;i<done;i++)web_surface_free(&v[i]);
    if(alpha.px)web_surface_free(&alpha);
    free(v);
}
