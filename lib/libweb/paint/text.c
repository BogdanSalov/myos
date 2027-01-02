/* Letters with their lines and shadows, markers of lists, and the look of
 * form controls. Interface: paint.h. */
#include "paint.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- text ---- */
static uint32_t ink_of(const css_style_t *s){return s->text_fill_set?s->text_fill:s->color;}
static void fill(web_paint_t *p,float x0,float y0,float x1,float y1,uint32_t color){ /* CSS pixels; at least a pixel thick */
    if(x1<=x0||!(color>>24))return;
    web_brush_t b=web_brush_color(color);web_frame_t f=web_frame_of(p);
    if(!f.straight){web_path_t q={0};web_path_rect(&q,x0,y0,x1-x0,y1-y0);web_fill_path(p->to,&p->clip,&q,&p->m,0,&b,WEB_OP_OVER);web_path_free(&q);return;}
    double k=p->m.a;int a=(int)floor(x0*k+p->m.e+0.5),c=(int)floor(x1*k+p->m.e+0.5),t=(int)floor(y0*k+p->m.f+0.5),h=(int)floor((y1-y0)*k+0.01);
    web_fill_rect(p->to,&p->clip,a,t,c,t+(h<1?1:h),&b,WEB_OP_OVER);
}
static void band(web_paint_t *p,float x0,float x1,float y,float t,int style,uint32_t color){
    if(x1<=x0)return;
    float k=(float)web_matrix_scale(&p->m);
    if(style==1){fill(p,x0,y,x1,y+t,color);fill(p,x0,y+t+max_f(t,1/k),x1,y+2*t+max_f(t,1/k),color);return;}
    if(style==2||style==3||style==4){
        web_path_t q={0},o={0};float d[2]={style==2?0.001f:t*3,style==2?t*2:t*2};web_stroke_t s={.width=t,.cap=style==2&&t*k>1.5f?WEB_CAP_ROUND:WEB_CAP_BUTT,.dash=d,.dash_count=2};
        if(style==2&&s.cap==WEB_CAP_BUTT){d[0]=t;d[1]=t;}
        float mid=y+t/2;if(web_frame_of(p).straight)mid=(float)((floor(y*p->m.d+p->m.f+0.5)+t*k/2-p->m.f)/p->m.d);
        web_path_move(&q,x0+(s.cap?t/2:0),mid);
        if(style==4){s.dash_count=0;float step=max_f(t*2,3)*1.0f,amp=max_f(t*1.5f,2);int up=1;for(float x=x0;x<x1;x+=step*2,up=!up)web_path_cubic(&q,x+step,mid+(up?-amp:amp),x+step,mid+(up?-amp:amp),x+step*2,mid);}
        else web_path_line(&q,x1,mid);
        web_path_stroke(&q,&s,k,&o);web_brush_t b=web_brush_color(color);web_fill_path(p->to,&p->clip,&o,&p->m,0,&b,WEB_OP_OVER);web_path_free(&q);web_path_free(&o);return;
    }
    fill(p,x0,y,x1,y+t,color);
}
static const web_box_t *outward(const web_box_t *b){return b->holder&&b->inner!=BOX_INLINE?b->holder:b->parent;}
/* Lines of the boxes around that say text-decoration: each has the color and the size of its own box. */
static void decorations(web_paint_t *p,const web_box_t *t,const char *s,size_t n,const web_run_t *run,float x,float base,float w,int over){
    for(const web_box_t *b=outward(t);b;b=outward(b)){
        const css_style_t *k=b->style;int line=k->decoration_line;
        if(line){
            float a,d,l,xh,z=k->font_size;web_font_metrics(p->p->fonts,k,&a,&d,&l,&xh);
            float thick=css_is_len(&k->decoration_thickness)?css_len(&k->decoration_thickness,z):z/10;thick=max_f(roundf(thick),1);if(!css_is_len(&k->decoration_thickness)||thick<1)thick=max_f(floorf(z/10),1);
            uint32_t color=k->decoration_color;
            if(!over&&(line&CSS_DECO_UNDERLINE)){
                float gap=css_is_len(&k->underline_offset)?css_len(&k->underline_offset,z)+thick/2:max_f(1,ceilf(thick/2)),y=base+gap;if(css_is_len(&k->underline_offset))y=base+css_len(&k->underline_offset,z);
                float cut[256];unsigned c=k->decoration_style<2?web_font_gaps(p->p->fonts,t->style,s,n,run,(float)web_matrix_scale(&p->m),y-base-0.5f,y-base+thick*(k->decoration_style==1?3:1)+0.5f,cut,256):0;float from=x;
                for(unsigned i=0;i+1<c;i+=2){band(p,from,x+cut[i]-thick,y,thick,k->decoration_style,color);from=x+cut[i+1]+thick;}
                band(p,from,x+w,y,thick,k->decoration_style,color);
            }
            if(!over&&(line&CSS_DECO_OVERLINE))band(p,x,x+w,base-a,thick,k->decoration_style,color);
            if(over&&(line&CSS_DECO_THROUGH))band(p,x,x+w,base-a/3-floorf(thick/2),thick,k->decoration_style,color);
        }
        if(b->inner!=BOX_INLINE&&(b->out||b->is_inline||is_float(b)))break;
    }
}
static void letters(web_paint_t *p,const css_style_t *s,const char *t,size_t n,float x,float y,const web_run_t *r,uint32_t color){
    const css_shadow_t *v[16];unsigned c=0;for(const css_shadow_t *k=s->text_shadow;k&&c<16;k=k->next)v[c++]=k;
    while(c--){
        const css_shadow_t *k=v[c];if(!(k->color>>24))continue;
        web_brush_t b=web_brush_color(k->color);float scale=(float)web_matrix_scale(&p->m),sigma=k->blur/2*scale;
        if(sigma<0.3f){web_font_draw(p->p->fonts,p->to,&p->clip,&p->m,s,t,n,x+k->x,y+k->y,r,&b,WEB_OP_OVER);continue;}
        float w=web_font_width(p->p->fonts,s,t,n)+(s->letter_spacing+max_f(r?r->space:0,0))*(float)n+s->font_size;double ax,ay;web_matrix_point(&p->m,x+k->x-s->font_size/2,y+k->y-s->font_size*1.2f,&ax,&ay);
        if(p->m.b!=0||p->m.c!=0)continue;
        int far=(int)ceilf(sigma*3)+1,x0=(int)floor(ax)-far,y0=(int)floor(ay)-far,x1=x0+(int)(w*scale)+2*far+2,y1=y0+(int)(s->font_size*1.8f*scale)+2*far+2;
        if(x0<p->clip.x0-far)x0=p->clip.x0-far;if(x1>p->clip.x1+far)x1=p->clip.x1+far;if(y0<p->clip.y0-far)y0=p->clip.y0-far;if(y1>p->clip.y1+far)y1=p->clip.y1+far;
        web_surface_t m;if(x1<=x0||y1<=y0||!web_surface_init(&m,x1-x0,y1-y0))continue;
        m.x=x0;m.y=y0;web_brush_t full=web_brush_color(k->color);web_font_draw(p->p->fonts,&m,NULL,&p->m,s,t,n,x+k->x,y+k->y,r,&full,WEB_OP_OVER);
        web_blur(&m,sigma,sigma);web_fill_surface(p->to,&p->clip,x0,y0,&m,1,WEB_OP_OVER);web_surface_free(&m);
    }
    if(color>>24){web_brush_t b=web_brush_color(color);web_font_draw(p->p->fonts,p->to,&p->clip,&p->m,s,t,n,x,y,r,&b,WEB_OP_OVER);}
    if(s->text_stroke_width>0&&s->text_stroke>>24){
        web_path_t q={0},o={0};if(web_frame_of(p).straight)y=(float)((floor(y*p->m.d+p->m.f+0.5)-p->m.f)/p->m.d);
        web_font_path(p->p->fonts,s,t,n,x,y,r,&q);web_stroke_t k={.width=s->text_stroke_width,.miter=4};web_path_stroke(&q,&k,web_matrix_scale(&p->m),&o);web_brush_t b=web_brush_color(s->text_stroke);
        web_fill_path(p->to,&p->clip,&o,&p->m,0,&b,WEB_OP_OVER);web_path_free(&q);web_path_free(&o);
    }
}
static float part(web_paint_t *p,const css_style_t *s,const char *t,uint32_t n,float space){ /* width with everything between the letters */
    float w=web_font_width(p->p->fonts,s,t,n);for(uint32_t i=0;i<n;i++)if(((unsigned char)t[i]&0xc0)!=0x80)w+=s->letter_spacing+(t[i]==' '?space+s->word_spacing:0);
    return w;
}
void web_draw_text(web_paint_t *p,const web_box_t *b,const web_frag_t *f,float x,float y){
    const css_style_t *s=b->style;const char *t=b->text+f->start;web_run_t r={f->space,f->reversed};float base=y+f->baseline;uint32_t color=ink_of(s);
    if(p->v->from.box&&p->v->to.box&&s->user_select!=1){
        uint32_t a=0,z=f->length,o=b->order,fo=p->v->from.box->order,to=p->v->to.box->order;
        if(o<fo||o>to)z=0;
        else{
            if(o==fo)a=p->v->from.at>f->start?p->v->from.at-f->start:0;
            if(o==to)z=p->v->to.at>f->start?p->v->to.at-f->start:0;
            if(z>f->length)z=f->length;
        }
        if(a<z){
            float left=part(p,s,t,a,f->space),w=part(p,s,t+a,z-a,f->space);if(f->reversed)left=f->w-left-w;
            fill(p,x+left,y,x+left+w,y+f->h,p->v->select_color);
            if(p->v->select_text){ /* only the selected part changes its color */
                web_clip_t keep=p->clip;double k=p->m.a;int x0=(int)floor((x+left)*k+p->m.e+0.5),x1=(int)floor((x+left+w)*k+p->m.e+0.5);
                letters(p,s,t,f->length,x,base,&r,color);fill(p,x+left,y,x+left+w,y+f->h,p->v->select_color);
                p->clip=web_clip_rect(keep,x0,keep.y0,x1,keep.y1);letters(p,s,t,f->length,x,base,&r,p->v->select_text);p->clip=keep;color=0;
            }
        }
    }
    decorations(p,b,t,f->length,&r,x,base,f->w,0);
    if(color>>24||s->text_shadow||s->text_stroke_width>0)letters(p,s,t,f->length,x,base,&r,color);
    if(f->ellipsis==1)letters(p,s,"\u2026",3,x+part(p,s,t,f->length,f->space),base,NULL,ink_of(s));
    decorations(p,b,t,f->length,&r,x,base,f->w,1);
}
/* ---- lists ---- */
static int first_line(const web_box_t *b,float x,float y,float *base,float *left){ /* of the first text inside */
    for(uint32_t i=0;i<b->line_count;i++)if(b->lines[i].h>0){*base=y+b->lines[i].y+b->lines[i].baseline;*left=x;return 1;}
    for(const web_box_t *k=b->first;k;k=k->next)if(!k->out&&!is_float(k)&&k->inner!=BOX_TEXT&&k->inner!=BOX_INLINE&&k->inner!=BOX_BREAK&&first_line(k,x+k->x,y+k->y,base,left))return 1;
    return 0;
}
void web_draw_marker(web_paint_t *p,const web_box_t *b){
    const css_style_t *s=b->style,*m=b->extra_style?b->extra_style:s;float a,d,l,xh,base=0,at=0;web_font_metrics(p->p->fonts,m,&a,&d,&l,&xh);
    if(!first_line(b,b->ax,b->ay,&base,&at)){float lh=css_line_height(s);base=b->ay+content_y(b)+((lh>0?lh:l)-a-d)/2+a;}
    float left=b->ax+content_x(b),right=b->ax+b->w-b->padding[1]-b->border[1];uint32_t color=ink_of(m);int rtl=s->direction;
    if(s->list_image&&s->list_image->type==CSS_IMG_URL&&p->p->natural){
        float w=0,h=0,k=0;if(p->p->natural(p->p->ctx,s->list_image->url,&w,&h,&k)&&w>0&&h>0){
            web_image_t *im=p->p->image(p->p->ctx,NULL,s->list_image->url,(int)ceilf(w),(int)ceilf(h));if(!im)return;
            float x=rtl?right+7:left-7-w,y=base-h;web_matrix_t i;if(!web_matrix_invert(p->m,&i))return;
            web_brush_t q={.type=WEB_BRUSH_IMAGE,.alpha=1,.image=im,.to_brush=web_matrix_mul((web_matrix_t){im->width/w,0,0,im->height/h,-x*im->width/w,-y*im->height/h},i)};web_path_t o={0};web_path_rect(&o,x,y,w,h);web_fill_path(p->to,&p->clip,&o,&p->m,0,&q,WEB_OP_OVER);web_path_free(&o);return;
        }
    }
    if(s->list_type<=CSS_LIST_SQUARE&&!(m!=s&&m->content_kind)){
        float size=floorf((floorf(a*2/3)+1)/2),off=floorf(a*2/3),x=rtl?right+off+8-size-1:left-off-8+1,y=base-a+floorf(3*(a-off)/2);web_brush_t k=web_brush_color(color);web_path_t q={0};
        if(s->list_type==CSS_LIST_SQUARE)fill(p,x,y,x+size,y+size,color);
        else{
            float c=size/2;if(s->list_type==CSS_LIST_DISC)web_path_arc(&q,x+c,y+c,c,c,0,0,6.2831853f,0);
            else{web_path_t o={0};web_path_arc(&o,x+c,y+c,c-0.5f,c-0.5f,0,0,6.2831853f,0);web_path_close(&o);web_stroke_t w={.width=1};web_path_stroke(&o,&w,web_matrix_scale(&p->m),&q);web_path_free(&o);}
            if(s->list_type==CSS_LIST_DISC)web_path_close(&q);
            web_fill_path(p->to,&p->clip,&q,&p->m,0,&k,WEB_OP_OVER);web_path_free(&q);
        }
        return;
    }
    size_t n=strlen(b->marker);float w=part(p,m,b->marker,(uint32_t)n,0);letters(p,m,b->marker,n,rtl?right:left-w,base,NULL,color);
}
/* ---- controls ---- */
static void rounded(web_paint_t *p,float x,float y,float w,float h,float r,uint32_t color,float line){ /* line: the width of a frame drawn inside, 0: filled */
    web_path_t q={0};float a[8];for(int i=0;i<8;i++)a[i]=r;web_path_round_rect(&q,x,y,w,h,a);
    if(line>0){for(int i=0;i<8;i++)a[i]=max_f(r-line,0);web_path_round_rect(&q,x+line,y+line,w-2*line,h-2*line,a);}
    web_brush_t b=web_brush_color(color);web_fill_path(p->to,&p->clip,&q,&p->m,line>0,&b,WEB_OP_OVER);web_path_free(&q);
}
static void stroke(web_paint_t *p,const float *v,unsigned n,float width,uint32_t color){
    web_path_t q={0},o={0};web_path_move(&q,v[0],v[1]);for(unsigned i=1;i<n;i++)web_path_line(&q,v[i*2],v[i*2+1]);
    web_stroke_t s={.width=width};web_path_stroke(&q,&s,web_matrix_scale(&p->m),&o);web_brush_t b=web_brush_color(color);web_fill_path(p->to,&p->clip,&o,&p->m,0,&b,WEB_OP_OVER);web_path_free(&q);web_path_free(&o);
}
static float number(const lxb_dom_node_t *n,const char *name,float other){size_t k;const char *v=css_attr(n,name,&k);char b[48];if(!v||!k||k>47)return other;memcpy(b,v,k);b[k]=0;char *e;float r=strtof(b,&e);return e==b?other:r;}
static char *copy(const char *s,size_t n){char *o=malloc(n+1);if(o){memcpy(o,s,n);o[n]=0;}return o;}
static web_control_t state(web_paint_t *p,const web_box_t *b){
    web_control_t c={.value=-1};const lxb_dom_node_t *n=b->node;size_t k;const char *v;if(!n)return c;
    c.disabled=css_attr(n,"disabled",NULL)!=NULL;c.checked=css_attr(n,"checked",NULL)!=NULL;
    if(b->control==CONTROL_TEXT||b->control==CONTROL_TEXTAREA){
        if(b->control==CONTROL_TEXT){v=css_attr(n,"value",&k);if(v&&k)c.text=copy(v,k);}
        else{v=(const char *)lxb_dom_node_text_content((lxb_dom_node_t *)(uintptr_t)n,&k);if(v&&k){if(*v=='\n'){v++;k--;}c.text=copy(v,k);}}
        v=css_attr(n,"type",&k);c.hide_text=v&&css_word(v,k,"password");
    }else if(b->control==CONTROL_RANGE||b->control==CONTROL_METER||b->control==CONTROL_PROGRESS){
        float lo=b->control==CONTROL_PROGRESS?0:number(n,"min",0),hi=number(n,"max",b->control==CONTROL_RANGE?100:1),x=number(n,"value",b->control==CONTROL_RANGE?(lo+hi)/2:NAN);
        if(!isnan(x))c.value=hi>lo?max_f(0,min_f(1,(x-lo)/(hi-lo))):0;
    }else if(b->control==CONTROL_COLOR){c.color=0xff000000;v=css_attr(n,"value",&k);css_color_t q;if(v&&css_parse_color(v,k,NULL,&q))c.color=q;}
    if(p->p->control)p->p->control(p->p->ctx,n,b->control,&c);
    if(!c.text&&(b->control==CONTROL_TEXT||b->control==CONTROL_TEXTAREA)){v=css_attr(n,"placeholder",&k);if(v&&k){c.text=copy(v,k);c.placeholder=1;}}
    return c;
}
static void field_text(web_paint_t *p,const web_box_t *b,const web_control_t *c){
    css_style_t st=*(c->placeholder&&b->extra_style?b->extra_style:b->style);const css_style_t *s=&st;if(!c->text||s->opacity<=0)return;
    if(c->placeholder&&s->opacity<1){uint32_t q=ink_of(s);st.color=(q&0xffffff)|(uint32_t)((float)(q>>24)*s->opacity)<<24;st.text_fill_set=0;}
    float x=b->ax+content_x(b),y=b->ay+content_y(b),w=b->w-box_hpad(b),h=b->h-box_vpad(b),a,d,l,xh;web_clip_t keep=p->clip;web_frame_t f=web_frame_of(p);
    if(f.straight)p->clip=web_clip_rect(p->clip,(int)floor(x*p->m.a+p->m.e),(int)floor((b->ay+b->border[0])*p->m.a+p->m.f),(int)ceil((x+w)*p->m.a+p->m.e),(int)ceil((b->ay+b->h-b->border[2])*p->m.a+p->m.f));
    web_font_metrics(p->p->fonts,s,&a,&d,&l,&xh);float lh=css_line_height(s);if(lh<=0)lh=l;
    char *t=c->text;
    if(c->hide_text){size_t n=0;for(const char *q=t;*q;q++)if(((unsigned char)*q&0xc0)!=0x80)n++;char *o=malloc(n*3+1);if(o){for(size_t i=0;i<n;i++)memcpy(o+i*3,"\u2022",3);o[n*3]=0;}t=o?o:t;}
    if(b->control==CONTROL_TEXT){
        size_t n=strlen(t);float tw=part(p,s,t,(uint32_t)n,0),at=x;int al=s->text_align&15,rtl=s->direction;if(al==CSS_TA_CENTER)at=x+(w-tw)/2;else if(al==CSS_TA_RIGHT||(al==CSS_TA_END&&!rtl)||(al==CSS_TA_START&&rtl))at=x+w-tw;
        if(at<x&&tw>w)at=x;
        letters(p,s,t,n,at,y+roundf((h-a-d)/2)+a,NULL,ink_of(s));
    }else{ /* words wrap at the width of the field */
        float base=y+(lh-a-d)/2+a;
        for(const char *q=t;*q;){
            const char *end=strchr(q,'\n');size_t n=end?(size_t)(end-q):strlen(q),used=n;
            if(part(p,s,q,(uint32_t)n,0)>w&&n){size_t lo=0;for(size_t i=1;i<=n;i++)if(i==n||q[i]==' '){if(part(p,s,q,(uint32_t)i,0)>w)break;lo=i;}if(!lo){lo=1;while(lo<n&&part(p,s,q,(uint32_t)lo+1,0)<=w)lo++;while(lo<n&&((unsigned char)q[lo]&0xc0)==0x80)lo++;}n=used=lo;while(q[used]==' ')used++;if(q[used]=='\n')used++;}
            else used=n+(end?1:0);
            if(base-a<y+h+d)letters(p,s,q,n,x,base,NULL,ink_of(s));
            base+=lh;q+=used;if(!used)break;
        }
    }
    if(t!=c->text)free(t);
    p->clip=keep;
}
int web_option_chosen(web_paint_t *p,const lxb_dom_node_t *n){web_control_t c={.checked=css_attr(n,"selected",NULL)!=NULL};if(p->p->control)p->p->control(p->p->ctx,n,CONTROL_LIST,&c);free(c.text);return c.checked;}
#define FRAME_COLOR 0xff767676u
void web_draw_control(web_paint_t *p,const web_box_t *b){
    const css_style_t *s=b->style;web_control_t c=state(p,b);float x=b->ax,y=b->ay,w=b->w,h=b->h;uint32_t accent=s->accent_set?s->accent:0xff0075ffu,frame=c.disabled?0x4d767676u:FRAME_COLOR;
    if(w<=0||h<=0){free(c.text);return;}
    int native=s->native&&s->appearance!=1;
    switch(b->control){
    case CONTROL_TEXT:case CONTROL_TEXTAREA:
        if(native){rounded(p,x,y,w,h,2,c.disabled?0xfff8f8f8u:s->bg_color,0);rounded(p,x,y,w,h,2,frame,1);}
        field_text(p,b,&c);break;
    case CONTROL_BUTTON:if(native){rounded(p,x,y,w,h,3,c.disabled?0x4defefefu:s->bg_color,0);rounded(p,x,y,w,h,3,frame,1);}break;
    case CONTROL_FILE:{
        float a,d,l,xh,bw=w;const char *t=b->text?b->text:"";web_font_metrics(p->p->fonts,s,&a,&d,&l,&xh);bw=part(p,s,t,b->length,0)+16;
        rounded(p,x,y,bw,h,3,0xffefefefu,0);rounded(p,x,y,bw,h,3,frame,1);float base=y+roundf((h-a-d)/2)+a;letters(p,s,t,b->length,x+8,base,NULL,ink_of(s));
        const char *name=c.text?c.text:"No file chosen";letters(p,s,name,strlen(name),x+bw+4,base,NULL,ink_of(s));break;
    }
    case CONTROL_SELECT:{
        if(native){rounded(p,x,y,w,h,2,s->bg_color,0);rounded(p,x,y,w,h,2,frame,1);}
        float a,d,l,xh,cx=x+content_x(b)+(s->direction?(s->native?13:16):4),cw=w-box_hpad(b)-(s->native?17:20);web_font_metrics(p->p->fonts,s,&a,&d,&l,&xh);web_clip_t keep=p->clip;if(web_frame_of(p).straight)p->clip=web_clip_rect(p->clip,(int)floor(cx*p->m.a+p->m.e),keep.y0,(int)ceil((cx+cw)*p->m.a+p->m.e),keep.y1);
        const char *t=c.text?c.text:b->text;size_t n=c.text?strlen(c.text):b->length;if(t)letters(p,s,t,n,cx,y+content_y(b)+roundf((h-box_vpad(b)-a-d)/2)+a,NULL,ink_of(s));
        p->clip=keep;if(s->appearance!=1){float ax=s->direction?x+9.5f:x+w-9.5f,ay=y+h/2,v[6]={ax-4,ay-2,ax,ay+2,ax+4,ay-2};stroke(p,v,3,2,ink_of(s));}
        break;
    }
    case CONTROL_LIST:break;
    case CONTROL_CHECKBOX:
        if(s->appearance==1)break;
        if(c.checked||c.mixed){
            rounded(p,x,y,w,h,2,c.disabled?0x4d767676u:accent,0);
            if(c.mixed){float v[4]={x+w*0.23f,y+h/2,x+w*0.77f,y+h/2};stroke(p,v,2,h*0.14f,0xffffffffu);}
            else{float v[6]={x+w*0.2f,y+h*0.52f,x+w*0.41f,y+h*0.73f,x+w*0.8f,y+h*0.29f};stroke(p,v,3,w*0.14f,0xffffffffu);}
        }else{rounded(p,x,y,w,h,2,0xffffffffu,0);rounded(p,x,y,w,h,2,frame,1);}
        break;
    case CONTROL_RADIO:
        if(s->appearance==1)break;
        rounded(p,x,y,w,h,w/2,0xffffffffu,0);rounded(p,x,y,w,h,w/2,c.checked?(c.disabled?frame:accent):frame,1);
        if(c.checked)rounded(p,x+w*0.21f,y+h*0.21f,w*0.58f,h*0.58f,w*0.29f,c.disabled?frame:accent,0);
        break;
    case CONTROL_RANGE:{
        if(s->appearance==1)break;
        float v=c.value<0?0.5f:c.value,knob=min_f(16,h),cy=y+h/2,at=x+(w-knob)*v;
        rounded(p,x,cy-4,w,8,4,0xffefefefu,0);rounded(p,x,cy-4,w,8,4,0xffb2b2b2u,1);rounded(p,x,cy-4,at-x+knob/2,8,4,c.disabled?0xffcbcbcbu:accent,0);rounded(p,at,cy-knob/2,knob,knob,knob/2,c.disabled?0xffcbcbcbu:accent,0);break;
    }
    case CONTROL_COLOR:{
        if(native){rounded(p,x,y,w,h,3,0xffefefefu,0);rounded(p,x,y,w,h,3,frame,1);}
        float cx=x+content_x(b)+2,cy=y+content_y(b)+2,cw=w-box_hpad(b)-4,ch=h-box_vpad(b)-4;rounded(p,cx,cy,cw,ch,0,c.color,0);rounded(p,cx,cy,cw,ch,0,0xff777777u,1);break;
    }
    case CONTROL_PROGRESS:case CONTROL_METER:{
        if(s->appearance==1)break;
        float th=min_f(h,b->control==CONTROL_METER?h/2:h*0.5f),ty=y+(h-th)/2;rounded(p,x,ty,w,th,th/2,0xffefefefu,0);rounded(p,x,ty,w,th,th/2,0xffb2b2b2u,1);
        if(c.value>0){ /* cut off at the value */
            web_path_t q={0};uint8_t *own;web_path_rect(&q,s->direction?x+w*(1-c.value):x,ty,w*c.value,th);web_clip_t keep=p->clip;p->clip=web_clip_path(keep,&q,&p->m,0,&own);web_path_free(&q);
            rounded(p,x,ty,w,th,th/2,b->control==CONTROL_METER?0xff107c10u:accent,0);free(own);p->clip=keep;
        }
        else if(c.value<0&&b->control==CONTROL_PROGRESS)rounded(p,x+w*0.3f,ty,w*0.4f,th,th/2,accent,0);
        break;
    }
    default:break;
    }
    free(c.text);
}
