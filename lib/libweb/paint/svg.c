/* SVG: a tree of shapes made from the DOM with the styles of the page, and
 * its drawing. Interface: paint.h. No scripts or foreignObject. */
#include "paint.h"
#include <lexbor/dom/interfaces/text.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { NODE_GROUP, NODE_SHAPE, NODE_TEXT, NODE_IMAGE };
enum { PAINT_NONE, PAINT_COLOR, PAINT_GRADIENT, PAINT_PATTERN };
typedef struct node node_t;
typedef struct { css_image_t stops; uint8_t radial,user,spread; web_matrix_t m; float v[6]; } grade_t; /* v: x1 y1 x2 y2, or cx cy r fx fy fr */
typedef struct { node_t *first; uint8_t user,content_user; web_matrix_t m; float x,y,w,h; float box[4],ratio; } pattern_t; /* box: its viewBox */
typedef struct { uint8_t type; uint32_t color; const grade_t *grade; const pattern_t *pattern; } paint_t;
typedef struct { float x,y,dx,dy; uint8_t has_x,has_y; const char *text; size_t length; const css_style_t *style; paint_t fill,stroke; } span_t;
struct node {
    node_t *next,*first; uint8_t type,even,clip_even,mask_user,clip_user,still; const css_style_t *style; web_matrix_t m; web_path_t path;
    paint_t fill,stroke; node_t *clip,*mask,*marker[3]; web_svg_filter_t *filter; float mask_box[4];
    span_t *spans; unsigned span_count;
    const char *href; const lxb_dom_node_t *dom; float x,y,w,h; /* images; for markers the reference point and size */
    float view[4]; uint8_t align,slice,scaled; /* of a marker */
};
/* An <svg> or a <symbol> with a viewBox that takes a whole drawing without one: only layout gives its size. */
typedef struct filler { struct filler *next; node_t *node; web_matrix_t around; float view[4]; uint8_t align,slice; } filler_t;
struct web_svg { web_arena_t own; filler_t *fillers; css_styler_t *styler; css_sheet_t **sheets; size_t sheet_count; lxb_html_document_t *doc; node_t *root; float w,h,view[4]; uint8_t has_w,has_h,has_view,align,slice,pct; };
typedef struct { css_styler_t *s; web_arena_t *a; const lxb_dom_node_t *top; const web_host_t *host; float vw,vh; web_svg_t *open; /* vw, vh are only a guess of its size */ int depth; unsigned count; const lxb_dom_node_t *busy[16]; unsigned busy_count; } make_t;

/* ---- attributes ---- */
static const char *attr(const lxb_dom_node_t *n,const char *name,size_t *k){*k=0;return css_attr(n,name,k);}
static const char *href_of(const lxb_dom_node_t *n,size_t *k){const char *v=attr(n,"href",k);return v?v:attr(n,"xlink:href",k);}
static int tag_is(const lxb_dom_node_t *n,const char *name){size_t k;const char *t=(const char *)lxb_dom_element_local_name(lxb_dom_interface_element((lxb_dom_node_t *)(uintptr_t)n),&k);return t&&css_word(t,k,name);}
static float length_of(const char *v,size_t k,float base,float em,float other){
    char b[40];if(!v||!k||k>39)return other;
    memcpy(b,v,k);b[k]=0;char *e;double d=strtod(b,&e);if(e==b||!isfinite(d))return other;
    while(*e==' ')e++;
    if(*e=='%')d*=base/100;else if(!strncasecmp(e,"px",2)||!*e){}else if(!strncasecmp(e,"em",2))d*=em;else if(!strncasecmp(e,"ex",2))d*=em/2;else if(!strncasecmp(e,"rem",3))d*=16;else if(!strncasecmp(e,"pt",2))d*=4.0/3;else if(!strncasecmp(e,"pc",2))d*=16;else if(!strncasecmp(e,"in",2))d*=96;else if(!strncasecmp(e,"cm",2))d*=96/2.54;else if(!strncasecmp(e,"mm",2))d*=96/25.4;
    return (float)d;
}
static float number(const lxb_dom_node_t *n,const char *name,float base,float em,float other){size_t k;const char *v=attr(n,name,&k);return length_of(v,k,base,em,other);}
static unsigned numbers(const char *v,size_t k,float *o,unsigned max){
    unsigned n=0;const char *p=v,*end=v+k;
    while(p<end&&n<max){while(p<end&&strchr(" ,\t\r\n",*p))p++;if(p>=end)break;char b[40];size_t i=0;const char *q=p;while(q<end&&i<39&&(strchr("0123456789.eE",*q)||((*q=='-'||*q=='+')&&(q==p||q[-1]=='e'||q[-1]=='E'))))b[i++]=*q++;b[i]=0;char *e;float f=strtof(b,&e);if(e==b)break;o[n++]=f;p+=e-b;while(p<end&&*p=='%'){o[n-1]/=100;p++;}}
    return n;
}
static web_matrix_t transform(const char *v,size_t k){
    web_matrix_t m=WEB_IDENTITY;const char *p=v,*end=v+k;
    while(p<end){
        while(p<end&&!((*p|32)>='a'&&(*p|32)<='z'))p++;
        const char *s=p;while(p<end&&*p!='(')p++;
        size_t n=(size_t)(p-s);while(n&&s[n-1]==' ')n--;
        const char *in=p<end?p+1:p;while(p<end&&*p!=')')p++;
        float a[6]={0};unsigned c=in<p?numbers(in,(size_t)(p-in),a,6):0;if(!c)break;
        web_matrix_t t=WEB_IDENTITY;double r=a[0]*3.14159265358979/180;
        if(css_word(s,n,"matrix")&&c==6)t=(web_matrix_t){a[0],a[1],a[2],a[3],a[4],a[5]};
        else if(css_word(s,n,"translate")){t.e=a[0];t.f=c>1?a[1]:0;}
        else if(css_word(s,n,"scale")){t.a=a[0];t.d=c>1?a[1]:a[0];}
        else if(css_word(s,n,"rotate")){t=(web_matrix_t){cos(r),sin(r),-sin(r),cos(r),0,0};if(c>2)t=web_matrix_mul(web_matrix_mul((web_matrix_t){1,0,0,1,a[1],a[2]},t),(web_matrix_t){1,0,0,1,-a[1],-a[2]});}
        else if(css_word(s,n,"skewx"))t.c=tan(r);else if(css_word(s,n,"skewy"))t.b=tan(r);
        m=web_matrix_mul(m,t);if(p<end)p++;
    }
    return m;
}
static void aspect(const lxb_dom_node_t *n,uint8_t *align,uint8_t *slice){ /* align: x + 3*y, 9: stretched */
    size_t k;const char *v=attr(n,"preserveaspectratio",&k);if(!v)v=attr(n,"preserveAspectRatio",&k);*align=4;*slice=0;if(!v)return;
    char b[64];if(k>63)k=63;memcpy(b,v,k);b[k]=0;if(strstr(b,"none")){*align=9;return;}
    *align=(uint8_t)((strstr(b,"xMin")?0:strstr(b,"xMax")?2:1)+3*(strstr(b,"YMin")?0:strstr(b,"YMax")?2:1));*slice=strstr(b,"slice")!=NULL;
}
static web_matrix_t fit(const float view[4],int align,int slice,float w,float h){
    if(view[2]<=0||view[3]<=0)return (web_matrix_t)WEB_IDENTITY;
    float sx=w/view[2],sy=h/view[3];if(align==9)return (web_matrix_t){sx,0,0,sy,-view[0]*sx,-view[1]*sy};
    float s=slice?max_f(sx,sy):min_f(sx,sy),x=(w-view[2]*s)*(float)(align%3)/2,y=(h-view[3]*s)*(float)(align/3)/2;return (web_matrix_t){s,0,0,s,x-view[0]*s,y-view[1]*s};
}
static int view_of(const lxb_dom_node_t *n,float v[4]){size_t k;const char *a=attr(n,"viewbox",&k);if(!a)a=attr(n,"viewBox",&k);return a&&numbers(a,k,v,4)==4&&v[2]>0&&v[3]>0;}
static const lxb_dom_node_t *by_id(make_t *c,const char *id,size_t n){
    const lxb_dom_node_t *top=c->top;if(!n)return NULL;
    for(const lxb_dom_node_t *k=top;k;){
        if(k->type==LXB_DOM_NODE_TYPE_ELEMENT){size_t m;const char *v=css_attr(k,"id",&m);if(v&&m==n&&!memcmp(v,id,n))return k;}
        if(k->first_child){k=k->first_child;continue;}
        while(k&&k!=top&&!k->next)k=k->parent;
        if(!k||k==top)break;
        k=k->next;
    }
    return NULL;
}
static const lxb_dom_node_t *url_of(make_t *c,const char *v,size_t k){ /* url(#id) */
    const char *e=v+k;while(v<e&&*v==' ')v++;
    if(e-v<6||strncasecmp(v,"url(",4))return NULL;
    v+=4;while(v<e&&(*v==' '||*v=='"'||*v=='\''))v++;
    while(v<e&&*v!='#'&&*v!=')')v++;
    if(v>=e||*v!='#')return NULL;
    const char *s=++v;while(v<e&&*v!=')'&&*v!='"'&&*v!='\'')v++;
    return by_id(c,s,(size_t)(v-s));
}
/* ---- building ---- */
static node_t *element(make_t *,const lxb_dom_node_t *,const css_style_t *,int referenced);
static css_style_t *style_of(make_t *c,const lxb_dom_node_t *n,const css_style_t *up){size_t k=0;const char *s=css_attr(n,"style",&k);return css_styler_style(c->s,n,0,up,s,k,c->a);}
static node_t *children(make_t *c,const lxb_dom_node_t *n,const css_style_t *s){
    node_t *first=NULL,**tail=&first;for(const lxb_dom_node_t *k=n->first_child;k;k=k->next)if(k->type==LXB_DOM_NODE_TYPE_ELEMENT){*tail=element(c,k,s,0);if(*tail)tail=&(*tail)->next;}
    return first;
}
static void enter_around(make_t *c,const lxb_dom_node_t *n,int in){ /* selectors of a referenced element see its real parents */
    const lxb_dom_node_t *v[64];int k=0;for(const lxb_dom_node_t *p=n->parent;p&&p->type==LXB_DOM_NODE_TYPE_ELEMENT&&k<64;p=p->parent)v[k++]=p;
    if(in)while(k--)css_styler_enter(c->s,v[k]);else for(int i=0;i<k;i++)css_styler_leave(c->s,v[i]);
}
static int begin(make_t *c,const lxb_dom_node_t *n){if(c->busy_count==16)return 0;for(unsigned i=0;i<c->busy_count;i++)if(c->busy[i]==n)return 0;c->busy[c->busy_count++]=n;return 1;}
static void gradient(make_t *c,const lxb_dom_node_t *n,grade_t *g,int depth){
    size_t k;const char *v=href_of(n,&k);
    if(v&&k>1&&*v=='#'&&depth<8){const lxb_dom_node_t *o=by_id(c,v+1,k-1);if(o&&o!=n)gradient(c,o,g,depth+1);}
    if(depth==0)g->radial=(uint8_t)tag_is(n,"radialgradient");
    if((v=attr(n,"gradientunits",&k))||(v=attr(n,"gradientUnits",&k)))g->user=(uint8_t)css_word(v,k,"userspaceonuse");
    if((v=attr(n,"gradienttransform",&k))||(v=attr(n,"gradientTransform",&k)))g->m=transform(v,k);
    if((v=attr(n,"spreadmethod",&k))||(v=attr(n,"spreadMethod",&k)))g->spread=css_word(v,k,"repeat")?WEB_SPREAD_REPEAT:css_word(v,k,"reflect")?WEB_SPREAD_REFLECT:WEB_SPREAD_PAD;
    static const char *const lin[]={"x1","y1","x2","y2"},*const rad[]={"cx","cy","r","fx","fy","fr"};
    float bw=g->user?c->vw:1,bh=g->user?c->vh:1;
    for(int i=0;i<(g->radial?6:4);i++){const char *name=g->radial?rad[i]:lin[i];if((v=attr(n,name,&k)))g->v[i]=length_of(v,k,i==1||i==3+g->radial?bh:bw,16,g->v[i]);}
    unsigned count=0;for(const lxb_dom_node_t *s=n->first_child;s;s=s->next)if(s->type==LXB_DOM_NODE_TYPE_ELEMENT&&tag_is(s,"stop"))count++;
    if(!count)return;
    css_stop_t *st=WEB_NEW_N(c->a,css_stop_t,count);if(!st)return;
    unsigned i=0;float last=0;const css_style_t *up=css_styler_initial(c->s);css_style_t *own=style_of(c,n,up);if(own)up=own;
    for(const lxb_dom_node_t *s=n->first_child;s;s=s->next)if(s->type==LXB_DOM_NODE_TYPE_ELEMENT&&tag_is(s,"stop")){
        const css_style_t *q=style_of(c,s,up);if(!q)break;
        float at=0;v=attr(s,"offset",&k);if(v)numbers(v,k,&at,1);
        at=max_f(last,max_f(0,min_f(1,at)));last=at;
        st[i].color=(q->stop_color&0xffffff)|(uint32_t)((float)(q->stop_color>>24)*q->stop_opacity+0.5f)<<24;st[i].pos.px=at;st[i++].has_pos=1;
    }
    g->stops.stops=st;g->stops.stop_count=i;
}
static paint_t paint_of(make_t *c,const char *v,const css_style_t *s,int fill){
    paint_t p={0};if(!v){p.type=fill?PAINT_COLOR:PAINT_NONE;p.color=0xff000000;return p;}
    size_t k=strlen(v);while(k&&*v==' '){v++;k--;}
    if(css_word(v,k,"none"))return p;
    if(css_word(v,k,"currentcolor")||css_word(v,k,"context-fill")||css_word(v,k,"context-stroke")){p.type=PAINT_COLOR;p.color=s->color;return p;}
    if(k>4&&!strncasecmp(v,"url(",4)){
        const lxb_dom_node_t *n=url_of(c,v,k);
        if(n&&(tag_is(n,"lineargradient")||tag_is(n,"radialgradient"))){
            grade_t *g=WEB_NEW(c->a,grade_t);if(!g)return p;
            g->m=(web_matrix_t)WEB_IDENTITY;if(tag_is(n,"radialgradient")){g->v[0]=g->v[1]=g->v[2]=0.5f;g->v[3]=g->v[4]=NAN;}else g->v[2]=1;
            size_t m;if((attr(n,"gradientUnits",&m)||attr(n,"gradientunits",&m))&&tag_is(n,"radialgradient")){const char *u=attr(n,"gradientunits",&m);if(!u)u=attr(n,"gradientUnits",&m);if(css_word(u,m,"userspaceonuse")){g->v[0]=c->vw/2;g->v[1]=c->vh/2;g->v[2]=(c->vw+c->vh)/4;}}
            g->radial=(uint8_t)tag_is(n,"radialgradient");gradient(c,n,g,0);if(!g->stops.stop_count)return p;
            p.type=PAINT_GRADIENT;p.grade=g;return p;
        }
        if(n&&tag_is(n,"pattern")&&begin(c,n)){
            pattern_t *q=WEB_NEW(c->a,pattern_t);if(q){
                size_t m;const char *u=attr(n,"patternunits",&m);if(!u)u=attr(n,"patternUnits",&m);
                q->user=(uint8_t)(u&&css_word(u,m,"userspaceonuse"));u=attr(n,"patterncontentunits",&m);if(!u)u=attr(n,"patternContentUnits",&m);
                q->content_user=(uint8_t)!(u&&css_word(u,m,"objectboundingbox"));u=attr(n,"patterntransform",&m);if(!u)u=attr(n,"patternTransform",&m);
                q->m=u?transform(u,m):(web_matrix_t)WEB_IDENTITY;float bw=q->user?c->vw:1,bh=q->user?c->vh:1;
                q->x=number(n,"x",bw,16,0);q->y=number(n,"y",bh,16,0);q->w=number(n,"width",bw,16,0);q->h=number(n,"height",bh,16,0);if(!view_of(n,q->box))q->box[2]=0;
                enter_around(c,n,1);const css_style_t *st=style_of(c,n,css_styler_initial(c->s));if(st){css_styler_enter(c->s,n);q->first=children(c,n,st);css_styler_leave(c->s,n);}
                enter_around(c,n,0);if(q->w>0&&q->h>0){p.type=PAINT_PATTERN;p.pattern=q;}
            }
            c->busy_count--;return p;
        }
        const char *e=memchr(v,')',k);if(!e)return p;
        k-=(size_t)(e+1-v);v=e+1;while(k&&*v==' '){v++;k--;}
        if(!k||css_word(v,k,"none"))return p;
    }
    css_env_t e={.em=s->font_size,.rem=16,.current=s->color,.vars=s->vars,.arena=c->a};if(css_parse_color(v,k,&e,&p.color))p.type=PAINT_COLOR;
    return p;
}
static void shape(make_t *c,const lxb_dom_node_t *n,node_t *o,float em){
    web_path_t *p=&o->path;float w=c->vw,h=c->vh,d=hypotf(w,h)/1.41421356f;size_t k;
    if(tag_is(n,"path")){const char *v=attr(n,"d",&k);if(v)web_path_parse(p,v,k);}
    else if(tag_is(n,"rect")){
        float x=number(n,"x",w,em,0),y=number(n,"y",h,em,0),a=number(n,"width",w,em,-1),b=number(n,"height",h,em,-1),rx=number(n,"rx",w,em,-1),ry=number(n,"ry",h,em,-1);
        if(a<0)a=css_len(&o->style->width,w);
        if(b<0)b=css_len(&o->style->height,h);
        if(rx<0)rx=ry;
        if(ry<0)ry=rx;
        rx=max_f(0,min_f(rx,a/2));ry=max_f(0,min_f(ry,b/2));float r[8]={rx,ry,rx,ry,rx,ry,rx,ry};if(a>0&&b>0)web_path_round_rect(p,x,y,a,b,r);
    }else if(tag_is(n,"circle")||tag_is(n,"ellipse")){
        float cx=number(n,"cx",w,em,0),cy=number(n,"cy",h,em,0),rx,ry;if(tag_is(n,"circle"))rx=ry=number(n,"r",d,em,0);else{rx=number(n,"rx",w,em,-1);ry=number(n,"ry",h,em,-1);if(rx<0)rx=ry;if(ry<0)ry=rx;}
        if(rx>0&&ry>0){web_path_arc(p,cx,cy,rx,ry,0,0,6.28318531f,0);web_path_close(p);}
    }else if(tag_is(n,"line")){web_path_move(p,number(n,"x1",w,em,0),number(n,"y1",h,em,0));web_path_line(p,number(n,"x2",w,em,0),number(n,"y2",h,em,0));o->fill.type=PAINT_NONE;}
    else{
        const char *v=attr(n,"points",&k);if(!v)return;
        float *q=malloc((k/2+2)*sizeof(*q));if(!q)return;
        unsigned m=numbers(v,k,q,(unsigned)(k/2+2));for(unsigned i=0;i+1<m;i+=2){if(i)web_path_line(p,q[i],q[i+1]);else web_path_move(p,q[0],q[1]);}
        if(tag_is(n,"polygon"))web_path_close(p);
        free(q);
    }
    /* into the arena, like everything else of the drawing */
    web_path_t own=*p;uint8_t *cmd=web_arena_alloc(c->a,own.count+1);float *v=WEB_NEW_N(c->a,float,own.used+1);if(!cmd||!v)own.count=own.used=0;
    if(own.count){memcpy(cmd,own.cmd,own.count);memcpy(v,own.v,own.used*sizeof(*v));}
    web_path_free(p);*p=(web_path_t){.cmd=cmd,.v=v,.count=own.count,.used=own.used};
}
static void spans(make_t *c,const lxb_dom_node_t *n,const css_style_t *s,node_t *o,unsigned *cap,int *space){
    float em=s->font_size,v[1];size_t k;const char *a;span_t start={0};
    if((a=attr(n,"x",&k))){start.has_x=1;start.x=memchr(a,'%',k)?number(n,"x",c->vw,em,0):numbers(a,k,v,1)?length_of(a,k,c->vw,em,v[0]):0;}
    if((a=attr(n,"y",&k))){start.has_y=1;start.y=memchr(a,'%',k)?number(n,"y",c->vh,em,0):numbers(a,k,v,1)?length_of(a,k,c->vh,em,v[0]):0;}
    if((a=attr(n,"dx",&k)))start.dx=length_of(a,k,c->vw,em,numbers(a,k,v,1)?v[0]:0);
    if((a=attr(n,"dy",&k)))start.dy=length_of(a,k,c->vh,em,numbers(a,k,v,1)?v[0]:0);
    paint_t fill=paint_of(c,s->fill,s,1),stroke=paint_of(c,s->stroke,s,0);int keep=s->white_space==CSS_WS_PRE||s->white_space==CSS_WS_PRE_WRAP;
    for(const lxb_dom_node_t *t=n->first_child;t;t=t->next){
        if(t->type==LXB_DOM_NODE_TYPE_ELEMENT){
            if(!tag_is(t,"tspan")&&!tag_is(t,"a")&&!tag_is(t,"textpath"))continue;
            const css_style_t *q=style_of(c,t,s);if(!q||q->display==CSS_D_NONE||tag_is(t,"textpath"))continue;
            css_styler_enter(c->s,t);spans(c,t,q,o,cap,space);css_styler_leave(c->s,t);continue;
        }
        if(t->type!=LXB_DOM_NODE_TYPE_TEXT)continue;
        const lexbor_str_t *d=&lxb_dom_interface_text((lxb_dom_node_t *)(uintptr_t)t)->char_data.data;char *w=web_arena_alloc(c->a,d->length+1);size_t m=0;if(!w)return;
        for(size_t i=0;i<d->length;i++){char q=(char)d->data[i];if(q==' '||q=='\n'||q=='\t'||q=='\r'){if(!keep&&*space)continue;*space=1;q=' ';}else *space=0;w[m++]=q;}
        if(!m)continue;
        if(o->span_count==*cap){unsigned z=*cap?*cap*2:4;span_t *g=WEB_NEW_N(c->a,span_t,z);if(!g)return;if(o->span_count)memcpy(g,o->spans,o->span_count*sizeof(*g));o->spans=g;*cap=z;}
        start.text=w;start.length=m;start.style=s;start.fill=fill;start.stroke=stroke;o->spans[o->span_count++]=start;start=(span_t){0};
    }
}
static node_t *reference(make_t *c,const char *v,size_t k,const char *tag,const css_style_t *s,const lxb_dom_node_t **found){
    const lxb_dom_node_t *n=url_of(c,v,k);if(!n||!tag_is(n,tag)||!begin(c,n))return NULL;
    *found=n;node_t *g=WEB_NEW(c->a,node_t);enter_around(c,n,1);const css_style_t *st=g?style_of(c,n,css_styler_initial(c->s)):NULL;(void)s;
    if(st){g->style=st;g->m=(web_matrix_t)WEB_IDENTITY;css_styler_enter(c->s,n);g->first=children(c,n,st);css_styler_leave(c->s,n);size_t m;const char *t=attr(n,"transform",&m);if(t)g->m=transform(t,m);}
    enter_around(c,n,0);c->busy_count--;return st?g:NULL;
}
static void marker(make_t *c,node_t *o,int i,const char *v,const css_style_t *s){
    const lxb_dom_node_t *n;if(!v||css_word(v,strlen(v),"none"))return;
    node_t *g=reference(c,v,strlen(v),"marker",s,&n);if(!g)return;
    g->x=number(n,"refx",1,16,number(n,"refX",1,16,0));g->y=number(n,"refy",1,16,number(n,"refY",1,16,0));g->w=number(n,"markerwidth",1,16,number(n,"markerWidth",1,16,3));g->h=number(n,"markerheight",1,16,number(n,"markerHeight",1,16,3));
    size_t k;const char *u=attr(n,"markerunits",&k);if(!u)u=attr(n,"markerUnits",&k);g->scaled=(uint8_t)!(u&&css_word(u,k,"userspaceonuse"));if(!view_of(n,g->view))g->view[2]=0;
    aspect(n,&g->align,&g->slice);u=attr(n,"orient",&k);g->still=(uint8_t)!(u&&k>=4&&!strncasecmp(u,"auto",4));g->even=u&&css_word(u,k,"auto-start-reverse");g->mask_box[0]=g->still&&u?strtof(u,NULL):0;o->marker[i]=g;
}
static node_t *element(make_t *c,const lxb_dom_node_t *n,const css_style_t *up,int referenced){
    static const char *const never[]={"defs","symbol","clippath","mask","marker","pattern","lineargradient","radialgradient","style","script","title","desc","metadata","filter","foreignobject","animate","animatetransform","animatemotion","set"};
    if(c->depth>=100||c->count>100000)return NULL;
    if(!referenced)for(size_t i=0;i<sizeof(never)/sizeof(*never);i++)if(tag_is(n,never[i]))return NULL;
    css_style_t *s=style_of(c,n,up);if(!s||s->display==CSS_D_NONE)return NULL;
    node_t *o=WEB_NEW(c->a,node_t);if(!o)return NULL;
    c->depth++;c->count++;o->style=s;o->dom=n;o->m=(web_matrix_t)WEB_IDENTITY;size_t k;const char *v;float em=s->font_size;
    if(s->transform||s->translate||s->rotate||s->scale){
        /* turns around 0,0 of the drawing unless it is said otherwise */
        float ox=s->origin_set?css_len(&s->origin_x,c->vw):0,oy=s->origin_set?css_len(&s->origin_y,c->vh):0;const css_transform_t *lists[4]={s->translate,s->rotate,s->scale,s->transform};o->m.e=ox;o->m.f=oy;
        double q[16];css_mat_one(q);for(int i=0;i<4;i++)css_transform_apply(q,lists[i],c->vw,c->vh);
        o->m=web_matrix_mul(o->m,(web_matrix_t){q[0],q[1],q[4],q[5],q[12],q[13]});
        o->m=web_matrix_mul(o->m,(web_matrix_t){1,0,0,1,-ox,-oy});
    }else if((v=attr(n,"transform",&k)))o->m=transform(v,k);
    css_styler_enter(c->s,n);
    if(tag_is(n,"g")||tag_is(n,"a")||tag_is(n,"switch")||referenced==2){
        if(tag_is(n,"switch")){for(const lxb_dom_node_t *t=n->first_child;t&&!o->first;t=t->next)if(t->type==LXB_DOM_NODE_TYPE_ELEMENT&&!css_attr(t,"systemlanguage",NULL)&&!css_attr(t,"systemLanguage",NULL))o->first=element(c,t,s,0);}
        else o->first=children(c,n,s);
    }else if(tag_is(n,"svg")||tag_is(n,"symbol")){
        float w=number(n,"width",c->vw,em,c->vw),h=number(n,"height",c->vh,em,c->vh),x=tag_is(n,"svg")?number(n,"x",c->vw,em,0):0,y=tag_is(n,"svg")?number(n,"y",c->vh,em,0):0,view[4],kw=c->vw,kh=c->vh;uint8_t a,z;
        o->m=web_matrix_mul(o->m,(web_matrix_t){1,0,0,1,x,y});web_svg_t *open=c->open;if(w!=kw||h!=kh||x||y)c->open=NULL;c->vw=w;c->vh=h;
        if(view_of(n,view)){
            aspect(n,&a,&z);filler_t *q=c->open?WEB_NEW(c->a,filler_t):NULL;
            if(q){*q=(filler_t){.next=c->open->fillers,.node=o,.around=o->m,.align=a,.slice=z};memcpy(q->view,view,sizeof(view));c->open->fillers=q;}
            o->m=web_matrix_mul(o->m,fit(view,a,z,w,h));c->open=NULL;c->vw=view[2];c->vh=view[3];
        }
        o->first=children(c,n,s);c->vw=kw;c->vh=kh;c->open=open;
    }else if(tag_is(n,"use")){
        v=href_of(n,&k);const lxb_dom_node_t *t=v&&k>1&&*v=='#'?by_id(c,v+1,k-1):NULL,*top=c->top;css_styler_t *own=c->s;const char *part=v&&!t?memchr(v,'#',k):NULL;
        if(part&&part>v&&c->host&&c->host->drawing){ /* of another file, with the styles of that one */
            char *u=web_arena_strndup(c->a,v,(size_t)(part-v));const web_svg_t *g=u?c->host->drawing(c->host->ctx,u):NULL;
            if(g&&g->doc){c->top=lxb_dom_interface_node(g->doc);t=by_id(c,part+1,k-(size_t)(part+1-v));if(t)c->s=g->styler;else c->top=top;}
        }
        if(t&&begin(c,t)){
            float kw=c->vw,kh=c->vh;web_svg_t *open=c->open;o->m=web_matrix_mul(o->m,(web_matrix_t){1,0,0,1,number(n,"x",c->vw,em,0),number(n,"y",c->vh,em,0)});
            if(tag_is(t,"symbol")||tag_is(t,"svg")){c->vw=number(n,"width",c->vw,em,c->vw);c->vh=number(n,"height",c->vh,em,c->vh);if(c->vw!=kw||c->vh!=kh)c->open=NULL;}
            css_styler_leave(own,n);enter_around(c,t,1);o->first=element(c,t,s,1);enter_around(c,t,0);css_styler_enter(own,n);c->vw=kw;c->vh=kh;c->open=open;c->busy_count--;
        }
        c->top=top;c->s=own;
    }else if(tag_is(n,"text")){unsigned cap=0;int space=1;o->type=NODE_TEXT;spans(c,n,s,o,&cap,&space);}
    else if(tag_is(n,"image")){v=href_of(n,&k);o->type=NODE_IMAGE;if(v)o->href=web_arena_strndup(c->a,v,k);o->x=number(n,"x",c->vw,em,0);o->y=number(n,"y",c->vh,em,0);o->w=number(n,"width",c->vw,em,0);o->h=number(n,"height",c->vh,em,0);aspect(n,&o->align,&o->slice);}
    else if(tag_is(n,"path")||tag_is(n,"rect")||tag_is(n,"circle")||tag_is(n,"ellipse")||tag_is(n,"line")||tag_is(n,"polygon")||tag_is(n,"polyline")){
        o->type=NODE_SHAPE;o->fill=paint_of(c,s->fill,s,1);o->stroke=paint_of(c,s->stroke,s,0);o->even=s->fill_rule;o->clip_even=s->clip_rule;shape(c,n,o,em);
        if(s->marker_start||s->marker_mid||s->marker_end){marker(c,o,0,s->marker_start,s);marker(c,o,1,s->marker_mid,s);marker(c,o,2,s->marker_end,s);}
    }
    const lxb_dom_node_t *found;
    if(s->clip_path&&s->clip_path->type==7){v=s->clip_path->text;k=strlen(v);}else v=attr(n,"clip-path",&k);
    if(v&&(o->clip=reference(c,v,k,"clippath",s,&found))){const char *u=attr(found,"clippathunits",&k);if(!u)u=attr(found,"clipPathUnits",&k);o->clip_user=(uint8_t)!(u&&css_word(u,k,"objectboundingbox"));}
    if((v=attr(n,"filter",&k))&&k>5&&!strncasecmp(v,"url(",4)){char *u=web_arena_strndup(c->a,v+4,k-5);if(u){size_t z=strcspn(u,"\"')");if(z==0){u++;z=strcspn(u,"\"')");}u[z]=0;o->filter=web_svg_filter_find(c->top,u,c->a);}}
    else for(const css_filter_t *q=s->filter;q;q=q->next)if(q->fn==CSS_F_URL)o->filter=web_svg_filter_find(c->top,q->url,c->a);
    if((v=attr(n,"mask",&k)))o->mask=reference(c,v,k,"mask",s,&found);
    css_styler_leave(c->s,n);c->depth--;return o;
}
web_svg_t *web_svg_build(css_styler_t *s,const lxb_dom_node_t *n,const css_style_t *style,web_arena_t *a,const web_host_t *host){
    web_svg_t *g=WEB_NEW(a,web_svg_t);if(!g)return NULL;
    const lxb_dom_node_t *top=n;while(top->parent)top=top->parent;
    make_t c={.s=s,.a=a,.top=top,.host=host};size_t k;const char *v=attr(n,"width",&k);g->w=length_of(v,k,0,16,-1);g->has_w=v&&g->w>=0&&!memchr(v,'%',k);v=attr(n,"height",&k);g->h=length_of(v,k,0,16,-1);g->has_h=v&&g->h>=0&&!memchr(v,'%',k);
    g->has_view=(uint8_t)view_of(n,g->view);aspect(n,&g->align,&g->slice);
    /* Without a viewBox the sheet says how large the window of the drawing is; the attributes are in the style too. */
    int cw=css_is_len(&style->width)&&!css_has_pct(&style->width),ch=css_is_len(&style->height)&&!css_has_pct(&style->height);
    c.vw=g->has_view?g->view[2]:cw?css_len(&style->width,0):g->has_w?g->w:300;c.vh=g->has_view?g->view[3]:ch?css_len(&style->height,0):g->has_h?g->h:150;
    if(!g->has_view)c.open=g;
    g->root=WEB_NEW(a,node_t);if(!g->root)return NULL;
    g->root->m=(web_matrix_t)WEB_IDENTITY;g->root->style=style;g->root->first=children(&c,n,style);return g;
}
void web_svg_free(web_svg_t *g){
    if(!g)return;
    if(g->styler)css_styler_destroy(g->styler);for(size_t i=0;i<g->sheet_count;i++)css_sheet_free(g->sheets[i]);
    free(g->sheets);if(g->doc)lxb_html_document_destroy(g->doc);web_arena_t own=g->own;web_arena_free(&own);
}
static const lxb_dom_node_t *find_tag(const lxb_dom_node_t *top,uintptr_t tag,const lxb_dom_node_t *after){
    for(const lxb_dom_node_t *k=after?after:top;k;){
        if(k!=after&&k->type==LXB_DOM_NODE_TYPE_ELEMENT&&k->local_name==tag)return k;
        if(k->first_child){k=k->first_child;continue;}
        while(k&&k!=top&&!k->next)k=k->parent;
        if(!k||k==top)break;
        k=k->next;
    }
    return NULL;
}
web_svg_t *web_svg_parse(const char *text,size_t n){
    lxb_html_document_t *d=lxb_html_document_create();if(!d)return NULL;
    const char *s=text,*end=text+n;while(s+4<end&&strncasecmp(s,"<svg",4))s++; /* past <?xml and the DOCTYPE */
    if(s+4>=end||lxb_html_document_parse(d,(const lxb_char_t *)s,(size_t)(end-s))!=LXB_STATUS_OK){lxb_html_document_destroy(d);return NULL;}
    const lxb_dom_node_t *top=lxb_dom_interface_node(d),*svg=find_tag(top,LXB_TAG_SVG,NULL);css_context_t x={.media={.width=1000,.height=1000,.dppx=1}};css_styler_t *st=svg?css_styler_create(&x):NULL;web_arena_t own={0};web_svg_t *g=NULL;css_sheet_t **sheets=NULL;size_t count=0,cap=0;
    if(!st){lxb_html_document_destroy(d);return NULL;}
    for(const lxb_dom_node_t *k=find_tag(top,LXB_TAG_STYLE,NULL);k;k=find_tag(top,LXB_TAG_STYLE,k)){size_t m=0;lxb_char_t *t=lxb_dom_node_text_content((lxb_dom_node_t *)(uintptr_t)k,&m);css_sheet_t *q=t?css_sheet_parse((const char *)t,m,NULL,0):NULL;if(q&&!WEB_GROW(sheets,cap,count+1)){sheets[count++]=q;css_styler_add(st,q,NULL,NULL);}else css_sheet_free(q);}
    css_styler_finish(st);size_t k=0;const char *in=css_attr(svg,"style",&k);css_style_t *base=css_styler_style(st,svg,0,css_styler_initial(st),in,k,&own);
    if(base){css_styler_enter(st,svg);g=web_svg_build(st,svg,base,&own,NULL);css_styler_leave(st,svg);}
    if(!g){css_styler_destroy(st);for(size_t i=0;i<count;i++)css_sheet_free(sheets[i]);free(sheets);lxb_html_document_destroy(d);web_arena_free(&own);return NULL;}
    g->own=own;g->styler=st;g->sheets=sheets;g->sheet_count=count;g->doc=d;return g;
}
void web_svg_size(const web_svg_t *g,float *w,float *h,float *ratio){*w=g->has_w?g->w:0;*h=g->has_h?g->h:0;*ratio=g->has_view?g->view[2]/g->view[3]:*w>0&&*h>0?*w / *h:0;}
/* ---- drawing ---- */
static void draw(web_paint_t *,const node_t *,web_matrix_t);
static void draw_all(web_paint_t *p,const node_t *n,web_matrix_t m){for(;n;n=n->next)draw(p,n,m);}
typedef void (*span_fn)(void *,const span_t *,float x,float y,float ascent,float descent,float width);
static void each_span(web_fonts_t *,const node_t *,span_fn,void *);
typedef struct { const web_matrix_t *m; float *o; int any; } area_t;
static void span_area(void *ctx,const span_t *s,float x,float y,float a,float d,float w){
    (void)s;area_t *k=ctx;web_path_t q={0};float b[4];web_path_rect(&q,x,y-a,w,a+d);
    if(web_path_bounds(&q,k->m,b)){if(!k->any){memcpy(k->o,b,sizeof(b));k->any=1;}else{k->o[0]=min_f(k->o[0],b[0]);k->o[1]=min_f(k->o[1],b[1]);k->o[2]=max_f(k->o[2],b[2]);k->o[3]=max_f(k->o[3],b[3]);}}
    web_path_free(&q);
}
static int bounds(web_fonts_t *f,const node_t *n,const web_matrix_t *m,float o[4]){ /* of the shapes and, with fonts, of the text in it, without strokes */
    int any=0;web_matrix_t k=web_matrix_mul(*m,n->m);float b[4];
    if(n->type==NODE_SHAPE)return web_path_bounds(&n->path,&k,o);
    if(n->type==NODE_IMAGE){web_path_t p={0};web_path_rect(&p,n->x,n->y,n->w,n->h);any=web_path_bounds(&p,&k,o);web_path_free(&p);return any;}
    if(n->type==NODE_TEXT){area_t a={&k,o,0};if(f)each_span(f,n,span_area,&a);return a.any;}
    for(const node_t *c=n->first;c;c=c->next)if(bounds(f,c,&k,b)){if(!any){memcpy(o,b,sizeof(b));any=1;}else{o[0]=min_f(o[0],b[0]);o[1]=min_f(o[1],b[1]);o[2]=max_f(o[2],b[2]);o[3]=max_f(o[3],b[3]);}}
    return any;
}
static int own_bounds(const node_t *n,float o[4]){node_t q=*n;q.m=(web_matrix_t)WEB_IDENTITY;web_matrix_t one=WEB_IDENTITY;return bounds(NULL,&q,&one,o);}
static void fill_with(web_paint_t *p,const web_path_t *path,const web_matrix_t *m,int even,const paint_t *t,float alpha,const float box[4]){
    if(t->type==PAINT_COLOR){web_brush_t b=web_brush_color(t->color);b.alpha=alpha;web_fill_path(p->to,&p->clip,path,m,even,&b,WEB_OP_OVER);return;}
    web_matrix_t inv;float w=box[2]-box[0],h=box[3]-box[1];
    if(t->type==PAINT_GRADIENT){
        const grade_t *g=t->grade;web_matrix_t q=*m;if(!g->user){if(w<=0||h<=0)return;q=web_matrix_mul(q,(web_matrix_t){w,0,0,h,box[0],box[1]});}
        q=web_matrix_mul(q,g->m);if(!web_matrix_invert(q,&inv))return;
        uint32_t table[WEB_TABLE_SIZE];web_stop_t st[256];unsigned n=g->stops.stop_count>256?256:g->stops.stop_count;for(unsigned i=0;i<n;i++)st[i]=(web_stop_t){g->stops.stops[i].pos.px,g->stops.stops[i].color};
        web_brush_t b={.type=g->radial?WEB_BRUSH_RADIAL:WEB_BRUSH_LINEAR,.spread=g->spread,.alpha=alpha,.to_brush=inv,.straight=1};web_brush_stops(&b,table,st,n);
        if(g->radial){float fx=isnan(g->v[3])?g->v[0]:g->v[3],fy=isnan(g->v[4])?g->v[1]:g->v[4];b.v[0]=fx;b.v[1]=fy;b.v[2]=g->v[5];b.v[3]=g->v[0];b.v[4]=g->v[1];b.v[5]=g->v[2];}else memcpy(b.v,g->v,4*sizeof(float));
        web_fill_path(p->to,&p->clip,path,m,even,&b,WEB_OP_OVER);return;
    }
    const pattern_t *q=t->pattern;float x=q->x,y=q->y,pw=q->w,ph=q->h;if(!q->user){x=box[0]+x*w;y=box[1]+y*h;pw*=w;ph*=h;}
    web_matrix_t k=web_matrix_mul(*m,q->m);double s=web_matrix_scale(&k);int tw=(int)ceil(pw*s),th=(int)ceil(ph*s);if(tw<1||th<1)return;
    if(tw>2048)tw=2048;
    if(th>2048)th=2048;
    web_surface_t u;if(!web_surface_init(&u,tw,th))return;
    web_matrix_t c={tw/pw,0,0,th/ph,0,0};if(q->box[2]>0)c=web_matrix_mul(c,fit(q->box,4,0,pw,ph));else{c=web_matrix_mul(c,(web_matrix_t){1,0,0,1,-x,-y});if(!q->content_user)c=web_matrix_mul(c,(web_matrix_t){w,0,0,h,box[0],box[1]});}
    web_paint_t in=*p;in.to=&u;in.clip=(web_clip_t){0,0,tw,th,NULL,0};draw_all(&in,q->first,c);
    web_image_t im={.width=tw,.height=th,.px=u.px};k=web_matrix_mul(k,(web_matrix_t){pw/tw,0,0,ph/th,x,y});
    if(web_matrix_invert(k,&inv)){web_brush_t b={.type=WEB_BRUSH_IMAGE,.tile_x=WEB_TILE_REPEAT,.tile_y=WEB_TILE_REPEAT,.alpha=alpha,.to_brush=inv,.image=&im};web_fill_path(p->to,&p->clip,path,m,even,&b,WEB_OP_OVER);}
    web_image_free(&im);
}
static void stroke_with(web_paint_t *p,const web_path_t *path,const web_matrix_t *m,const css_style_t *s,const paint_t *t,float alpha,const float box[4],float base){
    float w=css_len(&s->stroke_width,base),dash[16];if(!(w>0))return;
    double scale=web_matrix_scale(m);if(s->vector_effect&&scale>0)w=(float)(w/scale);
    web_stroke_t k={.width=w,.miter=s->miter,.cap=s->linecap,.join=s->linejoin==1?WEB_JOIN_ROUND:s->linejoin==2?WEB_JOIN_BEVEL:WEB_JOIN_MITER,.dash=dash,.dash_offset=css_len(&s->dashoffset,base)};
    if(s->dasharray&&!css_word(s->dasharray,strlen(s->dasharray),"none")){
        unsigned n=0;char b[256];snprintf(b,sizeof(b),"%s",s->dasharray);for(char *q=b;n<16;){while(*q==' '||*q==',')q++;char *e=q;while(*e&&*e!=' '&&*e!=',')e++;if(e==q)break;dash[n++]=max_f(0,length_of(q,(size_t)(e-q),base,s->font_size,0));q=e;}
        k.dash_count=n;
    }
    web_path_t o={0};web_path_stroke(path,&k,scale,&o);fill_with(p,&o,m,0,t,alpha,box);web_path_free(&o);
}
static void mark(web_paint_t *p,const node_t *g,float x,float y,double angle,float width,web_matrix_t m){
    if(!g->still){}else angle=g->mask_box[0]*3.14159265358979/180;
    web_matrix_t k=web_matrix_mul(m,(web_matrix_t){1,0,0,1,x,y});k=web_matrix_mul(k,(web_matrix_t){cos(angle),sin(angle),-sin(angle),cos(angle),0,0});if(g->scaled)k=web_matrix_mul(k,(web_matrix_t){width,0,0,width,0,0});
    web_matrix_t f=g->view[2]>0?fit(g->view,g->align,g->slice,g->w,g->h):(web_matrix_t)WEB_IDENTITY;double rx,ry;web_matrix_point(&f,g->x,g->y,&rx,&ry);k=web_matrix_mul(k,(web_matrix_t){1,0,0,1,-rx,-ry});
    web_clip_t keep=p->clip;uint8_t *own=NULL;if(g->style->overflow_x!=CSS_OVERFLOW_VISIBLE||1){web_path_t q={0};web_path_rect(&q,0,0,g->w,g->h);p->clip=web_clip_path(p->clip,&q,&k,0,&own);web_path_free(&q);}
    draw_all(p,g->first,web_matrix_mul(k,f));p->clip=keep;free(own);
}
static void markers(web_paint_t *p,const node_t *n,web_matrix_t m){
    uint32_t count;float *v=web_path_points(&n->path,NULL,&count);if(!v)return;
    /* Only the ends of the pieces of the path carry a marker, not the points curves were cut into. */
    const web_path_t *q=&n->path;float px=0,py=0,width=css_len(&n->style->stroke_width,0);double in=0;int have=0,first=1;free(v);
    for(uint32_t i=0,at=0;i<q->count;i++){
        static const uint8_t sizes[128]={['M']=2,['L']=2,['Q']=4,['C']=6};unsigned k=sizes[q->cmd[i]];const float *c=q->v+at;at+=k;if(!k)continue;
        float x=c[k-2],y=c[k-1];double a=0,z=0;int next=i+1<q->count&&q->cmd[i+1]!='M'&&q->cmd[i+1]!='Z';
        if(q->cmd[i]!='M'){float fx=c[0],fy=c[1];if(fx==px&&fy==py){fx=x;fy=y;}a=atan2(fy-py,fx-px);float bx=k>2?c[k-4]:px,by=k>2?c[k-3]:py;if(bx==x&&by==y){bx=px;by=py;}z=atan2(y-by,x-bx);}
        if(have){ /* the direction at the start of this piece is known only now */
            double mid=first?a:atan2(sin(in)+sin(a),cos(in)+cos(a));const node_t *g=first?n->marker[0]:n->marker[1];if(g)mark(p,g,px,py,first&&g->even?mid+3.14159265358979:mid,width,m);
            first=0;
        }
        have=next;in=z;px=x;py=y;
        if(!next&&q->cmd[i]!='M'&&n->marker[2])mark(p,n->marker[2],x,y,z,width,m);
    }
}
static void each_span(web_fonts_t *f,const node_t *n,span_fn fn,void *ctx){
    float x=0,y=0;
    for(unsigned i=0;i<n->span_count;){
        /* One chunk: up to the next span with a place of its own. */
        unsigned e=i+1;while(e<n->span_count&&!n->spans[e].has_x&&!n->spans[e].has_y)e++;
        if(n->spans[i].has_x)x=n->spans[i].x;
        if(n->spans[i].has_y)y=n->spans[i].y;
        float w=0;for(unsigned k=i;k<e;k++){const span_t *s=&n->spans[k];size_t len=s->length;if(k+1==n->span_count)while(len&&s->text[len-1]==' ')len--;w+=s->dx+web_font_width(f,s->style,s->text,len)+s->style->letter_spacing*(float)len;}
        int an=n->spans[i].style->text_anchor;x-=an==1?w/2:an==2?w:0;
        for(;i<e;i++){
            const span_t *s=&n->spans[i];x+=s->dx;y+=s->dy;
            float a,d,l,xh,at=y;web_font_metrics(f,s->style,&a,&d,&l,&xh);switch(s->style->dominant_baseline){case 1:at+=xh/2;break;case 2:at+=(a-d)/2;break;case 3:at+=a*0.8f;break;case 4:case 9:at+=a;break;case 5:case 8:case 10:at-=d;break;case 6:at+=a/2;break;default:break;}
            float wide=web_font_width(f,s->style,s->text,s->length)+s->style->letter_spacing*(float)s->length;fn(ctx,s,x,at,a,d,wide);x+=wide;
        }
    }
}
typedef struct { web_paint_t *p; const node_t *n; const web_matrix_t *m; } letters_t;
static void draw_span(void *ctx,const span_t *s,float x,float y,float a,float d,float w){
    letters_t *c=ctx;web_paint_t *p=c->p;const node_t *n=c->n;const web_matrix_t *m=c->m;web_fonts_t *f=p->p->fonts;(void)a;(void)d;(void)w;if(s->style->visibility)return;
    web_path_t q={0};
    if(s->fill.type==PAINT_COLOR&&s->stroke.type==PAINT_NONE){web_brush_t b=web_brush_color(s->fill.color);b.alpha=s->style->fill_opacity*(n->still?1:n->style->opacity);web_font_draw(f,p->to,&p->clip,m,s->style,s->text,s->length,x,y,NULL,&b,WEB_OP_OVER);}
    else{web_font_path(f,s->style,s->text,s->length,x,y,NULL,&q);float box[4]={0};web_path_bounds(&q,NULL,box);if(s->fill.type)fill_with(p,&q,m,0,&s->fill,s->style->fill_opacity,box);if(s->stroke.type)stroke_with(p,&q,m,s->style,&s->stroke,s->style->stroke_opacity,box,0);web_path_free(&q);}
}
static void text(web_paint_t *p,const node_t *n,web_matrix_t m){letters_t c={p,n,&m};if(p->p&&p->p->fonts)each_span(p->p->fonts,n,draw_span,&c);}
static void image(web_paint_t *p,const node_t *n,web_matrix_t m){
    if(!p->p||!p->p->image||!n->href||n->w<=0||n->h<=0)return;
    double s=web_matrix_scale(&m);web_image_t *im=p->p->image(p->p->ctx,n->dom,n->href,(int)ceil(n->w*s),(int)ceil(n->h*s));if(!im)return;
    float view[4]={0,0,(float)im->width,(float)im->height};web_matrix_t k=web_matrix_mul(web_matrix_mul(m,(web_matrix_t){1,0,0,1,n->x,n->y}),fit(view,n->align,n->slice,n->w,n->h)),inv;if(!web_matrix_invert(k,&inv))return;
    web_brush_t b={.type=WEB_BRUSH_IMAGE,.alpha=1,.image=im,.to_brush=inv,.tile_x=WEB_TILE_NONE,.tile_y=WEB_TILE_NONE,.pixelated=n->style->image_rendering==1||n->style->image_rendering==2};web_path_t q={0};web_path_rect(&q,n->x,n->y,n->w,n->h);web_fill_path(p->to,&p->clip,&q,&m,0,&b,WEB_OP_OVER);web_path_free(&q);
}
static void clip_into(const node_t *n,const web_matrix_t *m,web_path_t *o,int *even){
    web_matrix_t k=web_matrix_mul(*m,n->m);if(n->type==NODE_SHAPE){web_path_add(o,&n->path,&k);if(n->clip_even)*even=1;}
    for(const node_t *c=n->first;c;c=c->next)clip_into(c,&k,o,even);
}
static void plain(web_paint_t *p,const node_t *n,web_matrix_t m,float alpha){
    if(n->type==NODE_GROUP){draw_all(p,n->first,m);return;}
    if(n->style->visibility)return;
    if(n->type==NODE_TEXT){text(p,n,m);return;}
    if(n->type==NODE_IMAGE){image(p,n,m);return;}
    float box[4]={0};if((n->fill.type>PAINT_COLOR||n->stroke.type>PAINT_COLOR)&&!web_path_bounds(&n->path,NULL,box))return;
    if(n->fill.type)fill_with(p,&n->path,&m,n->even,&n->fill,alpha*n->style->fill_opacity,box);
    if(n->stroke.type)stroke_with(p,&n->path,&m,n->style,&n->stroke,alpha*n->style->stroke_opacity,box,0);
    if(n->marker[0]||n->marker[1]||n->marker[2])markers(p,n,m);
}
struct web_svg_clip { const node_t *clip; uint8_t user; };
web_svg_clip_t *web_svg_clip_find(css_styler_t *s,const lxb_dom_node_t *n,const char *url,const css_style_t *style,web_arena_t *a){
    web_svg_clip_t *o=WEB_NEW(a,web_svg_clip_t);if(!o)return NULL;
    const lxb_dom_node_t *top=n,*found;while(top->parent)top=top->parent;
    make_t c={.s=s,.a=a,.top=top,.vw=300,.vh=150};o->clip=reference(&c,url,strlen(url),"clippath",style,&found);if(!o->clip)return NULL;
    size_t k;const char *u=attr(found,"clippathunits",&k);if(!u)u=attr(found,"clipPathUnits",&k);o->user=(uint8_t)!(u&&css_word(u,k,"objectboundingbox"));return o;
}
void web_svg_clip_path(const web_svg_clip_t *c,float x,float y,float w,float h,web_path_t *o,int *even){
    if(!c){web_path_rect(o,-1e6f,-1e6f,2e6f,2e6f);return;} /* no such element: nothing is cut */
    web_matrix_t m={1,0,0,1,x,y};if(!c->user)m=web_matrix_mul(m,(web_matrix_t){w,0,0,h,0,0});
    m=web_matrix_mul(m,c->clip->m);for(const node_t *k=c->clip->first;k;k=k->next)clip_into(k,&m,o,even);
}
static void draw(web_paint_t *p,const node_t *n,web_matrix_t m){
    m=web_matrix_mul(m,n->m);const css_style_t *s=n->style;float alpha=s->opacity;if(alpha<=0||web_clip_empty(&p->clip))return;
    web_clip_t keep=p->clip;uint8_t *own=NULL;
    if(n->clip){
        web_path_t q={0};int even=0;web_matrix_t k=web_matrix_mul(m,n->clip->m);float b[4];if(!n->clip_user&&own_bounds(n,b))k=web_matrix_mul(k,(web_matrix_t){b[2]-b[0],0,0,b[3]-b[1],b[0],b[1]});
        for(const node_t *c=n->clip->first;c;c=c->next)clip_into(c,&k,&q,&even);
        p->clip=web_clip_path(p->clip,&q,NULL,even,&own);web_path_free(&q);if(web_clip_empty(&p->clip)){p->clip=keep;free(own);return;}
    }
    int simple=n->type!=NODE_GROUP&&!(n->fill.type&&n->stroke.type)&&!n->marker[0]&&!n->marker[1]&&!n->marker[2];
    if((alpha<1&&!simple)||n->mask||s->blend||n->filter||s->filter){
        web_clip_t c=p->clip,whole=c;web_surface_t u;float b[4];
        float box[4]={0};if(n->filter){own_bounds(n,box);if(!web_svg_filter_region(n->filter,box,&m,&c)){p->clip=keep;free(own);return;}}
        else if(!s->filter&&own_bounds(n,b)&&!n->mask){ /* not bigger than it has to be */
            node_t q=*n;q.m=(web_matrix_t)WEB_IDENTITY;if(bounds(NULL,&q,&m,b)){float e=(css_len(&s->stroke_width,0)*max_f(s->miter,2)+40)*(float)web_matrix_scale(&m)+2;if(n->type!=NODE_GROUP)c=web_clip_rect(c,(int)floorf(b[0]-e),(int)floorf(b[1]-e),(int)ceilf(b[2]+e),(int)ceilf(b[3]+e));}
        }
        if(!web_clip_empty(&c)&&web_surface_init(&u,c.x1-c.x0,c.y1-c.y0)){
            web_surface_t *to=p->to;u.x=c.x0;u.y=c.y0;p->to=&u;p->clip=(web_clip_t){c.x0,c.y0,c.x1,c.y1,NULL,0};node_t q=*n;q.still=1;plain(p,&q,m,1);if(n->filter)web_svg_filter_apply(n->filter,&u,&m,box);if(s->filter)web_filter(&u,s->filter,(float)web_matrix_scale(&m));
            if(n->mask){
                web_surface_t k;if(web_surface_init(&k,u.width,u.height)){
                    k.x=u.x;k.y=u.y;p->to=&k;draw_all(p,n->mask->first,web_matrix_mul(m,n->mask->m));
                    for(size_t i=0,z=(size_t)k.width*(size_t)k.height;i<z;i++){uint32_t v=k.px[i],l=(((v>>16)&255)*54+((v>>8)&255)*183+(v&255)*19)>>8;k.px[i]=l<<24;}
                    web_fill_surface(&u,NULL,u.x,u.y,&k,1,WEB_OP_DEST_IN);web_surface_free(&k);
                }
            }
            p->to=to;if(n->filter)c=web_clip_rect(whole,c.x0,c.y0,c.x1,c.y1);web_fill_surface(to,&c,u.x,u.y,&u,alpha,s->blend);web_surface_free(&u);
        }
    }else plain(p,n,m,alpha);
    p->clip=keep;free(own);
}
static void fill_size(const web_svg_t *g,float w,float h){for(filler_t *q=g->fillers;q;q=q->next)q->node->m=web_matrix_mul(q->around,fit(q->view,q->align,q->slice,w,h));}
void web_svg_draw(web_paint_t *p,const web_svg_t *g,float w,float h,const web_matrix_t *m){
    fill_size(g,w,h);
    web_matrix_t k=*m;if(g->has_view)k=web_matrix_mul(k,fit(g->view,g->align,g->slice,w,h));
    draw_all(p,g->root->first,k);
}
static const node_t *dom_find(const node_t *n,const lxb_dom_node_t *d,web_matrix_t *m){ /* m: of what is around, then of the node too */
    for(;n;n=n->next){web_matrix_t k=web_matrix_mul(*m,n->m);if(n->dom==d){*m=k;return n;}const node_t *r=dom_find(n->first,d,&k);if(r){*m=k;return r;}}
    return NULL;
}
int web_svg_bounds(const web_svg_t *g,web_fonts_t *fonts,const lxb_dom_node_t *d,float w,float h,web_matrix_t *m,float box[4]){
    fill_size(g,w,h);
    *m=(web_matrix_t)WEB_IDENTITY;if(g->has_view)*m=fit(g->view,g->align,g->slice,w,h);
    const node_t *n=d?dom_find(g->root->first,d,m):g->root;if(!n)return 0;
    node_t q=*n;q.m=(web_matrix_t)WEB_IDENTITY;web_matrix_t one=WEB_IDENTITY;if(!bounds(fonts,&q,&one,box))memset(box,0,4*sizeof(*box));
    return 1;
}
web_image_t *web_svg_render(const web_svg_t *g,web_fonts_t *fonts,int w,int h){
    web_surface_t s;web_image_t *o=calloc(1,sizeof(*o));if(!o||!web_surface_init(&s,w,h)){free(o);return NULL;}
    web_painter_t host={.fonts=fonts};web_paint_t p={.p=&host,.to=&s,.clip={0,0,w,h,NULL,0}};float nw,nh,r;web_svg_size(g,&nw,&nh,&r);
    /* Without a viewBox the drawing keeps its own size, so it is stretched as a picture. */
    web_matrix_t m=WEB_IDENTITY;float dw=(float)w,dh=(float)h;if(!g->has_view&&nw>0&&nh>0){m.a=w/nw;m.d=h/nh;dw=nw;dh=nh;}
    web_svg_draw(&p,g,dw,dh,&m);o->width=w;o->height=h;o->px=s.px;return o;
}
