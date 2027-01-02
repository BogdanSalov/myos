/* Values between two computed styles, for transitions and animations.
 * Interface: css.h. */
#include "values.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static float lerp(float a,float b,double t){return (float)((double)a+((double)b-(double)a)*t);}
static css_color_t current(const css_style_t *s,css_color_t c){return c==CSS_CURRENT?s->color:c;}
static css_color_t mix_color(css_color_t a,css_color_t b,double t){
    double x=a>>24,y=b>>24,w=x+(y-x)*t;if(w<=0)return 0;
    if(w>255)w=255;
    uint32_t o=(uint32_t)lround(w)<<24;
    for(int i=0;i<24;i+=8){double p=(a>>i&255)*x,q=(b>>i&255)*y,v=(p+(q-p)*t)/w;o|=(uint32_t)lround(v<0?0:v>255?255:v)<<i;}
    return o;
}
static int mix_len(css_len_t *o,const css_len_t *a,const css_len_t *b,double t){
    if(a->t!=CSS_LEN||b->t!=CSS_LEN)return 0;
    *o=(css_len_t){.px=lerp(a->px,b->px,t),.pct=lerp(a->pct,b->pct,t)};return 1;
}
static int same_len(const css_len_t *a,const css_len_t *b){return a->t==b->t&&(a->t!=CSS_LEN||(a->px==b->px&&a->pct==b->pct));} /* two of min() and the like count as the same */
double css_ease(const css_timing_t *k,double t){
    if(k->type==1){double n=k->a,s=floor(t*n+1e-9)+(k->b?1:0);if(t<0&&s<0)s=0;if(t<=1&&s>n)s=n;return s/n;}
    double x1=k->a,y1=k->b,x2=k->c,y2=k->d;if(x1==y1&&x2==y2)return t;
    if(t<=0)return t<0&&x1>0?t*y1/x1:0;
    if(t>=1)return 1;
    double lo=0,hi=1,s=t;
    for(int i=0;i<40;i++){double q=1-s,x=3*q*q*s*x1+3*q*s*s*x2+s*s*s;if(fabs(x-t)<1e-7)break;if(x<t)lo=s;else hi=s;s=(lo+hi)/2;}
    double q=1-s;return 3*q*q*s*y1+3*q*s*s*y2+s*s*s;
}
/* ---- lists ---- */
#define COPY(type,to,tail,a) ({type *k_=WEB_NEW(a,type);if(!k_)return to;*tail=k_;tail=&k_->next;k_;})
static const css_shadow_t *mix_shadow(const css_style_t *x,const css_shadow_t *a,const css_style_t *y,const css_shadow_t *b,double t,web_arena_t *m){
    const css_shadow_t *head=NULL,**tail=&head;
    for(;a||b;a=a?a->next:NULL,b=b?b->next:NULL){
        css_shadow_t none={.inset=a?a->inset:b->inset};const css_shadow_t *p=a?a:&none,*q=b?b:&none;
        css_shadow_t *o=COPY(css_shadow_t,head,tail,m);o->x=lerp(p->x,q->x,t);o->y=lerp(p->y,q->y,t);o->blur=fmaxf(0,lerp(p->blur,q->blur,t));o->spread=lerp(p->spread,q->spread,t);o->inset=t<0.5?p->inset:q->inset;o->color=mix_color(current(x,p->color),current(y,q->color),t);
    }
    return head;
}
static int same_shadow(const css_style_t *x,const css_shadow_t *a,const css_style_t *y,const css_shadow_t *b){
    for(;a&&b;a=a->next,b=b->next)if(a->x!=b->x||a->y!=b->y||a->blur!=b->blur||a->spread!=b->spread||a->inset!=b->inset||current(x,a->color)!=current(y,b->color))return 0;
    return !a&&!b;
}
static void decompose(const double *k,double *o){ /* x, y, scale x, scale y, angle, skew */
    double a=k[0],b=k[1],c=k[4],d=k[5],sx=hypot(a,b),skew,sy;o[0]=k[12];o[1]=k[13];
    if(sx>0){a/=sx;b/=sx;}
    skew=a*c+b*d;c-=a*skew;d-=b*skew;sy=hypot(c,d);if(sy>0)skew/=sy;
    if(a*d-b*c<0){sy=-sy;skew=-skew;}
    o[2]=sx;o[3]=sy;o[4]=atan2(b,a);o[5]=skew;
}
static void compose(const double *v,double *m){
    double c=cos(v[4]),s=sin(v[4]);css_mat_one(m);m[0]=c*v[2];m[1]=s*v[2];m[4]=(c*v[5]-s)*v[3];m[5]=(s*v[5]+c)*v[3];m[12]=v[0];m[13]=v[1];
}
/* Out of the plane: x, y, z of the move, of the scale and of the skew, the turn as a quaternion, and the last row. */
typedef struct { double move[3],scale[3],skew[3],turn[4],last[4]; } parts_t;
static double dot(const double *a,const double *b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
static int invert(const double *m,double *o){
    double a[4][8];for(int r=0;r<4;r++)for(int c=0;c<4;c++){a[r][c]=m[c*4+r];a[r][c+4]=r==c;}
    for(int c=0;c<4;c++){
        int p=c;for(int r=c+1;r<4;r++)if(fabs(a[r][c])>fabs(a[p][c]))p=r;
        if(fabs(a[p][c])<1e-12)return 0;
        for(int k=0;k<8;k++){double t=a[c][k];a[c][k]=a[p][k];a[p][k]=t;}
        for(int k=7;k>=c;k--)a[c][k]/=a[c][c];
        for(int r=0;r<4;r++)if(r!=c)for(int k=7;k>=c;k--)a[r][k]-=a[r][c]*a[c][k];
    }
    for(int r=0;r<4;r++)for(int c=0;c<4;c++)o[c*4+r]=a[r][c+4];
    return 1;
}
static int apart(const double *k,parts_t *o){
    double m[16],q[16],i[16],r[3][3];if(k[15]==0)return 0;
    for(int c=0;c<16;c++)m[c]=k[c]/k[15];
    memcpy(q,m,sizeof(q));q[3]=q[7]=q[11]=0;q[15]=1;if(!invert(q,i))return 0;
    for(int c=0;c<4;c++)o->last[c]=m[3]*i[c*4]+m[7]*i[c*4+1]+m[11]*i[c*4+2]+m[15]*i[c*4+3];
    for(int c=0;c<3;c++){o->move[c]=m[12+c];for(int n=0;n<3;n++)r[c][n]=m[c*4+n];}
#define TAKE(a,b,k_) for(int n_=0;n_<3;n_++)r[a][n_]-=r[b][n_]*(k_)
#define UNIT(a) do{o->scale[a]=sqrt(dot(r[a],r[a]));if(o->scale[a]==0)return 0;for(int n_=0;n_<3;n_++)r[a][n_]/=o->scale[a];}while(0)
    UNIT(0);o->skew[0]=dot(r[0],r[1]);TAKE(1,0,o->skew[0]);UNIT(1);o->skew[0]/=o->scale[1];
    o->skew[1]=dot(r[0],r[2]);TAKE(2,0,o->skew[1]);o->skew[2]=dot(r[1],r[2]);TAKE(2,1,o->skew[2]);UNIT(2);o->skew[1]/=o->scale[2];o->skew[2]/=o->scale[2];
#undef TAKE
#undef UNIT
    double x[3]={r[1][1]*r[2][2]-r[1][2]*r[2][1],r[1][2]*r[2][0]-r[1][0]*r[2][2],r[1][0]*r[2][1]-r[1][1]*r[2][0]};
    if(dot(r[0],x)<0)for(int c=0;c<3;c++){o->scale[c]=-o->scale[c];for(int n=0;n<3;n++)r[c][n]=-r[c][n];}
    double t[4]={1+r[0][0]-r[1][1]-r[2][2],1-r[0][0]+r[1][1]-r[2][2],1-r[0][0]-r[1][1]+r[2][2],1+r[0][0]+r[1][1]+r[2][2]};
    for(int c=0;c<4;c++)o->turn[c]=0.5*sqrt(fmax(t[c],0));
    if(r[1][2]<r[2][1])o->turn[0]=-o->turn[0];
    if(r[2][0]<r[0][2])o->turn[1]=-o->turn[1];
    if(r[0][1]<r[1][0])o->turn[2]=-o->turn[2];
    return 1;
}
static void together(const parts_t *p,double *m){
    css_mat_one(m);for(int c=0;c<4;c++)m[c*4+3]=p->last[c];
    double k[16],x=p->turn[0],y=p->turn[1],z=p->turn[2],w=p->turn[3];css_mat_one(k);for(int c=0;c<3;c++)k[12+c]=p->move[c];
    css_mat_mul(m,m,k);
    double r[16]={1-2*(y*y+z*z),2*(x*y+z*w),2*(x*z-y*w),0,2*(x*y-z*w),1-2*(x*x+z*z),2*(y*z+x*w),0,2*(x*z+y*w),2*(y*z-x*w),1-2*(x*x+y*y),0,0,0,0,1};css_mat_mul(m,m,r);
    css_mat_one(k);k[9]=p->skew[2];css_mat_mul(m,m,k);css_mat_one(k);k[8]=p->skew[1];css_mat_mul(m,m,k);css_mat_one(k);k[4]=p->skew[0];css_mat_mul(m,m,k);
    css_mat_one(k);for(int c=0;c<3;c++)k[c*5]=p->scale[c];css_mat_mul(m,m,k);
}
static void mix_matrix(double *o,const double *a,const double *b,double t){
    if(!css_mat_flat(a)||!css_mat_flat(b)){
        parts_t p,q,r;if(!apart(a,&p)||!apart(b,&q)){memcpy(o,t<0.5?a:b,16*sizeof(*o));return;}
        for(int i=0;i<3;i++){r.move[i]=p.move[i]+(q.move[i]-p.move[i])*t;r.scale[i]=p.scale[i]+(q.scale[i]-p.scale[i])*t;r.skew[i]=p.skew[i]+(q.skew[i]-p.skew[i])*t;}
        double c=0;for(int i=0;i<4;i++){r.last[i]=p.last[i]+(q.last[i]-p.last[i])*t;c+=p.turn[i]*q.turn[i];}
        c=fmax(-1,fmin(1,c));double f=1-t,g=t;if(fabs(c)<0.99999){double h=acos(c),s=sin(h);f=sin((1-t)*h)/s;g=sin(t*h)/s;}else if(c<0)g=-g;
        for(int i=0;i<4;i++)r.turn[i]=p.turn[i]*f+q.turn[i]*g;
        together(&r,o);return;
    }
    double p[6],q[6],r[6];decompose(a,p);decompose(b,q);if(fabs(q[4]-p[4])>M_PI)q[4]+=q[4]<p[4]?2*M_PI:-2*M_PI;
    for(int i=0;i<6;i++)r[i]=p[i]+(q[i]-p[i])*t;
    compose(r,o);
}
static int whole(const css_transform_t *l,double *m){ /* the matrix of a list without percentages */
    for(const css_transform_t *k=l;k;k=k->next)if(k->fn==CSS_TF_TRANSLATE&&(k->x.t!=CSS_LEN||k->y.t!=CSS_LEN||k->x.pct!=0||k->y.pct!=0))return 0;
    css_mat_one(m);css_transform_apply(m,l,0,0);return 1;
}
static int mix_transform(const css_transform_t **out,const css_transform_t *a,const css_transform_t *b,double t,web_arena_t *m){
    const css_transform_t *head=NULL,**tail=&head,*p=a,*q=b;if(!a&&!b){*out=NULL;return 1;}
    int alike=1;for(;p&&q;p=p->next,q=q->next)if(p->fn!=q->fn||p->axis!=q->axis||(p->axis==3&&memcmp(p->v,q->v,sizeof(p->v)))||(p->fn==CSS_TF_TRANSLATE&&(p->x.t!=CSS_LEN||q->x.t!=CSS_LEN||p->y.t!=CSS_LEN||q->y.t!=CSS_LEN)))alike=0;
    if(alike){ /* what one of them lacks at the end does nothing there */
        for(p=a,q=b;p||q;p=p?p->next:NULL,q=q?q->next:NULL){
            css_transform_t none={.fn=p?p->fn:q->fn,.axis=p?p->axis:q->axis};memcpy(none.v,p?p->v:q->v,sizeof(none.v));css_mat_one(none.m);const css_transform_t *x=p?p:&none,*y=q?q:&none;
            css_transform_t *o=COPY(css_transform_t,0,tail,m);*o=none;o->next=NULL;
            if(o->fn==CSS_TF_TRANSLATE){mix_len(&o->x,&x->x,&y->x,t);mix_len(&o->y,&x->y,&y->y,t);o->z=x->z+(y->z-x->z)*t;}
            else if(o->fn==CSS_TF_ROTATE||o->fn==CSS_TF_SKEW){for(int i=0;i<2;i++)o->turn[i]=x->turn[i]+(y->turn[i]-x->turn[i])*t;css_transform_make(o);}
            else if(o->fn==CSS_TF_SCALE){for(int i=0;i<15;i+=5)o->m[i]=x->m[i]+(y->m[i]-x->m[i])*t;}
            else if(o->fn==CSS_TF_PERSPECTIVE)o->m[11]=x->m[11]+(y->m[11]-x->m[11])*t;
            else mix_matrix(o->m,x->m,y->m,t);
        }
        *out=head;return 1;
    }
    double x[16],y[16];if(!whole(a,x)||!whole(b,y))return 0;
    css_transform_t *o=COPY(css_transform_t,0,tail,m);o->fn=CSS_TF_MATRIX;mix_matrix(o->m,x,y,t);*out=head;return 1;
}
static int same_transform(const css_transform_t *a,const css_transform_t *b){
    for(;a&&b;a=a->next,b=b->next)if(a->fn!=b->fn||a->axis!=b->axis||a->z!=b->z||!same_len(&a->x,&b->x)||!same_len(&a->y,&b->y)||memcmp(a->m,b->m,sizeof(a->m))||a->turn[0]!=b->turn[0]||a->turn[1]!=b->turn[1])return 0;
    return !a&&!b;
}
static int mix_filter(const css_style_t *u,const css_filter_t *a,const css_style_t *w,const css_filter_t *b,double t,web_arena_t *m,const css_filter_t **out){
    const css_filter_t *head=NULL,**tail=&head;
    for(const css_filter_t *p=a,*q=b;p||q;p=p?p->next:NULL,q=q?q->next:NULL){
        if((p&&q&&p->fn!=q->fn)||(p?p:q)->fn==CSS_F_URL)return 0;
        int fn=(p?p:q)->fn;css_filter_t none={.v=fn==CSS_F_BLUR||fn==CSS_F_HUE||fn==CSS_F_GRAYSCALE||fn==CSS_F_INVERT||fn==CSS_F_SEPIA?0:1};const css_filter_t *x=p?p:&none,*y=q?q:&none;
        css_filter_t *o=COPY(css_filter_t,0,tail,m);o->fn=(uint8_t)fn;o->v=lerp(x->v,y->v,t);
        if(fn==CSS_F_SHADOW){const css_shadow_t *s=mix_shadow(u,&x->shadow,w,&y->shadow,t,m);if(s)o->shadow=*s;o->shadow.next=NULL;}
    }
    *out=head;return 1;
}
static int same_filter(const css_filter_t *a,const css_filter_t *b){
    for(;a&&b;a=a->next,b=b->next)if(a->fn!=b->fn||a->v!=b->v||a->shadow.x!=b->shadow.x||a->shadow.y!=b->shadow.y||a->shadow.blur!=b->shadow.blur||a->shadow.color!=b->shadow.color||(a->fn==CSS_F_URL&&strcmp(a->url?a->url:"",b->url?b->url:"")))return 0;
    return !a&&!b;
}
static int mix_places(const css_pos_list_t *a,const css_pos_list_t *b,double t,web_arena_t *m,const css_pos_list_t **out){
    const css_pos_list_t *head=NULL,**tail=&head;
    for(;a&&b;a=a->next,b=b->next){css_pos_list_t *o;if(a->kind!=b->kind)return 0;o=COPY(css_pos_list_t,0,tail,m);*o=*a;o->next=NULL;if(!mix_len(&o->x,&a->x,&b->x,t)||!mix_len(&o->y,&a->y,&b->y,t))return 0;}
    if(a||b)return 0;
    *out=head;return 1;
}
static int same_places(const css_pos_list_t *a,const css_pos_list_t *b){for(;a&&b;a=a->next,b=b->next)if(a->kind!=b->kind||!same_len(&a->x,&b->x)||!same_len(&a->y,&b->y))return 0;return !a&&!b;}
static int mix_clip(const css_clip_t *a,const css_clip_t *b,double t,web_arena_t *m,const css_clip_t **out){
    if(!a||!b||a->type!=b->type||a->count!=b->count||a->box!=b->box||a->round!=b->round||a->text||b->text)return 0;
    css_clip_t *o=WEB_NEW(m,css_clip_t);if(!o)return 0;
    *o=*a;unsigned n=a->count*2;if(n&&!(o->points=WEB_NEW_N(m,css_len_t,n)))return 0;
    for(int i=0;i<8;i++)if(!mix_len(&o->v[i],&a->v[i],&b->v[i],t)&&!same_len(&a->v[i],&b->v[i]))return 0;
    for(unsigned i=0;i<n;i++)if(!mix_len(&o->points[i],&a->points[i],&b->points[i],t))return 0;
    *out=o;return 1;
}
static int same_clip(const css_clip_t *a,const css_clip_t *b){
    if(!a||!b)return a==b;
    if(a->type!=b->type||a->count!=b->count||a->box!=b->box||a->round!=b->round||!a->text!=!b->text||(a->text&&strcmp(a->text,b->text)))return 0;
    for(int i=0;i<8;i++)if(!same_len(&a->v[i],&b->v[i]))return 0;
    for(unsigned i=0;i<a->count*2;i++)if(!same_len(&a->points[i],&b->points[i]))return 0;
    return 1;
}
static int paint_color(const css_style_t *s,const char *t,css_color_t *o){if(!t)return 0;css_env_t e={.em=16,.rem=16,.current=s->color};return css_parse_color(t,strlen(t),&e,o);}
/* ---- one property ---- */
#define AT(type,s,o) ((type *)(void *)((char *)(uintptr_t)(s)+(o)))
int css_animatable(int p){
    int type;css_field_t f=css_field(p,&type);if(!f.size)return 0;
    switch(type){
    case CSS_TYPE_COLOR:case CSS_TYPE_COLOR_AUTO:case CSS_TYPE_LEN:case CSS_TYPE_LEN_AUTO:case CSS_TYPE_LEN_POS:case CSS_TYPE_SIZE:case CSS_TYPE_MAX_SIZE:case CSS_TYPE_LINE_WIDTH:case CSS_TYPE_GAP:case CSS_TYPE_SPACING:case CSS_TYPE_NUM:case CSS_TYPE_INT:case CSS_TYPE_ALPHA:case CSS_TYPE_FONT_SIZE:case CSS_TYPE_WEIGHT:case CSS_TYPE_LINE_HEIGHT:
    case CSS_TYPE_PAINT:case CSS_TYPE_POSITIONS:case CSS_TYPE_BG_SIZES:case CSS_TYPE_SHADOW:case CSS_TYPE_FILTER:case CSS_TYPE_TRANSFORM:case CSS_TYPE_TRANSLATE:case CSS_TYPE_ROTATE:case CSS_TYPE_SCALE:case CSS_TYPE_ORIGIN:case CSS_TYPE_RADIUS:case CSS_TYPE_PAIR:case CSS_TYPE_CLIP_PATH:return 1;
    case CSS_TYPE_INT_AUTO:return p==CSS_P_Z_INDEX;
    default:return p==CSS_P_VISIBILITY;
    }
}
int css_same(const css_style_t *a,const css_style_t *b,int p){
    int type;css_field_t f=css_field(p,&type);
    switch(type){
    case CSS_TYPE_COLOR:case CSS_TYPE_COLOR_AUTO:return current(a,*AT(css_color_t,a,f.at))==current(b,*AT(css_color_t,b,f.at));
    case CSS_TYPE_SHADOW:return same_shadow(a,*AT(const css_shadow_t *,a,f.at),b,*AT(const css_shadow_t *,b,f.at));
    case CSS_TYPE_FILTER:return same_filter(*AT(const css_filter_t *,a,f.at),*AT(const css_filter_t *,b,f.at));
    case CSS_TYPE_TRANSFORM:case CSS_TYPE_TRANSLATE:case CSS_TYPE_ROTATE:case CSS_TYPE_SCALE:return same_transform(*AT(const css_transform_t *,a,f.at),*AT(const css_transform_t *,b,f.at));
    case CSS_TYPE_POSITIONS:case CSS_TYPE_BG_SIZES:return same_places(*AT(const css_pos_list_t *,a,f.at),*AT(const css_pos_list_t *,b,f.at));
    case CSS_TYPE_CLIP_PATH:return same_clip(*AT(const css_clip_t *,a,f.at),*AT(const css_clip_t *,b,f.at));
    case CSS_TYPE_PAINT:{const char *x=*AT(const char *,a,f.at),*y=*AT(const char *,b,f.at);return x==y||(x&&y&&!strcmp(x,y));}
    case CSS_TYPE_RADIUS:return same_len(AT(css_len_t,a,f.at),AT(css_len_t,b,f.at))&&same_len(AT(css_len_t,a,f.at)+1,AT(css_len_t,b,f.at)+1);
    case CSS_TYPE_ORIGIN:return same_len(&a->origin_x,&b->origin_x)&&same_len(&a->origin_y,&b->origin_y)&&a->origin_z==b->origin_z;
    case CSS_TYPE_PAIR:return same_len(AT(css_len_t,a,f.at),AT(css_len_t,b,f.at))&&same_len(AT(css_len_t,a,f.at2),AT(css_len_t,b,f.at2));
    default:break;
    }
    if(f.size==sizeof(css_len_t))return same_len(AT(css_len_t,a,f.at),AT(css_len_t,b,f.at));
    return !memcmp(AT(char,a,f.at),AT(char,b,f.at),f.size)&&(!f.size2||!memcmp(AT(char,a,f.at2),AT(char,b,f.at2),f.size2));
}
static int between(css_style_t *o,int p,const css_style_t *a,const css_style_t *b,double t,web_arena_t *m){
    int type;css_field_t f=css_field(p,&type);
#define LIST(type) *AT(const type *,a,f.at),*AT(const type *,b,f.at)
    switch(type){
    case CSS_TYPE_COLOR:case CSS_TYPE_COLOR_AUTO:
        if((p==CSS_P_ACCENT&&(!a->accent_set||!b->accent_set))||(p==CSS_P_CARET_COLOR&&(!a->caret_set||!b->caret_set)))return 0;
        if(p==CSS_P_TEXT_FILL&&(a->text_fill_set||b->text_fill_set)){o->text_fill=mix_color(a->text_fill_set?current(a,a->text_fill):a->color,b->text_fill_set?current(b,b->text_fill):b->color,t);o->text_fill_set=1;return 1;}
        *AT(css_color_t,o,f.at)=mix_color(current(a,*AT(css_color_t,a,f.at)),current(b,*AT(css_color_t,b,f.at)),t);return 1;
    case CSS_TYPE_SHADOW:*AT(const css_shadow_t *,o,f.at)=mix_shadow(a,*AT(const css_shadow_t *,a,f.at),b,*AT(const css_shadow_t *,b,f.at),t,m);return 1;
    case CSS_TYPE_FILTER:return mix_filter(a,*AT(const css_filter_t *,a,f.at),b,*AT(const css_filter_t *,b,f.at),t,m,AT(const css_filter_t *,o,f.at));
    case CSS_TYPE_TRANSFORM:case CSS_TYPE_TRANSLATE:case CSS_TYPE_ROTATE:case CSS_TYPE_SCALE:return mix_transform(AT(const css_transform_t *,o,f.at),LIST(css_transform_t),t,m);
    case CSS_TYPE_POSITIONS:case CSS_TYPE_BG_SIZES:return mix_places(LIST(css_pos_list_t),t,m,AT(const css_pos_list_t *,o,f.at));
    case CSS_TYPE_CLIP_PATH:return mix_clip(LIST(css_clip_t),t,m,AT(const css_clip_t *,o,f.at));
    case CSS_TYPE_PAINT:{
        css_color_t x,y;if((p!=CSS_P_FILL&&p!=CSS_P_STROKE)||!paint_color(a,*AT(const char *,a,f.at),&x)||!paint_color(b,*AT(const char *,b,f.at),&y))return 0;
        char text[20];x=mix_color(x,y,t);int n=snprintf(text,sizeof(text),"#%06x%02x",x&0xffffff,x>>24);*AT(const char *,o,f.at)=web_arena_strndup(m,text,(size_t)n);return 1;}
    case CSS_TYPE_RADIUS:for(int i=0;i<2;i++)if(!mix_len(AT(css_len_t,o,f.at)+i,AT(css_len_t,a,f.at)+i,AT(css_len_t,b,f.at)+i,t))return 0;return 1;
    case CSS_TYPE_ORIGIN:{css_len_t h={.pct=50},x=a->origin_set?a->origin_x:h,y=a->origin_set?a->origin_y:h,z=b->origin_set?b->origin_x:h,w=b->origin_set?b->origin_y:h;o->origin_set=1;o->origin_z=lerp(a->origin_z,b->origin_z,t);return mix_len(&o->origin_x,&x,&z,t)&&mix_len(&o->origin_y,&y,&w,t);}
    case CSS_TYPE_PAIR:return mix_len(AT(css_len_t,o,f.at),AT(css_len_t,a,f.at),AT(css_len_t,b,f.at),t)&&mix_len(AT(css_len_t,o,f.at2),AT(css_len_t,a,f.at2),AT(css_len_t,b,f.at2),t);
    case CSS_TYPE_WEIGHT:{int w=(int)lround(a->font_weight+(b->font_weight-a->font_weight)*t);o->font_weight=(short)(w<1?1:w>1000?1000:w);return 1;}
    case CSS_TYPE_INT:o->order=(int)lround(a->order+(b->order-a->order)*t);return 1;
    case CSS_TYPE_INT_AUTO:if(p!=CSS_P_Z_INDEX||!a->z_set||!b->z_set)return 0;o->z_set=1;o->z_index=(int)lround(a->z_index+((double)b->z_index-a->z_index)*t);return 1;
    case CSS_TYPE_KW:if(p==CSS_P_VISIBILITY&&(a->visibility==0)!=(b->visibility==0)){o->visibility=t<=0?a->visibility:t>=1?b->visibility:0;return 1;}return 0;
    default:break;
    }
    if(!css_animatable(p))return 0;
    if(f.size==sizeof(css_len_t)){
        css_len_t *q=AT(css_len_t,o,f.at);if(!mix_len(q,AT(css_len_t,a,f.at),AT(css_len_t,b,f.at),t))return 0;
        if(type==CSS_TYPE_LEN_POS||type==CSS_TYPE_SIZE||type==CSS_TYPE_MAX_SIZE||type==CSS_TYPE_GAP){if(q->px<0&&q->pct<=0)q->px=0;if(q->pct<0&&q->px<=0)q->pct=0;}
        return 1;
    }
    float v=lerp(*AT(float,a,f.at),*AT(float,b,f.at),t);
    if(type==CSS_TYPE_ALPHA)v=v<0?0:v>1?1:v;
    else if((type==CSS_TYPE_LINE_WIDTH||type==CSS_TYPE_FONT_SIZE||type==CSS_TYPE_NUM)&&v<0)v=0;
    *AT(float,o,f.at)=v;return 1;
}
int css_mix(css_style_t *o,int p,const css_style_t *a,const css_style_t *b,double t,web_arena_t *m){
    css_style_t k=*o;if(between(&k,p,a,b,t,m)){*o=k;return 1;}
    const css_style_t *from=t<0.5?a:b;css_field_t f=css_field(p,NULL);
    memcpy(AT(char,o,f.at),AT(char,from,f.at),f.size);if(f.size2)memcpy(AT(char,o,f.at2),AT(char,from,f.at2),f.size2);
    return 0;
}
/* ---- a copy to keep ---- */
#define LIST_COPY(type,field,more) do{const type *from_=o->field,**tail_=&o->field;o->field=NULL;for(;from_;from_=from_->next){type *k=WEB_NEW(a,type);if(!k)return;*k=*from_;k->next=NULL;more;*tail_=k;tail_=&k->next;}}while(0)
static const char *text(web_arena_t *a,const char *t){return t?web_arena_strndup(a,t,strlen(t)):NULL;}
void css_keep(css_style_t *o,const css_style_t *from,web_arena_t *a){
    *o=*from;
    LIST_COPY(css_shadow_t,box_shadow,);LIST_COPY(css_shadow_t,text_shadow,);LIST_COPY(css_filter_t,filter,k->url=text(a,k->url));LIST_COPY(css_filter_t,backdrop,k->url=text(a,k->url));
    LIST_COPY(css_transform_t,transform,);LIST_COPY(css_transform_t,translate,);LIST_COPY(css_transform_t,rotate,);LIST_COPY(css_transform_t,scale,);
    LIST_COPY(css_pos_list_t,bg_position,);LIST_COPY(css_pos_list_t,bg_size,);LIST_COPY(css_pos_list_t,object_position,);LIST_COPY(css_pos_list_t,perspective_origin,);LIST_COPY(css_pos_list_t,mask_position,);LIST_COPY(css_pos_list_t,mask_size,);
    if(o->clip_path){css_clip_t *k=WEB_NEW(a,css_clip_t);if(!k)return;*k=*o->clip_path;o->clip_path=k;if(k->count){css_len_t *q=WEB_NEW_N(a,css_len_t,k->count*2);if(!q){k->count=0;return;}memcpy(q,k->points,sizeof(*q)*k->count*2);k->points=q;}}
    o->fill=text(a,o->fill);o->stroke=text(a,o->stroke);o->dasharray=text(a,o->dasharray);o->marker_start=text(a,o->marker_start);o->marker_mid=text(a,o->marker_mid);o->marker_end=text(a,o->marker_end);
    o->vars=NULL;
}
