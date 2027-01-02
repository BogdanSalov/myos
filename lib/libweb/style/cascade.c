/* Author stylesheet subset. Lexbor owns parsing and selector matching. */
#include "cascade.h"
#include <lexbor/css/unit/const.h>
#include <lexbor/css/selectors/pseudo_const.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

enum { COLOR, BACKGROUND, SCALE, DISPLAY, WIDTH, HEIGHT, MARGIN, MARGIN_R, MARGIN_B, MARGIN_L, PADDING, PADDING_R, PADDING_B, PADDING_L, BORDER, SIZING, DIRECTION, COLUMNS, GAP, MAX_WIDTH, ALIGN, GROW, SHRINK, BASIS, JUSTIFY, CROSS, POSITION, TOP, RIGHT, BOTTOM, LEFT, RADIUS, CONTENT, GRADIENT, SHADOW, OPACITY, WHITE_SPACE, DECORATION, MIN_HEIGHT, MIN_WIDTH, MAX_HEIGHT, ROW_GAP, COLUMN_GAP, ORDER, SELF_ALIGN, LINE_HEIGHT, VISIBILITY, POINTER_EVENTS, TEXT_TRANSFORM, LIST_STYLE, ASPECT_RATIO, BG_SIZE, BG_POSITION, BG_REPEAT, OVERFLOW_X, OVERFLOW_Y, TEXT_OVERFLOW, TRANSLATE, WRAP, GRID_ROWS, GRID_COL, GRID_ROW, OBJECT_FIT, OBJECT_POSITION, TEXT_INDENT, DECOR_COLOR, DECOR_THICKNESS, FONT_FAMILY, FONT_WEIGHT, FONT_STYLE, CORNER_TL, CORNER_TR, CORNER_BR, CORNER_BL, BORDER_T, BORDER_R, BORDER_B, BORDER_L, BORDER_CT, BORDER_CR, BORDER_CB, BORDER_CL, Z_INDEX, ANIM_NAME, ANIM_DURATION, ANIM_DELAY, ANIM_REPEAT, ANIM_FILL, ANIM_EASE, TRANSITION, TRANSFORM_ORIGIN, LETTER_SPACING, WORD_SPACING, VERTICAL_ALIGN, LINE_CLAMP, SVG_FILL, SVG_STROKE, PROPERTIES };
typedef struct {
    web_style_t *style;
    int inherited_scale,viewport,inherited_font_px,viewport_height,root_font_px;
    uint32_t inherited_background;
    int opacity;
    char *generated;
    const char *source_url;
    uint64_t rank[PROPERTIES];
    web_cascade_t *cascade;web_css_var_t *inherited_scope;int collect_vars,resolving;
    const lxb_css_rule_declaration_list_t *declarations;
} match_t;

static int component(const lxb_css_value_number_percentage_t *v,double scale) {
    double n;
    if(v->type==LXB_CSS_VALUE__PERCENTAGE)n=v->u.percentage.num*scale/100.0;
    else if(v->type==LXB_CSS_VALUE__NUMBER)n=v->u.number.num*(scale==255.0?1.0:scale);
    else return -1;
    if(!(n>=0))n=0;
    if(n>scale)n=scale;
    return (int)(n+0.5);
}
static int rgba(const lxb_css_value_color_t *c,uint32_t *v,unsigned *alpha) {
    *alpha=255;
    if(!c) return 0;
    switch(c->type) {
    case LXB_CSS_COLOR_HEX: {
        /* Lexbor keeps one digit per channel for #rgb and #rgba. */
        int type=c->u.hex.type;
        unsigned k=type==LXB_CSS_PROPERTY_COLOR_HEX_TYPE_3||type==LXB_CSS_PROPERTY_COLOR_HEX_TYPE_4?17:1;
        if(type==LXB_CSS_PROPERTY_COLOR_HEX_TYPE_4||type==LXB_CSS_PROPERTY_COLOR_HEX_TYPE_8)*alpha=c->u.hex.rgba.a*k;
        *v=(c->u.hex.rgba.r*k<<16)|(c->u.hex.rgba.g*k<<8)|c->u.hex.rgba.b*k;
        return 1;
    }
    case LXB_CSS_COLOR_RGB: case LXB_CSS_COLOR_RGBA: {
        int r=component(&c->u.rgb.r,255),g=component(&c->u.rgb.g,255),b=component(&c->u.rgb.b,255);
        if(r<0||g<0||b<0)return 0;
        int a=component(&c->u.rgb.a,1); /* use full precision below */
        if(a>=0){double value=c->u.rgb.a.type==LXB_CSS_VALUE__PERCENTAGE?c->u.rgb.a.u.percentage.num/100.0:c->u.rgb.a.u.number.num;
            *alpha=!(value>=0)?0:value>=1?255:(unsigned)(value*255+0.5);}
        *v=((uint32_t)r<<16)|((uint32_t)g<<8)|(uint32_t)b;return 1;
    }
    case LXB_CSS_COLOR_TRANSPARENT: *v=WEB_TRANSPARENT; return 1;
    case LXB_CSS_COLOR_BLACK: *v=0x000000; return 1;
    case LXB_CSS_COLOR_WHITE: *v=0xffffff; return 1;
    case LXB_CSS_COLOR_RED: *v=0xff0000; return 1;
    case LXB_CSS_COLOR_BLUE: *v=0x0000ff; return 1;
    case LXB_CSS_COLOR_GREEN: *v=0x008000; return 1;
    case LXB_CSS_COLOR_GRAY: case LXB_CSS_COLOR_GREY: *v=0x808080; return 1;
    case LXB_CSS_COLOR_ORANGE: *v=0xffa500; return 1;
    case LXB_CSS_COLOR_PURPLE: *v=0x800080; return 1;
    case LXB_CSS_COLOR_YELLOW: *v=0xffff00; return 1;
    case LXB_CSS_COLOR_NAVY: *v=0x000080; return 1;
    case LXB_CSS_COLOR_SILVER: *v=0xc0c0c0; return 1;
    case LXB_CSS_COLOR_TEAL: *v=0x008080; return 1;
    case LXB_CSS_COLOR_AQUA: *v=0x00ffff; return 1;
    case LXB_CSS_COLOR_LIME: *v=0x00ff00; return 1;
    case LXB_CSS_COLOR_MAROON: *v=0x800000; return 1;
    case LXB_CSS_COLOR_FUCHSIA: *v=0xff00ff; return 1;
    case LXB_CSS_COLOR_OLIVE: *v=0x808000; return 1;
    default: return 0;
    }
}
static int rgb(const lxb_css_value_color_t *c,uint32_t *v) { unsigned alpha;return rgba(c,v,&alpha); }
static int px(match_t *m,const lxb_css_value_length_percentage_t *v,int *out) {
    if(!v)return 0;
    if(v->type==LXB_CSS_VALUE__NUMBER && v->u.length.num==0){*out=0;return 1;}
    if(v->type!=LXB_CSS_VALUE__LENGTH)return 0;
    double n=v->u.length.num;
    /* Lexbor stores all unit categories in a generic enum. */
    switch((unsigned)v->u.length.unit) {
    case LXB_CSS_UNIT_PX: break;
    case LXB_CSS_UNIT_VW: n*= (m->viewport>0?m->viewport:1024)/100.0;break;
    case LXB_CSS_UNIT_EM: n*=m->inherited_font_px?m->inherited_font_px:16;break;
    case LXB_CSS_UNIT_REM: n*=m->root_font_px?m->root_font_px:16;break;
    case LXB_CSS_UNIT_VH:n*=(m->viewport_height?m->viewport_height:768)/100.0;break;
    case LXB_CSS_UNIT_CH:n*=(m->inherited_font_px?m->inherited_font_px:16)*0.5;break;
    case LXB_CSS_UNIT_PT: n*=96.0/72.0; break;
    default: return 0;
    }
    if(!(n>=0 && n<=4096)) return 0;
    *out=(int)n; return 1;
}
static int rank_set(match_t *m,unsigned k,uint64_t rank) {
    if(rank<m->rank[k]) return 0;
    m->rank[k]=rank; return 1;
}
static void edge(match_t *m,unsigned first,int *edges,unsigned i,
                 const lxb_css_value_length_percentage_t *v,uint64_t rank) {
    int n;
    if(px(m,v,&n) && rank_set(m,first+i,rank)) {
        edges[i]=n;
        if(first==MARGIN) m->style->box.auto_margin &= ~(1u<<i);
    } else if(first==MARGIN && v && v->type==LXB_CSS_VALUE_AUTO && rank_set(m,first+i,rank)) {
        edges[i]=0; m->style->box.auto_margin |= 1u<<i;
    }
}
/* A shorthand with one to three values: Lexbor leaves the missing sides undefined. */
static void edges(match_t *m,unsigned first,int *out,const lxb_css_value_length_percentage_t *top,
                  const lxb_css_value_length_percentage_t *right,const lxb_css_value_length_percentage_t *bottom,
                  const lxb_css_value_length_percentage_t *left,uint64_t rank) {
    if(right->type==LXB_CSS_VALUE__UNDEF)right=top;
    if(bottom->type==LXB_CSS_VALUE__UNDEF)bottom=top;
    if(left->type==LXB_CSS_VALUE__UNDEF)left=right;
    edge(m,first,out,0,top,rank);edge(m,first,out,1,right,rank);
    edge(m,first,out,2,bottom,rank);edge(m,first,out,3,left,rank);
}
static int hexval(unsigned char c) {
    if(c>='0'&&c<='9')return c-'0';
    if(c>='a'&&c<='f')return c-'a'+10;
    if(c>='A'&&c<='F')return c-'A'+10;
    return -1;
}
static const char *paint_color(const char *s,uint32_t *out) {
    while(*s==' '||*s=='\t')s++;
    if(*s!='#')return NULL;
    s++;unsigned n=0,v=0;int x;
    while(n<7 && (x=hexval((unsigned char)*s))>=0){v=v*16+(unsigned)x;n++;s++;}
    if(n==3)v=((v&0xf00)*17u<<8)|((v&0x0f0)*17u<<4)|((v&0x00f)*17u);
    else if(n!=6)return NULL;
    *out=v;while(*s==' '||*s=='\t')s++;return s;
}
static int gradient_value(const char *s,int *direction,uint32_t *a,uint32_t *b) {
    if(strncasecmp(s,"linear-gradient(",16))return 0;
    s+=16;while(*s==' '||*s=='\t')s++;
    *direction=1;
    if(!strncasecmp(s,"to right,",9)){*direction=2;s+=9;}
    else if(!strncasecmp(s,"to bottom,",10))s+=10;
    s=paint_color(s,a);if(!s||*s++!=',')return 0;
    s=paint_color(s,b);if(!s||*s++!=')')return 0;
    while(*s==' '||*s=='\t')s++;
    return !*s;
}
static int generated_string(const char *s,char out[256]) {
    size_t at=0;
    while(*s==' '||*s=='\t')s++;
    if(!strcmp(s,"none")||!strcmp(s,"normal")){out[0]=0;return 1;}
    if(*s!='"'&&*s!='\'')return 0;
    char q=*s++;
    while(*s && *s!=q) {
        unsigned cp=(unsigned char)*s++;
        if(cp=='\\'&&*s) {
            int v=hexval((unsigned char)*s);
            if(v>=0) {
                cp=0;unsigned n=0;
                while(n<6 && (v=hexval((unsigned char)*s))>=0){cp=cp*16+v;s++;n++;}
                if(*s==' '||*s=='\t'||*s=='\n')s++;
                if(!cp||cp>0x10ffff||(cp>=0xd800&&cp<=0xdfff))cp=0xfffd;
            } else {cp=(unsigned char)*s++;if(cp=='\n')continue;}
        } else {
            if(at>=255)return 0;
            out[at++]=(char)cp;continue;
        }
        if(at>251)return 0;
        if(cp<128)out[at++]=(char)cp;
        else if(cp<2048){out[at++]=(char)(0xc0|(cp>>6));out[at++]=(char)(0x80|(cp&63));}
        else if(cp<65536){out[at++]=(char)(0xe0|(cp>>12));out[at++]=(char)(0x80|((cp>>6)&63));out[at++]=(char)(0x80|(cp&63));}
        else {out[at++]=(char)(0xf0|(cp>>18));out[at++]=(char)(0x80|((cp>>12)&63));out[at++]=(char)(0x80|((cp>>6)&63));out[at++]=(char)(0x80|(cp&63));}
    }
    if(*s++!=q)return 0;
    while(*s==' '||*s=='\t')s++;
    if(*s)return 0;
    out[at]=0;return 1;
}
/* Lexbor preserves unknown property declarations as custom values. */
/* Logical dimensions currently follow horizontal LTR writing mode. */
static int simple_length(match_t *m,const char *s,int *n,int *percent){
    char *end;double v=strtod(s,&end);if(end==s||!(v>=0&&v<=4096))return 0;
    *percent=0;
    if(!strcasecmp(end,"px")||(!*end&&v==0)){}
    else if(!strcasecmp(end,"rem"))v*=m->root_font_px?m->root_font_px:16;
    else if(!strcasecmp(end,"em"))v*=m->inherited_font_px?m->inherited_font_px:16;
    else if(!strcasecmp(end,"vh")||!strcasecmp(end,"dvh")||!strcasecmp(end,"svh")||!strcasecmp(end,"lvh"))v*=(m->viewport_height?m->viewport_height:768)/100.0;
    else if(!strcasecmp(end,"vw"))v*=m->viewport/100.0;
    else if(!strcmp(end,"%")&&v<=100)*percent=1;
    else return 0;
    if(v>4096)return 0;*n=(int)(v+0.5);return 1;
}
static int token_length(match_t *m,const char **p,int *n,int *pct,int *automatic){
    char s[48];size_t len=0;while(**p==' '||**p=='\t')++*p;
    while(**p&&**p!=' '&&**p!='\t'){if(len==sizeof(s)-1)return 0;s[len++]=*(*p)++;}
    s[len]=0;*automatic=!strcasecmp(s,"auto");
    if(*automatic){*n=*pct=0;return 1;}
    return simple_length(m,s,n,pct);
}
static int grid_tracks(match_t *m,const char *p,int tracks[12]){
    int n=0;
    while(*p){
        while(*p==' '||*p=='\t')p++;
        if(!*p)break;
        if(n==12)return 0;
        char token[48];size_t len=0;
        while(*p&&*p!=' '&&*p!='\t'){if(len==47)return 0;token[len++]=*p++;}
        token[len]=0;
        char *end;double v=strtod(token,&end);int pct=0,k=0;
        if(!strcmp(token,"auto"))tracks[n++]=0;
        else if(end!=token&&!strcmp(end,"fr")&&v>0&&v<=100)tracks[n++]=-(int)(v*100+0.5);
        else if(simple_length(m,token,&k,&pct)&&!pct)tracks[n++]=k;
        else return 0;
    }
    return n;
}
static int grid_place(const char *s,int *start,int *span){
    int a=0,b=0,used=0;*start=0;*span=1;
    if(!strcmp(s,"auto"))return 1;
    if(sscanf(s,"span %2d %n",&b,&used)==1&&used&&!s[used]&&b>=1&&b<=12){*span=b;return 1;}
    used=0;
    if(sscanf(s,"%2d / span %2d %n",&a,&b,&used)==2&&used&&!s[used]&&a>=1&&a<=64&&b>=1&&b<=12){*start=a;*span=b;return 1;}
    used=0;
    if(sscanf(s,"%2d / %2d %n",&a,&b,&used)==2&&used&&!s[used]&&a>=1&&b>a&&b-a<=12&&b<=65){*start=a;*span=b-a;return 1;}
    used=0;
    if(sscanf(s,"%2d %n",&a,&used)==1&&used&&!s[used]&&a>=1&&a<=64){*start=a;return 1;}
    return 0;
}
static int signed_length(match_t *m,const char *s,int *n,int *pct){
    int sign=1;if(*s=='-'){sign=-1;s++;}
    if(!simple_length(m,s,n,pct))return 0;
    *n*=sign;return 1;
}
static int time_value(const char *s,int *ms){
    char *end;double n=strtod(s,&end);if(end==s||!(n>=0&&n<=60000))return 0;
    if(!strcmp(end,"s"))n*=1000;else if(strcmp(end,"ms")&&(*end||n!=0))return 0;
    if(n>60000)return 0;*ms=(int)n;return 1;
}
static int animation_name(const char *s){
    if(!*s||strlen(s)>=64)return 0;
    for(;*s;s++)if(!((*s>='a'&&*s<='z')||(*s>='A'&&*s<='Z')||(*s>='0'&&*s<='9')||*s=='_'||*s=='-'))return 0;
    return 1;
}
/* CSS 2D transform list; matrix multiplication is in declaration order. */
static void affine_mul(double a[6],const double b[6]){
    double r[6]={a[0]*b[0]+a[2]*b[1],a[1]*b[0]+a[3]*b[1],a[0]*b[2]+a[2]*b[3],a[1]*b[2]+a[3]*b[3],a[0]*b[4]+a[2]*b[5]+a[4],a[1]*b[4]+a[3]*b[5]+a[5]};
    memcpy(a,r,sizeof(r));
}
static int affine_parse(match_t *m,const char *s,double out[6]){
    double a[6]={1,0,0,1,0,0};unsigned count=0;
    while(*s){
        while(*s==' '||*s=='\t')s++;if(!*s)break;if(++count>12)return 0;
        const char *open=strchr(s,'('),*close=open?strchr(open+1,')'):NULL;if(!open||!close||open-s>16||close-open>200)return 0;
        char name[17],args[201];memcpy(name,s,open-s);name[open-s]=0;memcpy(args,open+1,close-open-1);args[close-open-1]=0;
        double b[6]={1,0,0,1,0,0},num[6];char unit[6][12];unsigned n=0;char *p=args;
        while(*p){
            while(*p==' '||*p=='\t'||*p==',')p++;if(!*p)break;if(n==6)return 0;
            char *end;double v=strtod(p,&end);if(end==p||!isfinite(v)||fabs(v)>100000)return 0;num[n]=v;p=end;
            size_t u=0;while(*p&&*p!=' '&&*p!='\t'&&*p!=','){if(u==11)return 0;unit[n][u++]=*p++;}unit[n][u]=0;n++;
        }
        if(!strcmp(name,"matrix")&&n==6){for(unsigned i=0;i<6;i++){if(unit[i][0])return 0;b[i]=num[i];}}
        else if(!strcmp(name,"rotate")&&n==1){
            double angle=num[0];if(!strcmp(unit[0],"deg"))angle*=3.141592653589793/180;else if(!strcmp(unit[0],"turn"))angle*=6.283185307179586;else if(strcmp(unit[0],"rad")&&(unit[0][0]||angle))return 0;
            b[0]=b[3]=cos(angle);b[1]=sin(angle);b[2]=-b[1];
        }else if((!strcmp(name,"scale")||!strcmp(name,"scaleX")||!strcmp(name,"scaleY"))&&(n==1||(!strcmp(name,"scale")&&n==2))){
            if(unit[0][0]||(n==2&&unit[1][0]))return 0;
            b[0]=!strcmp(name,"scaleY")?1:num[0];b[3]=!strcmp(name,"scaleX")?1:n==2?num[1]:num[0];
        }else if((!strcmp(name,"translate")||!strcmp(name,"translateX")||!strcmp(name,"translateY"))&&(n==1||(!strcmp(name,"translate")&&n==2))){
            int v[2]={0};for(unsigned i=0;i<n;i++){
                char len[64];int pct;snprintf(len,sizeof(len),"%.5f%s",num[i],unit[i]);if(!signed_length(m,len,&v[i],&pct)||pct)return 0;
            }
            b[4]=!strcmp(name,"translateY")?0:v[0];b[5]=!strcmp(name,"translateY")?v[0]:v[1];
        }else if((!strcmp(name,"skewX")||!strcmp(name,"skewY"))&&n==1){
            double angle=num[0];if(!strcmp(unit[0],"deg"))angle*=3.141592653589793/180;else if(strcmp(unit[0],"rad"))return 0;
            double k=tan(angle);if(!isfinite(k)||fabs(k)>16)return 0;b[!strcmp(name,"skewX")?2:1]=k;
        }else return 0;
        affine_mul(a,b);for(unsigned i=0;i<6;i++)if(!isfinite(a[i])||fabs(a[i])>(i<4?16:32768))return 0;
        s=close+1;
    }
    double det=a[0]*a[3]-a[1]*a[2];if(!count||fabs(det)<0.0001)return 0;memcpy(out,a,sizeof(a));return 1;
}
static int logical(match_t *m,const char *name,const char *value,uint64_t rank){
    web_box_style_t *b=&m->style->box;int n=0,pct=0,automatic=0;
    const char *p=value;
    if(!strcmp(name,"fill")||!strcmp(name,"stroke")){
        if(strlen(value)>=96||strpbrk(value,";{}<>"))return 0;
        if(strncmp(value,"url(#",5)&&strcmp(value,"none")&&strcmp(value,"currentColor")&&strcmp(value,"inherit")){
            /* Solid presentation colors are validated by the SVG rasterizer. */
            if(strchr(value,'(')&&strncmp(value,"rgb(",4))return 0;
        }
        if(!strcmp(value,"inherit"))return 1;
        if(!strcmp(name,"fill")){if(rank_set(m,SVG_FILL,rank))strcpy(m->style->svg_fill,value);}
        else if(rank_set(m,SVG_STROKE,rank))strcpy(m->style->svg_stroke,value);return 1;
    }
    if(!strcmp(name,"letter-spacing")||!strcmp(name,"word-spacing")){
        int value_px=0;if(strcmp(value,"normal")&&(!signed_length(m,value,&value_px,&pct)||pct||value_px< -32||value_px>64))return 0;
        unsigned k=!strcmp(name,"letter-spacing")?LETTER_SPACING:WORD_SPACING;
        if(rank_set(m,k,rank)){if(k==LETTER_SPACING)m->style->letter_spacing=value_px;else m->style->word_spacing=value_px;}return 1;
    }
    if(!strcmp(name,"vertical-align")){
        int v=!strcmp(value,"baseline")?0:!strcmp(value,"top")?1:!strcmp(value,"middle")?2:!strcmp(value,"bottom")?3:-1;
        if(v<0)return 0;if(rank_set(m,VERTICAL_ALIGN,rank))m->style->vertical_align=v;return 1;
    }
    if(!strcmp(name,"line-clamp")||!strcmp(name,"-webkit-line-clamp")){
        char *end;long count=strtol(value,&end,10);
        if(!strcmp(value,"none"))count=0;else if(end==value||*end||count<1||count>128)return 0;
        if(rank_set(m,LINE_CLAMP,rank))m->style->line_clamp=(int)count;return 1;
    }
    if(!strcmp(name,"animation-name")){
        if(!animation_name(value))return 0;
        if(rank_set(m,ANIM_NAME,rank))strcpy(m->style->animation_name,value);return 1;
    }
    if(!strcmp(name,"animation-duration")||!strcmp(name,"animation-delay")){
        int ms;if(!time_value(value,&ms))return 0;
        if(!strcmp(name,"animation-duration")){if(rank_set(m,ANIM_DURATION,rank))b->animation_ms=ms;}
        else if(rank_set(m,ANIM_DELAY,rank))b->animation_delay=ms;return 1;
    }
    if(!strcmp(name,"animation-iteration-count")){
        char *end;long repeat=strtol(value,&end,10);if(!strcmp(value,"infinite"))repeat=-1;
        else if(end==value||*end||repeat<1||repeat>1000)return 0;
        if(rank_set(m,ANIM_REPEAT,rank))b->animation_repeat=(int)repeat;return 1;
    }
    if(!strcmp(name,"animation-fill-mode")){
        int mode=!strcmp(value,"none")?0:!strcmp(value,"forwards")?1:!strcmp(value,"backwards")?2:!strcmp(value,"both")?3:-1;
        if(mode<0)return 0;if(rank_set(m,ANIM_FILL,rank))b->animation_fill=mode;return 1;
    }
    if(!strcmp(name,"animation-timing-function")){
        int mode=!strcmp(value,"linear")?0:!strcmp(value,"ease-in")?1:!strcmp(value,"ease-out")?2:!strcmp(value,"ease")||!strcmp(value,"ease-in-out")?3:-1;
        if(mode<0)return 0;if(rank_set(m,ANIM_EASE,rank))b->animation_ease=mode;return 1;
    }
    if(!strcmp(name,"animation")){
        char copy[256];if(strlen(value)>=sizeof(copy))return 0;strcpy(copy,value);
        char anim[64]="none",*save=NULL;int duration=0,delay=0,repeat=1,fill=0,ease=3,times=0,names=0;
        for(char *token=strtok_r(copy," \t",&save);token;token=strtok_r(NULL," \t",&save)){
            int ms;if(time_value(token,&ms)){if(times==0)duration=ms;else if(times==1)delay=ms;else return 0;times++;continue;}
            if(!strcmp(token,"infinite")){repeat=-1;continue;}
            if(!strcmp(token,"linear")){ease=0;continue;}
            if(!strcmp(token,"ease-in")){ease=1;continue;}
            if(!strcmp(token,"ease-out")){ease=2;continue;}
            if(!strcmp(token,"ease")||!strcmp(token,"ease-in-out")){ease=3;continue;}
            if(!strcmp(token,"forwards")){fill=1;continue;}
            if(!strcmp(token,"backwards")){fill=2;continue;}
            if(!strcmp(token,"both")){fill=3;continue;}
            char *end;long r=strtol(token,&end,10);
            if(end!=token&&!*end&&r>=1&&r<=1000){repeat=(int)r;continue;}
            if(!animation_name(token)||names++)return 0;strcpy(anim,token);
        }
        if(rank_set(m,ANIM_NAME,rank))strcpy(m->style->animation_name,anim);
        if(rank_set(m,ANIM_DURATION,rank))b->animation_ms=duration;
        if(rank_set(m,ANIM_DELAY,rank))b->animation_delay=delay;
        if(rank_set(m,ANIM_REPEAT,rank))b->animation_repeat=repeat;
        if(rank_set(m,ANIM_FILL,rank))b->animation_fill=fill;
        if(rank_set(m,ANIM_EASE,rank))b->animation_ease=ease;
        return 1;
    }
    if(!strcmp(name,"transition")){
        int ms=0;
        if(strcmp(value,"none")){
            char prop[32],duration[32],timing[32];int used=0;
            int count=sscanf(value,"%31s %31s %31s %n",prop,duration,timing,&used);
            if(count==2)strcpy(timing,"linear");
            else if(count!=3||!used||value[used])return 0;
            if((strcmp(prop,"transform")&&strcmp(prop,"translate")&&strcmp(prop,"all"))||strcmp(timing,"linear")||!time_value(duration,&ms))return 0;
        }
        if(rank_set(m,TRANSITION,rank))b->transition_ms=ms;return 1;
    }
    if(!strcmp(name,"border-radius")||!strcmp(name,"border-top-left-radius")||!strcmp(name,"border-top-right-radius")||!strcmp(name,"border-bottom-right-radius")||!strcmp(name,"border-bottom-left-radius")){
        int vals[4]={0},count=0;
        while(*p){
            if(count==4||!token_length(m,&p,&n,&pct,&automatic)||pct||automatic||n>128)return 0;
            vals[count++]=n;while(*p==' '||*p=='\t')p++;
        }
        if(!count)return 0;
        int side=!strcmp(name,"border-top-left-radius")?0:!strcmp(name,"border-top-right-radius")?1:!strcmp(name,"border-bottom-right-radius")?2:!strcmp(name,"border-bottom-left-radius")?3:-1;
        if(side>=0){
            if(count!=1)return 0;
            if(rank_set(m,CORNER_TL+side,rank)){b->corners[side]=vals[0];b->corner_mask|=1u<<side;}
        }else{
            if(count==1)vals[1]=vals[2]=vals[3]=vals[0];
            else if(count==2){vals[2]=vals[0];vals[3]=vals[1];}
            else if(count==3)vals[3]=vals[1];
            if(rank_set(m,RADIUS,rank))b->radius=vals[0];
            for(unsigned i=0;i<4;i++)if(rank_set(m,CORNER_TL+i,rank)){b->corners[i]=vals[i];b->corner_mask|=1u<<i;}
        }
        return 1;
    }
    if(!strcmp(name,"background-size")){
        int size=!strcmp(value,"auto")?0:!strcmp(value,"cover")?1:!strcmp(value,"contain")?2:3;
        int width=0,height=0,px=0,py=0;
        if(size==3){
            char a[48],z[48];int used=0,count=sscanf(value,"%47s %47s %n",a,z,&used);
            if(count==1)strcpy(z,"auto");else if(count!=2||!used||value[used])return 0;
            if(strcmp(a,"auto")&&(!simple_length(m,a,&width,&px)||px))return 0;
            if(strcmp(z,"auto")&&(!simple_length(m,z,&height,&py)||py))return 0;
            if(!width&&!height)size=0;
        }
        if(rank_set(m,BG_SIZE,rank)){b->bg_size=size;b->bg_width=width;b->bg_height=height;}return 1;
    }
    if(!strcmp(name,"background-repeat")){
        int repeat=!strcmp(value,"repeat")?0:!strcmp(value,"no-repeat")?1:!strcmp(value,"repeat-x")?2:!strcmp(value,"repeat-y")?3:-1;
        if(repeat<0)return 0;if(rank_set(m,BG_REPEAT,rank))b->bg_repeat=repeat;return 1;
    }
    if(!strcmp(name,"background-position")){
        char a[32],z[32];int used=0,count=sscanf(value,"%31s %31s %n",a,z,&used);
        if(count==1){if(!strcmp(a,"top")||!strcmp(a,"bottom")){strcpy(z,a);strcpy(a,"center");}else strcpy(z,"center");}
        else if(count!=2||!used||value[used])return 0;
        int x=0,y=0;
        if(!strcmp(a,"left"))x=0;else if(!strcmp(a,"center"))x=50;else if(!strcmp(a,"right"))x=100;
        else if(!simple_length(m,a,&x,&pct)||!pct)return 0;
        if(!strcmp(z,"top"))y=0;else if(!strcmp(z,"center"))y=50;else if(!strcmp(z,"bottom"))y=100;
        else if(!simple_length(m,z,&y,&pct)||!pct)return 0;
        if(rank_set(m,BG_POSITION,rank)){b->bg_position_set=1;b->bg_x=x;b->bg_y=y;}return 1;
    }
    if(!strcmp(name,"overflow")||!strcmp(name,"overflow-x")||!strcmp(name,"overflow-y")){
        char a[24],z[24];int used=0;
        int count=sscanf(value,"%23s %23s %n",a,z,&used);
        if(count==1)strcpy(z,a);else if(count!=2||!used||value[used]||strcmp(name,"overflow"))return 0;
        int x=!strcmp(a,"visible")?0:!strcmp(a,"hidden")||!strcmp(a,"clip")?1:!strcmp(a,"auto")?2:!strcmp(a,"scroll")?3:-1;
        int y=!strcmp(z,"visible")?0:!strcmp(z,"hidden")||!strcmp(z,"clip")?1:!strcmp(z,"auto")?2:!strcmp(z,"scroll")?3:-1;
        if(x<0||y<0)return 0;
        if(strcmp(name,"overflow-y")&&rank_set(m,OVERFLOW_X,rank))b->overflow_x=x;
        if(strcmp(name,"overflow-x")&&rank_set(m,OVERFLOW_Y,rank))b->overflow_y=y;
        return 1;
    }
    if(!strcmp(name,"transform-origin")){
        char a[32],z[32];int used=0,count=sscanf(value,"%31s %31s %n",a,z,&used);
        if(count==1)strcpy(z,"center");else if(count!=2||!used||value[used])return 0;
        int x=0,y=0;
        if(!strcmp(a,"left"))x=0;else if(!strcmp(a,"center"))x=50;else if(!strcmp(a,"right"))x=100;else if(!simple_length(m,a,&x,&pct)||!pct)return 0;
        if(!strcmp(z,"top"))y=0;else if(!strcmp(z,"center"))y=50;else if(!strcmp(z,"bottom"))y=100;else if(!simple_length(m,z,&y,&pct)||!pct)return 0;
        if(rank_set(m,TRANSFORM_ORIGIN,rank)){b->origin_x=x;b->origin_y=y;b->origin_set=1;}return 1;
    }
    if(!strcmp(name,"transform")||!strcmp(name,"translate")){
        int x=0,y=0,xp=0,yp=0,scale=0;
        if(!strcmp(name,"transform")&&strcmp(value,"none")){
            const char *end=strchr(value,')');int multiple=end&&end[1];
            if(multiple||!strncmp(value,"rotate(",7)||!strncmp(value,"matrix(",7)||!strncmp(value,"skew",4)||!strncmp(value,"scaleX(",7)||!strncmp(value,"scaleY(",7)||(!strncmp(value,"scale(",6)&&strchr(value,','))){
                double a[6];if(!affine_parse(m,value,a))return 0;
                if(rank_set(m,TRANSLATE,rank)){memcpy(b->affine,a,sizeof(a));b->affine_set=1;b->translate_x=b->translate_y=b->translate_percent=b->transform_scale=0;}return 1;
            }
        }
        if(!strcmp(name,"transform")&&!strncmp(value,"scale(",6)){
            char *end;double n=strtod(value+6,&end);
            if(end==value+6||strcmp(end,")")||!(n>=0.25&&n<=4))return 0;
            scale=(int)(n*1000+0.5);
            if(rank_set(m,TRANSLATE,rank)){b->transform_scale=scale;b->affine_set=0;b->translate_x=b->translate_y=b->translate_percent=0;}return 1;
        }
        if(strcmp(value,"none")){
            char a[48],z[48];int used=0;
            if(!strcmp(name,"translate")){
                int count=sscanf(value,"%47s %47s %n",a,z,&used);
                if(count==1)strcpy(z,"0");else if(count!=2||!used||value[used])return 0;
            }else if(sscanf(value,"translate( %47[^, ] , %47[^) ] ) %n",a,z,&used)==2&&used&&!value[used]){}
            else{
                used=0;
                if(sscanf(value,"translateX( %47[^) ] ) %n",a,&used)==1&&used&&!value[used])strcpy(z,"0");
                else {used=0;if(sscanf(value,"translateY( %47[^) ] ) %n",z,&used)==1&&used&&!value[used])strcpy(a,"0");else return 0;}
            }
            if(!signed_length(m,a,&x,&xp)||!signed_length(m,z,&y,&yp))return 0;
        }
        if(rank_set(m,TRANSLATE,rank)){b->translate_x=x;b->translate_y=y;b->translate_percent=xp|(yp<<1);b->transform_scale=0;b->affine_set=0;}
        return 1;
    }
    if(!strcmp(name,"grid-template-columns")||!strcmp(name,"grid-template-rows")){
        int tracks[12]={0},count=grid_tracks(m,value,tracks);
        if(!count){
            int repeat=0,used=0;char track[48];
            if(sscanf(value,"repeat( %2d , %47[^)] ) %n",&repeat,track,&used)==2&&used&&!value[used]&&repeat>=1&&repeat<=12){
                int one[12]={0};if(grid_tracks(m,track,one)==1){count=repeat;for(int i=0;i<count;i++)tracks[i]=one[0];}
            }
        }
        if(!count)return 0;
        if(!strcmp(name,"grid-template-columns")){
            if(rank_set(m,COLUMNS,rank)){b->columns=count;memcpy(b->grid_widths,tracks,sizeof(tracks));}
        }else if(rank_set(m,GRID_ROWS,rank)){b->grid_rows=count;memcpy(b->grid_heights,tracks,sizeof(tracks));}
        return 1;
    }
    if(!strcmp(name,"grid-column")||!strcmp(name,"grid-row")){
        int start,span;if(!grid_place(value,&start,&span))return 0;
        if(!strcmp(name,"grid-column")){if(rank_set(m,GRID_COL,rank)){b->grid_col=start;b->grid_span=span;}}
        else if(rank_set(m,GRID_ROW,rank)){b->grid_row=start;b->grid_row_span=span;}
        return 1;
    }
    if(!strcmp(name,"row-gap")||!strcmp(name,"column-gap")||!strcmp(name,"gap")){
        int second=0,sp=0,sa=0;
        if(!strcmp(p,"normal"))n=second=0;
        else{
            if(!token_length(m,&p,&n,&pct,&automatic)||pct||automatic||n>512)return 0;
            while(*p==' '||*p=='\t')p++;
            second=n;
            if(*p&&(!token_length(m,&p,&second,&sp,&sa)||sp||sa||second>512||*p||strcmp(name,"gap")))return 0;
        }
        if(strcmp(name,"column-gap")&&rank_set(m,ROW_GAP,rank)){b->row_gap=n;b->row_gap_set=1;}
        if(strcmp(name,"row-gap")&&rank_set(m,COLUMN_GAP,rank)){b->column_gap=second;b->column_gap_set=1;}
        if(!strcmp(name,"gap")&&rank_set(m,GAP,rank))b->gap=n;
        return 1;
    }
    if(!strcmp(name,"aspect-ratio")){
        int a=0,z=1,used=0;
        if(!strcmp(value,"auto")){if(rank_set(m,ASPECT_RATIO,rank))b->aspect_w=b->aspect_h=0;return 1;}
        if(sscanf(value,"%4d / %4d %n",&a,&z,&used)!=2||!used||value[used]){
            used=0;z=1;if(sscanf(value,"%4d %n",&a,&used)!=1||!used||value[used])return 0;
        }
        if(a<1||z<1||a>4096||z>4096)return 0;
        if(rank_set(m,ASPECT_RATIO,rank)){b->aspect_w=a;b->aspect_h=z;}return 1;
    }
    if(!strcmp(name,"object-fit")){
        int fit=!strcmp(value,"fill")?1:!strcmp(value,"contain")?2:!strcmp(value,"cover")?3:!strcmp(value,"none")?4:!strcmp(value,"scale-down")?5:0;
        if(!fit)return 0;
        if(rank_set(m,OBJECT_FIT,rank))b->object_fit=fit;
        return 1;
    }
    if(!strcmp(name,"object-position")){
        char a[32],z[32];int used=0;
        if(sscanf(value,"%31s %31s %n",a,z,&used)!=2||!used||value[used])return 0;
        int x=0,y=0;
        if(!strcmp(a,"left"))x=0;else if(!strcmp(a,"center"))x=50;else if(!strcmp(a,"right"))x=100;
        else if(!simple_length(m,a,&x,&pct)||!pct)return 0;
        if(!strcmp(z,"top"))y=0;else if(!strcmp(z,"center"))y=50;else if(!strcmp(z,"bottom"))y=100;
        else if(!simple_length(m,z,&y,&pct)||!pct)return 0;
        if(rank_set(m,OBJECT_POSITION,rank)){b->object_x=x;b->object_y=y;b->object_position_set=1;}return 1;
    }
    if(!strcmp(name,"text-decoration-thickness")){
        if(!strcmp(value,"auto"))n=0;
        else if(!simple_length(m,value,&n,&pct)||pct||n>16)return 0;
        if(rank_set(m,DECOR_THICKNESS,rank))m->style->decoration_thickness=n;
        return 1;
    }
    if(!strcmp(name,"pointer-events")){
        if(strcmp(value,"none")&&strcmp(value,"auto"))return 0;
        if(rank_set(m,POINTER_EVENTS,rank))m->style->pointer_none=!strcmp(value,"none");return 1;
    }
    if(!strcmp(name,"list-style-type")||!strcmp(name,"list-style")){
        int type=!strcmp(value,"none")?1:!strcmp(value,"disc")?2:!strcmp(value,"circle")?3:!strcmp(value,"square")?4:!strcmp(value,"decimal")?5:0;
        if(!type)return 0;if(rank_set(m,LIST_STYLE,rank))m->style->list_style=type;return 1;
    }
    unsigned k=PROPERTIES;
    if(!strcmp(name,"width")||!strcmp(name,"inline-size"))k=WIDTH;
    else if(!strcmp(name,"height")||!strcmp(name,"block-size"))k=HEIGHT;
    else if(!strcmp(name,"min-inline-size"))k=MIN_WIDTH;
    else if(!strcmp(name,"max-inline-size"))k=MAX_WIDTH;
    else if(!strcmp(name,"min-height")||!strcmp(name,"min-block-size"))k=MIN_HEIGHT;
    else if(!strcmp(name,"max-height")||!strcmp(name,"max-block-size"))k=MAX_HEIGHT;
    if(k!=PROPERTIES){
        if(k==WIDTH){int intrinsic=!strcmp(value,"min-content")?1:!strcmp(value,"max-content")?2:!strcmp(value,"fit-content")?3:0;
            if(intrinsic){if(rank_set(m,WIDTH,rank)){b->width=0;b->width_percent=0;b->intrinsic_width=intrinsic;}return 1;}}
        int none=!strcmp(value,"none")&&(k==MAX_HEIGHT||k==MAX_WIDTH);
        if(!none&&(!token_length(m,&p,&n,&pct,&automatic)||*p))return 0;

        if(!rank_set(m,k,rank))return 1;
        switch(k){
        case WIDTH:b->width=n;b->width_percent=pct;b->intrinsic_width=0;break;
        case HEIGHT:b->height=n;b->height_percent=pct;break;
        case MIN_WIDTH:b->min_width=n;b->min_width_percent=pct;break;
        case MAX_WIDTH:b->max_width=n;b->max_width_percent=pct;b->has_max_width=!none&&!automatic;break;
        case MIN_HEIGHT:b->min_height=n;b->min_height_percent=pct;break;
        case MAX_HEIGHT:b->max_height=n;b->max_height_percent=pct;b->has_max_height=!none&&!automatic;break;
        default:break;
        }return 1;
    }
    unsigned first=0,side=0,two=0;
    const char *suffix=NULL;
    if(!strncmp(name,"margin-",7)){first=MARGIN;suffix=name+7;}
    else if(!strncmp(name,"padding-",8)){first=PADDING;suffix=name+8;}
    else if(!strncmp(name,"inset-",6)){first=TOP;suffix=name+6;}
    if(!suffix)return 0;
    if(!strcmp(suffix,"block-start"))side=0;
    else if(!strcmp(suffix,"block-end"))side=2;
    else if(!strcmp(suffix,"inline-start"))side=3;
    else if(!strcmp(suffix,"inline-end"))side=1;
    else if(!strcmp(suffix,"block")){side=0;two=1;}
    else if(!strcmp(suffix,"inline")){side=3;two=1;}
    else return 0;
    int n2,p2,a2;
    if(!token_length(m,&p,&n,&pct,&automatic)||pct||(automatic&&first==PADDING))return 0;
    while(*p==' '||*p=='\t')p++;
    n2=n;p2=pct;a2=automatic;
    if(*p&&(!two||!token_length(m,&p,&n2,&p2,&a2)||*p||p2||(a2&&first==PADDING)))return 0;
    for(unsigned j=0;j<(two?2u:1u);j++){
        unsigned edge=j?(side==0?2:1):side;
        int val=j?n2:n,aut=j?a2:automatic;
        if(!rank_set(m,first+edge,rank))continue;
        if(first==TOP){b->offset[edge]=val;if(aut)b->offsets&=~(1u<<edge);else b->offsets|=1u<<edge;}
        else if(first==MARGIN){b->margin[edge]=val;if(aut)b->auto_margin|=1u<<edge;else b->auto_margin&=~(1u<<edge);}
        else b->padding[edge]=val;
    }
    return 1;
}
static void extra(match_t *m,const lxb_css_rule_declaration_t *d,uint64_t rank) {
    if(!d->u.custom) return;
    const lexbor_str_t *name=&d->u.custom->name,*value=&d->u.custom->value;
    if(!name->data || !value->data || value->length>1023) return;
    char s[1024]; memcpy(s,value->data,value->length);s[value->length]=0;
    char *p=s; while(*p==' '||*p=='\t')p++;
    int n=0,used=0;
    char key[64];if(name->length<sizeof(key)){for(size_t i=0;i<name->length;i++){unsigned char ch=name->data[i];key[i]=ch>='A'&&ch<='Z'?ch+32:ch;}key[name->length]=0;if(logical(m,key,p,rank))return;}
    if(m->generated && name->length==7 && !strncasecmp((const char *)name->data,"content",7)) {
        char value[256];
        if(generated_string(p,value) && rank_set(m,CONTENT,rank))strcpy(m->generated,value);
    } else if(name->length==21 && !strncasecmp((const char *)name->data,"grid-template-columns",21)) {
        if(sscanf(p,"repeat( %2d , 1fr ) %n",&n,&used)==1 && used && !p[used] && n>=1 && n<=12) {
            if(rank_set(m,COLUMNS,rank))m->style->box.columns=n;
            return;
        }
        n=0;
        while(!strncmp(p,"1fr",3)) {
            n++;p+=3;
            if(*p && *p!=' ' && *p!='\t')return;
            while(*p==' '||*p=='\t')p++;
        }
        if(!*p && n>=1 && n<=12 && rank_set(m,COLUMNS,rank))m->style->box.columns=n;
    } else if((name->length==10 && !strncasecmp((const char *)name->data,"background",10)) ||
              (name->length==16 && !strncasecmp((const char *)name->data,"background-image",16))) {
        int direction;uint32_t a,b;
        if(!strncasecmp(p,"url(",4)){
            const char *start=p+4;while(*start==' '||*start=='\t')start++;
            char quote=(*start=='"'||*start=='\'')?*start++:0;
            const char *end=start;
            while(*end&&(quote?*end!=quote:*end!=')')){if(*end=='\\')return;end++;}
            if(!*end)return;
            const char *tail=quote?end+1:end;
            while(*tail==' '||*tail=='\t')tail++;
            if(*tail++!=')')return;
            while(*tail==' '||*tail=='\t')tail++;
            if(*tail)return;
            while(end>start&&(end[-1]==' '||end[-1]=='\t'))end--;
            if(end==start||(size_t)(end-start)>=sizeof(m->style->bg_url))return;
            char raw[1024];memcpy(raw,start,end-start);raw[end-start]=0;
            char *url=web_url(m->source_url,raw);
            if(!url&&m->source_url)return;
            const char *chosen=url?url:raw;
            if(strlen(chosen)<sizeof(m->style->bg_url)&&rank_set(m,GRADIENT,rank)){
                strcpy(m->style->bg_url,chosen);m->style->box.gradient=0;
            }
            free(url);return;
        }
        if(gradient_value(p,&direction,&a,&b) && rank_set(m,GRADIENT,rank)) {
            m->style->bg_url[0]=0;m->style->box.gradient=direction;m->style->box.gradient_start=a;m->style->box.gradient_end=b;
        } else if(!strcasecmp(p,"none") && rank_set(m,GRADIENT,rank)){m->style->box.gradient=0;m->style->bg_url[0]=0;}
        else if(name->length==10) {
            const char *end=paint_color(p,&a);
            if(end && !*end && rank_set(m,BACKGROUND,rank))m->style->background=a;
        }
    } else if(name->length==10 && !strncasecmp((const char *)name->data,"box-shadow",10)) {
        int x=0,y=0,blur=0;uint32_t color;
        if(!strcasecmp(p,"none")){if(rank_set(m,SHADOW,rank))m->style->box.shadow=0;}
        else if(sscanf(p,"%4dpx %4dpx %3dpx %n",&x,&y,&blur,&used)==3 && used &&
                x>=-128&&x<=128&&y>=-128&&y<=128&&blur>=0&&blur<=64){
            const char *end=paint_color(p+used,&color);
            if(end && !*end && rank_set(m,SHADOW,rank)){
                m->style->box.shadow=1;m->style->box.shadow_x=x;m->style->box.shadow_y=y;
                m->style->box.shadow_blur=blur;m->style->box.shadow_color=color;
            }
        }
    } else if(name->length==13 && !strncasecmp((const char *)name->data,"border-radius",13)) {
        if(sscanf(p,"%3dpx %n",&n,&used)==1 && used && !p[used] && n>=0 && n<=128 && rank_set(m,RADIUS,rank))m->style->box.radius=n;
    } else if(name->length==3 && !strncasecmp((const char *)name->data,"gap",3)) {
        if(sscanf(p,"%3dpx %n",&n,&used)==1 && used && !p[used] && n>=0 && n<=128 &&
           rank_set(m,GAP,rank))m->style->box.gap=n;
    }
}
static void flex_basis(match_t *m,const lxb_css_value_length_percentage_t *v,uint64_t rank) {
    int n=0;web_box_style_t *b=&m->style->box;
    if(!v)return;
    if((px(m,v,&n)||(v->type==LXB_CSS_VALUE__NUMBER && v->u.length.num==0)) && rank_set(m,BASIS,rank)) {
        b->basis=n;b->basis_percent=0;b->basis_set=1;
    } else if(v->type==LXB_CSS_VALUE__PERCENTAGE && v->u.percentage.num>=0 && v->u.percentage.num<=100 && rank_set(m,BASIS,rank)) {
        b->basis=(int)v->u.percentage.num;b->basis_percent=1;b->basis_set=1;
    } else if(v->type==LXB_CSS_VALUE_AUTO && rank_set(m,BASIS,rank))b->basis_set=0;
}
static int box_property(match_t *m,const lxb_css_rule_declaration_t *d,uint64_t rank) {
    web_box_style_t *b=&m->style->box;
    int n=0;
    switch(d->type) {
    case LXB_CSS_PROPERTY_WIDTH:
        if(px(m,d->u.width,&n) && rank_set(m,WIDTH,rank)) { b->width=n;b->width_percent=0;b->intrinsic_width=0; }
        else if(d->u.width && d->u.width->type==LXB_CSS_VALUE__PERCENTAGE &&
                d->u.width->u.percentage.num>=0 && d->u.width->u.percentage.num<=100 &&
                rank_set(m,WIDTH,rank)) { b->width=(int)d->u.width->u.percentage.num;b->width_percent=1;b->intrinsic_width=0; }
        else if(d->u.width && d->u.width->type==LXB_CSS_VALUE_AUTO && rank_set(m,WIDTH,rank)) {b->width=0;b->width_percent=0;b->intrinsic_width=0;}
        else if(d->u.width&&(d->u.width->type==LXB_CSS_VALUE_MIN_CONTENT||d->u.width->type==LXB_CSS_VALUE_MAX_CONTENT)&&rank_set(m,WIDTH,rank)){b->width=0;b->width_percent=0;b->intrinsic_width=d->u.width->type==LXB_CSS_VALUE_MIN_CONTENT?1:2;}
        return 1;
    case LXB_CSS_PROPERTY_MAX_WIDTH: {
        /* Lexbor 3.0 has the property type but no named union member. */
        const lxb_css_property_max_width_t *max_width=d->u.user;
        if(px(m,max_width,&n) && rank_set(m,MAX_WIDTH,rank)) {
            b->max_width=n; b->max_width_percent=0; b->has_max_width=1;
        } else if(max_width && max_width->type==LXB_CSS_VALUE__PERCENTAGE &&
                  max_width->u.percentage.num>=0 && max_width->u.percentage.num<=100 && rank_set(m,MAX_WIDTH,rank)) {
            b->max_width=(int)max_width->u.percentage.num; b->max_width_percent=1; b->has_max_width=1;
        } else if(max_width && max_width->type==LXB_CSS_VALUE_NONE && rank_set(m,MAX_WIDTH,rank)) b->has_max_width=0;
        return 1;
    }
    case LXB_CSS_PROPERTY_MIN_WIDTH:{
        const lxb_css_property_min_width_t *v=d->u.user;
        if(px(m,v,&n)&&rank_set(m,MIN_WIDTH,rank)){b->min_width=n;b->min_width_percent=0;}
        else if(v&&v->type==LXB_CSS_VALUE__PERCENTAGE&&v->u.percentage.num>=0&&v->u.percentage.num<=100&&rank_set(m,MIN_WIDTH,rank)){b->min_width=(int)v->u.percentage.num;b->min_width_percent=1;}
        else if(v&&v->type==LXB_CSS_VALUE_AUTO&&rank_set(m,MIN_WIDTH,rank)){b->min_width=0;b->min_width_percent=0;}
        return 1;
    }
    case LXB_CSS_PROPERTY_MAX_HEIGHT:{
        const lxb_css_property_max_height_t *v=d->u.user;
        if(px(m,v,&n)&&rank_set(m,MAX_HEIGHT,rank)){b->max_height=n;b->max_height_percent=0;b->has_max_height=1;}
        else if(v&&v->type==LXB_CSS_VALUE__PERCENTAGE&&v->u.percentage.num>=0&&v->u.percentage.num<=1000&&rank_set(m,MAX_HEIGHT,rank)){b->max_height=(int)v->u.percentage.num;b->max_height_percent=1;b->has_max_height=1;}
        else if(v&&v->type==LXB_CSS_VALUE_NONE&&rank_set(m,MAX_HEIGHT,rank))b->has_max_height=0;
        return 1;
    }
    case LXB_CSS_PROPERTY_ORDER:{
        const lxb_css_property_order_t *v=d->u.user;
        if(v&&v->type==LXB_CSS_VALUE__INTEGER&&v->integer.num>=-4096&&v->integer.num<=4096&&rank_set(m,ORDER,rank))b->order=(int)v->integer.num;
        return 1;
    }
    case LXB_CSS_PROPERTY_ALIGN_SELF:{
        const lxb_css_property_align_self_t *v=d->u.user;
        if(!v)return 1;
        int a=v->type==LXB_CSS_ALIGN_SELF_AUTO?0:v->type==LXB_CSS_ALIGN_SELF_FLEX_START?WEB_CROSS_START+1:v->type==LXB_CSS_ALIGN_SELF_CENTER?WEB_CROSS_CENTER+1:v->type==LXB_CSS_ALIGN_SELF_FLEX_END?WEB_CROSS_END+1:v->type==LXB_CSS_ALIGN_SELF_STRETCH?WEB_CROSS_STRETCH+1:-1;
        if(a>=0&&rank_set(m,SELF_ALIGN,rank))b->self_align=a;return 1;
    }
    case LXB_CSS_PROPERTY_MIN_HEIGHT: {
        const lxb_css_property_min_height_t *v=d->u.user;
        if(px(m,v,&n)&&rank_set(m,MIN_HEIGHT,rank)){b->min_height=n;b->min_height_percent=0;}
        else if(v&&v->type==LXB_CSS_VALUE__PERCENTAGE&&v->u.percentage.num>=0&&v->u.percentage.num<=1000&&rank_set(m,MIN_HEIGHT,rank)){b->min_height=(int)v->u.percentage.num;b->min_height_percent=1;}
        else if(v&&v->type==LXB_CSS_VALUE_AUTO&&rank_set(m,MIN_HEIGHT,rank)){b->min_height=0;b->min_height_percent=0;}
        return 1;
    }
    case LXB_CSS_PROPERTY_HEIGHT:
        if(px(m,d->u.height,&n) && rank_set(m,HEIGHT,rank)){b->height=n;b->height_percent=0;}
        else if(d->u.height&&d->u.height->type==LXB_CSS_VALUE__PERCENTAGE&&d->u.height->u.percentage.num>=0&&d->u.height->u.percentage.num<=1000&&rank_set(m,HEIGHT,rank)){b->height=(int)d->u.height->u.percentage.num;b->height_percent=1;}
        else if(d->u.height && d->u.height->type==LXB_CSS_VALUE_AUTO && rank_set(m,HEIGHT,rank)){b->height=0;b->height_percent=0;}
        return 1;
    case LXB_CSS_PROPERTY_MARGIN:
        if(d->u.margin)edges(m,MARGIN,b->margin,&d->u.margin->top,&d->u.margin->right,&d->u.margin->bottom,&d->u.margin->left,rank);
        return 1;
    case LXB_CSS_PROPERTY_PADDING:
        if(d->u.padding)edges(m,PADDING,b->padding,&d->u.padding->top,&d->u.padding->right,&d->u.padding->bottom,&d->u.padding->left,rank);
        return 1;
    case LXB_CSS_PROPERTY_MARGIN_TOP: edge(m,MARGIN,b->margin,0,d->u.margin_top,rank);return 1;
    case LXB_CSS_PROPERTY_MARGIN_RIGHT: edge(m,MARGIN,b->margin,1,d->u.margin_right,rank);return 1;
    case LXB_CSS_PROPERTY_MARGIN_BOTTOM: edge(m,MARGIN,b->margin,2,d->u.margin_bottom,rank);return 1;
    case LXB_CSS_PROPERTY_MARGIN_LEFT: edge(m,MARGIN,b->margin,3,d->u.margin_left,rank);return 1;
    case LXB_CSS_PROPERTY_PADDING_TOP: edge(m,PADDING,b->padding,0,d->u.padding_top,rank);return 1;
    case LXB_CSS_PROPERTY_PADDING_RIGHT: edge(m,PADDING,b->padding,1,d->u.padding_right,rank);return 1;
    case LXB_CSS_PROPERTY_PADDING_BOTTOM: edge(m,PADDING,b->padding,2,d->u.padding_bottom,rank);return 1;
    case LXB_CSS_PROPERTY_PADDING_LEFT: edge(m,PADDING,b->padding,3,d->u.padding_left,rank);return 1;
    case LXB_CSS_PROPERTY_BORDER:case LXB_CSS_PROPERTY_BORDER_TOP:case LXB_CSS_PROPERTY_BORDER_RIGHT:
    case LXB_CSS_PROPERTY_BORDER_BOTTOM:case LXB_CSS_PROPERTY_BORDER_LEFT:{
        const lxb_css_property_border_t *v=d->u.user;if(!v)return 1;
        int width=0;
        if(v->style==LXB_CSS_VALUE_NONE||v->style==LXB_CSS_VALUE_HIDDEN)width=0;
        else if(v->style==LXB_CSS_VALUE_SOLID){
            if(v->width.type==LXB_CSS_VALUE__LENGTH&&v->width.length.unit==(lxb_css_unit_t)LXB_CSS_UNIT_PX&&v->width.length.num>=0&&v->width.length.num<=64)width=(int)v->width.length.num;
            else if(v->width.type==LXB_CSS_VALUE_THIN)width=1;
            else if(v->width.type==LXB_CSS_VALUE_MEDIUM||v->width.type==LXB_CSS_VALUE__UNDEF)width=3;
            else if(v->width.type==LXB_CSS_VALUE_THICK)width=5;
            else return 1;
        }else return 1;
        unsigned side=d->type==LXB_CSS_PROPERTY_BORDER_TOP?0:d->type==LXB_CSS_PROPERTY_BORDER_RIGHT?1:d->type==LXB_CSS_PROPERTY_BORDER_BOTTOM?2:3;
        unsigned mask=d->type==LXB_CSS_PROPERTY_BORDER?15u:1u<<side;
        uint32_t color=m->style->color;rgb(&v->color,&color);
        if(mask==15&&rank_set(m,BORDER,rank)){b->border=width;b->border_color=color;}
        for(unsigned i=0;i<4;i++)if(mask&(1u<<i)){
            if(rank_set(m,BORDER_T+i,rank)){b->border_sides[i]=width;b->border_mask|=1u<<i;}
            if(rank_set(m,BORDER_CT+i,rank)){b->border_colors[i]=color;b->border_color_mask|=1u<<i;}
        }
        return 1;
    }
    case LXB_CSS_PROPERTY_BORDER_TOP_COLOR:case LXB_CSS_PROPERTY_BORDER_RIGHT_COLOR:
    case LXB_CSS_PROPERTY_BORDER_BOTTOM_COLOR:case LXB_CSS_PROPERTY_BORDER_LEFT_COLOR:{
        unsigned side=d->type==LXB_CSS_PROPERTY_BORDER_TOP_COLOR?0:d->type==LXB_CSS_PROPERTY_BORDER_RIGHT_COLOR?1:d->type==LXB_CSS_PROPERTY_BORDER_BOTTOM_COLOR?2:3;
        uint32_t color;if(rgb(d->u.user,&color)&&rank_set(m,BORDER_CT+side,rank)){b->border_colors[side]=color;b->border_color_mask|=1u<<side;}return 1;
    }
    case LXB_CSS_PROPERTY_BOX_SIZING:
        if(d->u.box_sizing && rank_set(m,SIZING,rank))b->border_box=d->u.box_sizing->type==LXB_CSS_BOX_SIZING_BORDER_BOX;
        return 1;
    case LXB_CSS_PROPERTY_OPACITY:
        if(d->u.opacity && (d->u.opacity->type==LXB_CSS_VALUE__PERCENTAGE || d->u.opacity->type==LXB_CSS_VALUE__NUMBER) && rank_set(m,OPACITY,rank)) {
            double a=d->u.opacity->type==LXB_CSS_VALUE__PERCENTAGE?d->u.opacity->u.percentage.num/100.0:d->u.opacity->u.number.num;
            m->opacity=!(a>=0)?0:a>=1?255:(int)(a*255+0.5);
        } return 1;
    case LXB_CSS_PROPERTY_FLEX_BASIS: flex_basis(m,d->u.flex_basis,rank);return 1;
    case LXB_CSS_PROPERTY_FLEX: {
        const lxb_css_property_flex_t *f=d->u.flex;
        if(!f)return 1;
        if(f->type!=LXB_CSS_VALUE__UNDEF && f->type!=LXB_CSS_FLEX_NONE)return 1;
        if(rank_set(m,GROW,rank))b->grow=f->type==LXB_CSS_FLEX_NONE?0:f->grow.type==LXB_CSS_VALUE__NUMBER?(int)(f->grow.number.num>=0 && f->grow.number.num<=100?f->grow.number.num*100:0):100;
        if(rank_set(m,SHRINK,rank)){b->shrink_set=1;b->shrink=f->type==LXB_CSS_FLEX_NONE?0:f->shrink.type==LXB_CSS_VALUE__NUMBER?(int)(f->shrink.number.num>=0 && f->shrink.number.num<=100?f->shrink.number.num*100:0):100;}
        if(f->type==LXB_CSS_FLEX_NONE){if(rank_set(m,BASIS,rank))b->basis_set=0;}
        else if(f->basis.type==LXB_CSS_VALUE__UNDEF){if(rank_set(m,BASIS,rank)){b->basis=0;b->basis_percent=1;b->basis_set=1;}}
        else flex_basis(m,&f->basis,rank);
        return 1;
    }
    case LXB_CSS_PROPERTY_FLEX_GROW:
        if(d->u.flex_grow && d->u.flex_grow->type==LXB_CSS_VALUE__NUMBER && d->u.flex_grow->number.num>=0 && d->u.flex_grow->number.num<=100 && rank_set(m,GROW,rank))
            b->grow=(int)(d->u.flex_grow->number.num*100);
        return 1;
    case LXB_CSS_PROPERTY_FLEX_SHRINK:
        if(d->u.flex_shrink && d->u.flex_shrink->type==LXB_CSS_VALUE__NUMBER && d->u.flex_shrink->number.num>=0 && d->u.flex_shrink->number.num<=100 && rank_set(m,SHRINK,rank)) {
            b->shrink=(int)(d->u.flex_shrink->number.num*100); b->shrink_set=1;
        }
        return 1;
    case LXB_CSS_PROPERTY_JUSTIFY_CONTENT:
        if(d->u.justify_content && rank_set(m,JUSTIFY,rank)) {
            switch(d->u.justify_content->type) {
            case LXB_CSS_JUSTIFY_CONTENT_CENTER:b->justify=WEB_JUSTIFY_CENTER;break;
            case LXB_CSS_JUSTIFY_CONTENT_FLEX_END:b->justify=WEB_JUSTIFY_END;break;
            case LXB_CSS_JUSTIFY_CONTENT_SPACE_BETWEEN:b->justify=WEB_JUSTIFY_BETWEEN;break;
            case LXB_CSS_JUSTIFY_CONTENT_SPACE_AROUND:b->justify=WEB_JUSTIFY_AROUND;break;
            default:b->justify=WEB_JUSTIFY_START;break;
            }
        } return 1;
    case LXB_CSS_PROPERTY_ALIGN_ITEMS:
        if(d->u.align_items && rank_set(m,CROSS,rank)) {
            switch(d->u.align_items->type) {
            case LXB_CSS_ALIGN_ITEMS_CENTER:b->cross=WEB_CROSS_CENTER;break;
            case LXB_CSS_ALIGN_ITEMS_FLEX_END:b->cross=WEB_CROSS_END;break;
            case LXB_CSS_ALIGN_ITEMS_STRETCH:b->cross=WEB_CROSS_STRETCH;break;
            default:b->cross=WEB_CROSS_START;break;
            }
        } return 1;
    case LXB_CSS_PROPERTY_POSITION:
        if(d->u.position && rank_set(m,POSITION,rank)) {
            switch(d->u.position->type) {
            case LXB_CSS_POSITION_RELATIVE:b->position=WEB_POSITION_RELATIVE;break;
            case LXB_CSS_POSITION_ABSOLUTE:b->position=WEB_POSITION_ABSOLUTE;break;
            case LXB_CSS_POSITION_FIXED:b->position=WEB_POSITION_FIXED;break;
            case LXB_CSS_POSITION_STICKY:b->position=WEB_POSITION_STICKY;break;
            default:b->position=WEB_POSITION_STATIC;break;
            }
        } return 1;
    case LXB_CSS_PROPERTY_TOP: case LXB_CSS_PROPERTY_RIGHT: case LXB_CSS_PROPERTY_BOTTOM: case LXB_CSS_PROPERTY_LEFT: {
        unsigned side=d->type==LXB_CSS_PROPERTY_TOP?0:d->type==LXB_CSS_PROPERTY_RIGHT?1:d->type==LXB_CSS_PROPERTY_BOTTOM?2:3;
        const lxb_css_value_length_percentage_t *val=side==0?d->u.top:side==1?d->u.right:side==2?d->u.bottom:d->u.left;
        if(px(m,val,&n) && rank_set(m,TOP+side,rank)){b->offset[side]=n;b->offsets|=1u<<side;}
        else if(val && val->type==LXB_CSS_VALUE_AUTO && rank_set(m,TOP+side,rank))b->offsets&=~(1u<<side);
        return 1;
    }
    case LXB_CSS_PROPERTY_OVERFLOW_X:case LXB_CSS_PROPERTY_OVERFLOW_Y:{
        const lxb_css_property_overflow_x_t *v=d->u.user;if(!v)return 1;
        int a=v->type==LXB_CSS_VALUE_HIDDEN||v->type==LXB_CSS_VALUE_CLIP?1:v->type==LXB_CSS_VALUE_VISIBLE?0:v->type==LXB_CSS_VALUE_AUTO?2:v->type==LXB_CSS_VALUE_SCROLL?3:-1;
        if(a<0)return 1;
        if(d->type==LXB_CSS_PROPERTY_OVERFLOW_X){if(rank_set(m,OVERFLOW_X,rank))b->overflow_x=a;}
        else if(rank_set(m,OVERFLOW_Y,rank))b->overflow_y=a;
        return 1;
    }
    case LXB_CSS_PROPERTY_Z_INDEX:{
        const lxb_css_property_z_index_t *v=d->u.user;if(!v)return 1;
        if(v->type==LXB_CSS_VALUE_AUTO){if(rank_set(m,Z_INDEX,rank))b->z_set=0;}
        else if(v->type==LXB_CSS_VALUE__INTEGER&&v->integer.num>=-1000000&&v->integer.num<=1000000&&rank_set(m,Z_INDEX,rank)){b->z_set=1;b->z_index=(int)v->integer.num;}
        return 1;
    }
    case LXB_CSS_PROPERTY_TEXT_OVERFLOW:{
        const lxb_css_property_text_overflow_t *v=d->u.user;
        if(v&&(v->type==LXB_CSS_VALUE_ELLIPSIS||v->type==LXB_CSS_VALUE_CLIP)&&rank_set(m,TEXT_OVERFLOW,rank))b->text_ellipsis=v->type==LXB_CSS_VALUE_ELLIPSIS;
        return 1;
    }
    case LXB_CSS_PROPERTY_FLEX_WRAP:{
        const lxb_css_property_flex_wrap_t *v=d->u.user;
        if(v&&rank_set(m,WRAP,rank))b->wrap=v->type==LXB_CSS_FLEX_WRAP_WRAP?1:v->type==LXB_CSS_FLEX_WRAP_WRAP_REVERSE?2:0;
        return 1;
    }
    case LXB_CSS_PROPERTY_FLEX_DIRECTION:
        if(d->u.flex_direction && rank_set(m,DIRECTION,rank)){
            unsigned type=d->u.flex_direction->type;
            b->mode=type==LXB_CSS_FLEX_DIRECTION_COLUMN||type==LXB_CSS_FLEX_DIRECTION_COLUMN_REVERSE?WEB_BOX_FLEX_COLUMN:WEB_BOX_FLEX_ROW;
            b->reverse=type==LXB_CSS_FLEX_DIRECTION_COLUMN_REVERSE||type==LXB_CSS_FLEX_DIRECTION_ROW_REVERSE;
        }
        return 1;
    case LXB_CSS_PROPERTY__CUSTOM: extra(m,d,rank);return 1;
    default:return 0;
    }
}
/* Source order is preserved by traversal. Equal rank is last declaration wins.
 * Inline style beats any selector of the same importance. */
static void apply(match_t *,const lxb_css_rule_declaration_list_t *,uint32_t,int);
static int custom_variable(match_t *m,const lxb_css_rule_declaration_t *d,uint64_t rank){
    if(d->type!=LXB_CSS_PROPERTY__CUSTOM||!d->u.custom)return 0;
    const lexbor_str_t *name=&d->u.custom->name,*value=&d->u.custom->value;
    if(name->length<3||memcmp(name->data,"--",2))return 0;
    if(!m->collect_vars||!m->cascade||name->length>=64||value->length>=512)return 1;
    web_css_var_t *v=m->style->scope;
    while(v&&v!=m->inherited_scope){
        if(strlen(v->name)==name->length&&!memcmp(v->name,name->data,name->length))break;
        v=v->next;
    }
    if(v==m->inherited_scope){
        if(m->cascade->var_count>=16384)return 1;
        v=calloc(1,sizeof(*v));if(!v)return 1;
        v->next=m->style->scope;m->style->scope=v;
        v->allocated=m->cascade->allocated_vars;m->cascade->allocated_vars=v;m->cascade->var_count++;
        memcpy(v->name,name->data,name->length);
    }
    if(v&&rank>=v->rank){v->rank=rank;memcpy(v->value,value->data,value->length);v->value[value->length]=0;}
    return 1;
}
static int reparse(match_t *m,const char *decl,uint32_t spec,int inl){
    lxb_css_parser_t *p=lxb_css_parser_create();lxb_css_memory_t *mem=lxb_css_memory_create();
    int ok=0;
    if(p&&mem&&lxb_css_memory_init(mem,128)==LXB_STATUS_OK&&lxb_css_parser_init(p,NULL)==LXB_STATUS_OK){
        p->memory=mem;const lxb_css_rule_declaration_list_t *list=lxb_css_declaration_list_parse(p,(const lxb_char_t *)decl,strlen(decl));
        if(list){int old=m->resolving;m->resolving=1;apply(m,list,spec,inl);m->resolving=old;ok=1;}
    }
    if(p)lxb_css_parser_destroy(p,true);if(mem)lxb_css_memory_destroy(mem,true);return ok;
}
static int css_tokens(const char *s,char token[16][256]){
    int count=0;
    while(*s){
        while(*s==' '||*s=='\t'||*s=='\r'||*s=='\n')s++;
        if(!*s)break;if(count==16)return 0;
        size_t n=0;int depth=0;char quote=0;
        do{
            char ch=*s++;if(n>=255)return 0;token[count][n++]=ch;
            if(quote){if(ch=='\\'&&*s){if(n==255)return 0;token[count][n++]=*s++;}else if(ch==quote)quote=0;}
            else if(ch=='"'||ch=='\'')quote=ch;
            else if(ch=='(')depth++;else if(ch==')'){if(--depth<0)return 0;}
            else if(ch==','&&!depth&&n==1)break;
        }while(*s&&(quote||depth||(*s!=' '&&*s!='\t'&&*s!='\n'&&*s!='\r')));
        if(depth||quote)return 0;token[count++][n]=0;
    }
    return count;
}
static int add_decl(char *out,size_t cap,const char *key,const char *value,int important){
    size_t used=strlen(out);int n=snprintf(out+used,cap-used,"%s:%s%s;",key,value,important?" !important":"");
    return n>0&&(size_t)n<cap-used;
}
static int shorthand(match_t *m,const char *name,const char *value,uint32_t spec,int inl,int important){
    if(strcmp(name,"font")&&strcmp(name,"background")&&strcmp(name,"border-width")&&strcmp(name,"border-color")&&strcmp(name,"border-style")&&strcmp(name,"inset"))return 0;
    char tok[16][256];int n=css_tokens(value,tok);if(!n)return 0;
    char decl[4096]={0};
    if(!strcmp(name,"font")){
        const char *weight="normal",*italic="normal",*size=NULL,*line="normal";char family[1024]={0};int i=0;
        for(;i<n;i++){
            char *slash=strchr(tok[i],'/');if(slash)*slash=0;
            int px,pct;
            if(simple_length(m,tok[i],&px,&pct)&&px>0){size=tok[i];if(slash){line=slash+1;if(!*line&&i+1<n)line=tok[++i];}break;}
            if(slash)return 0;
            if(!strcmp(tok[i],"italic")||!strcmp(tok[i],"oblique"))italic=tok[i];
            else if(!strcmp(tok[i],"bold")||!strcmp(tok[i],"normal")||(strlen(tok[i])==3&&tok[i][0]>='1'&&tok[i][0]<='9'&&tok[i][1]=='0'&&tok[i][2]=='0'))weight=tok[i];
            else return 0;
        }
        if(!size||++i>=n)return 0;
        if(!strcmp(tok[i],"/")&&i+2<n){line=tok[i+1];i+=2;}
        for(;i<n;i++){size_t k=strlen(family);int len=snprintf(family+k,sizeof(family)-k,"%s%s",k?" ":"",tok[i]);if(len<0||(size_t)len>=sizeof(family)-k)return 0;}
        if(!add_decl(decl,sizeof(decl),"font-weight",weight,important)||!add_decl(decl,sizeof(decl),"font-style",italic,important)||!add_decl(decl,sizeof(decl),"font-size",size,important)||!add_decl(decl,sizeof(decl),"line-height",line,important)||!add_decl(decl,sizeof(decl),"font-family",family,important))return 0;
    }else if(!strcmp(name,"background")){
        const char *image="none",*color="transparent",*repeat="repeat";char position[128]="0% 0%",size[128]="auto";int pos=0,sizing=0,sizes=0;
        for(int i=0;i<n;i++){
            char *s=tok[i];
            if(!strcmp(s,"/")){sizing=1;continue;}
            if(!strncmp(s,"url(",4)||!strncmp(s,"linear-gradient(",16)||!strcmp(s,"none"))image=s;
            else if(!strcmp(s,"repeat")||!strcmp(s,"no-repeat")||!strcmp(s,"repeat-x")||!strcmp(s,"repeat-y"))repeat=s;
            else if(!strcmp(s,"scroll"))continue;
            else{
                int px,pct;
                if(!strcmp(s,"cover")||!strcmp(s,"contain")||!strcmp(s,"auto")||simple_length(m,s,&px,&pct)||!strcmp(s,"left")||!strcmp(s,"right")||!strcmp(s,"top")||!strcmp(s,"bottom")||!strcmp(s,"center")){
                    char *dest=sizing?size:position;int *count=sizing?&sizes:&pos;if(*count>=2)return 0;
                    if(!*count)dest[0]=0;size_t at=strlen(dest);int len=snprintf(dest+at,128-at,"%s%s",at?" ":"",s);if(len<0||(size_t)len>=128-at)return 0;(*count)++;
                }else if(!strcmp(color,"transparent")&&strchr(s,',')==NULL)color=s;
                else if(!strncmp(s,"rgb(",4)||!strncmp(s,"rgba(",5))color=s;
                else return 0;
            }
        }
        if(!add_decl(decl,sizeof(decl),"background-color",color,important)||!add_decl(decl,sizeof(decl),"background-image",image,important)||!add_decl(decl,sizeof(decl),"background-repeat",repeat,important)||!add_decl(decl,sizeof(decl),"background-position",position,important)||!add_decl(decl,sizeof(decl),"background-size",size,important))return 0;
    }else{
        if(n>4)return 0;
        int ix[4]={0,n>1?1:0,n>2?2:0,n>3?3:n>1?1:0};
        const char *sides[4]={"top","right","bottom","left"};
        uint64_t rank=1+((uint64_t)important<<33)+((uint64_t)inl<<32)+(spec&0x07ffffffu);
        if(!strcmp(name,"border-width")){
            int vals[4];for(int i=0;i<4;i++){const char *s=tok[ix[i]];int pct;
                if(!strcmp(s,"thin"))vals[i]=1;else if(!strcmp(s,"medium"))vals[i]=3;else if(!strcmp(s,"thick"))vals[i]=5;else if(!simple_length(m,s,&vals[i],&pct)||pct||vals[i]>64)return 0;
            }
            for(unsigned i=0;i<4;i++)if(rank_set(m,BORDER_T+i,rank)){m->style->box.border_sides[i]=vals[i];m->style->box.border_mask|=1u<<i;}return 1;
        }
        if(!strcmp(name,"border-style")){
            for(int i=0;i<4;i++)if(strcmp(tok[ix[i]],"solid")&&strcmp(tok[ix[i]],"none")&&strcmp(tok[ix[i]],"hidden"))return 0;
            for(unsigned i=0;i<4;i++)if(rank_set(m,BORDER_T+i,rank)){int solid=!strcmp(tok[ix[i]],"solid");if(!solid)m->style->box.border_sides[i]=0;else if(!(m->style->box.border_mask&(1u<<i)))m->style->box.border_sides[i]=3;m->style->box.border_mask|=1u<<i;}return 1;
        }
        for(int i=0;i<4;i++){char key[32];if(!strcmp(name,"inset"))strcpy(key,sides[i]);else snprintf(key,sizeof(key),"border-%s-color",sides[i]);if(!add_decl(decl,sizeof(decl),key,tok[ix[i]],important))return 0;}
    }
    return reparse(m,decl,spec,inl);
}
static int deferred(match_t *m,const lxb_css_rule_declaration_t *d,uint32_t spec,int inl){
    const char *name=NULL,*value=NULL;size_t nl=0,vl=0;
    if(m->resolving)return 0;
    if(d->type==LXB_CSS_PROPERTY__UNDEF&&d->u.user){
        const lxb_css_property__undef_t *u=d->u.user;const lxb_css_entry_data_t *entry=lxb_css_property_by_id(u->type);
        if(!entry)return 0;name=(const char *)entry->name;nl=entry->length;value=(const char *)u->value.data;vl=u->value.length;
    }else if(d->type==LXB_CSS_PROPERTY__CUSTOM&&d->u.custom){
        name=(const char *)d->u.custom->name.data;nl=d->u.custom->name.length;value=(const char *)d->u.custom->value.data;vl=d->u.custom->value.length;
    }else return 0;
    if(!name||!value||nl>63||vl>2048)return 0;
    int found=0;for(size_t i=0;i+4<=vl;i++)if(!memcmp(value+i,"var(",4)){found=1;break;}
    if(!found){
        char key[64],raw[2049];memcpy(key,name,nl);key[nl]=0;memcpy(raw,value,vl);raw[vl]=0;char *v=raw;while(*v==' '||*v=='\t')v++;
        if(shorthand(m,key,v,spec,inl,d->important))return 1;
        if(d->type==LXB_CSS_PROPERTY__UNDEF){char key[64],raw[2049];memcpy(key,name,nl);key[nl]=0;memcpy(raw,value,vl);raw[vl]=0;
            char *v=raw;while(*v==' '||*v=='\t')v++;size_t n=strlen(v);while(n&&(v[n-1]==' '||v[n-1]=='\t'))v[--n]=0;
            uint64_t rank=1+((uint64_t)d->important<<33)+((uint64_t)inl<<32)+(spec&0x07ffffffu);return logical(m,key,v,rank);}
        return 0;
    }
    char *resolved=web_css_resolve(m->style->scope,value,vl,m->viewport);if(!resolved)return 1;
    char key[64];memcpy(key,name,nl);key[nl]=0;
    if(shorthand(m,key,resolved,spec,inl,d->important)){free(resolved);return 1;}
    char decl[2200];int n=snprintf(decl,sizeof(decl),"%.*s:%s%s",(int)nl,name,resolved,d->important?" !important":"");free(resolved);
    if(n<=0||(size_t)n>=sizeof(decl))return 1;
    lxb_css_parser_t *p=lxb_css_parser_create();lxb_css_memory_t *mem=lxb_css_memory_create();
    if(p&&mem&&lxb_css_memory_init(mem,128)==LXB_STATUS_OK&&lxb_css_parser_init(p,NULL)==LXB_STATUS_OK){
        p->memory=mem;const lxb_css_rule_declaration_list_t *list=lxb_css_declaration_list_parse(p,(const lxb_char_t *)decl,(size_t)n);
        if(list&&list->first&&!list->first->next){m->resolving=1;apply(m,list,spec,inl);m->resolving=0;}
    }
    if(p)lxb_css_parser_destroy(p,true);if(mem)lxb_css_memory_destroy(mem,true);return 1;
}
static void apply(match_t *m,const lxb_css_rule_declaration_list_t *list,uint32_t spec,int inl) {
    if(!list) return;
    for(const lxb_css_rule_t *r=list->first;r;r=r->next) {
        if(r->type!=LXB_CSS_RULE_DECLARATION) continue;
        const lxb_css_rule_declaration_t *d=(const lxb_css_rule_declaration_t *)r;
        uint64_t rank=1+((uint64_t)d->important<<33)+((uint64_t)inl<<32)+(spec&0x07ffffffu);
        if(custom_variable(m,d,rank)||m->collect_vars)continue;
        if(deferred(m,d,spec,inl)||box_property(m,d,rank)) continue;
        unsigned k;
        uint32_t v=0;unsigned alpha=255;
        switch(d->type) {
        case LXB_CSS_PROPERTY_LETTER_SPACING:case LXB_CSS_PROPERTY_WORD_SPACING:{
            const lxb_css_value_length_type_t *s=d->u.user;if(!s)continue;
            k=d->type==LXB_CSS_PROPERTY_LETTER_SPACING?LETTER_SPACING:WORD_SPACING;
            int n=0;if(s->type==LXB_CSS_VALUE_NORMAL)n=0;
            else if(s->type==LXB_CSS_VALUE__LENGTH){double num=s->length.num;unsigned unit=s->length.unit;
                if(unit==LXB_CSS_UNIT_EM)num*=m->inherited_font_px?m->inherited_font_px:16;
                else if(unit==LXB_CSS_UNIT_REM)num*=m->root_font_px?m->root_font_px:16;
                else if(unit!=LXB_CSS_UNIT_PX)continue;
                if(!(num>=-32&&num<=64))continue;n=(int)num;
            }else continue;
            if(rank_set(m,k,rank)){if(k==LETTER_SPACING)m->style->letter_spacing=n;else m->style->word_spacing=n;}continue;
        }
        case LXB_CSS_PROPERTY_VERTICAL_ALIGN:{
            const lxb_css_property_vertical_align_t *s=d->u.user;if(!s)continue;
            int v=s->type==LXB_CSS_VALUE_TOP?1:s->type==LXB_CSS_VALUE_MIDDLE?2:s->type==LXB_CSS_VALUE_BOTTOM?3:s->type==LXB_CSS_VALUE_BASELINE?0:-1;
            if(v>=0&&rank_set(m,VERTICAL_ALIGN,rank))m->style->vertical_align=v;continue;
        }
        case LXB_CSS_PROPERTY_TEXT_INDENT:{
            const lxb_css_property_text_indent_t *s=d->u.user;int n=0;
            if(!s||!px(m,&s->length,&n))continue;
            k=TEXT_INDENT;v=n;break;
        }
        case LXB_CSS_PROPERTY_TEXT_DECORATION_COLOR:
            k=DECOR_COLOR;if(!rgb(d->u.user,&v))continue;break;
        case LXB_CSS_PROPERTY_VISIBILITY:{
            const lxb_css_property_visibility_t *s=d->u.user;
            if(!s||(s->type!=LXB_CSS_VISIBILITY_VISIBLE&&s->type!=LXB_CSS_VISIBILITY_HIDDEN))continue;
            k=VISIBILITY;v=s->type==LXB_CSS_VISIBILITY_HIDDEN;break;
        }
        case LXB_CSS_PROPERTY_TEXT_TRANSFORM:{
            const lxb_css_property_text_transform_t *s=d->u.user;if(!s)continue;k=TEXT_TRANSFORM;
            if(s->type_case==LXB_CSS_TEXT_TRANSFORM_NONE)v=0;
            else if(s->type_case==LXB_CSS_TEXT_TRANSFORM_UPPERCASE)v=1;
            else if(s->type_case==LXB_CSS_TEXT_TRANSFORM_LOWERCASE)v=2;
            else if(s->type_case==LXB_CSS_TEXT_TRANSFORM_CAPITALIZE)v=3;
            else continue;break;
        }
        case LXB_CSS_PROPERTY_LINE_HEIGHT:{
            const lxb_css_property_line_height_t *s=d->u.user;
            if(!s)continue;k=LINE_HEIGHT;
            double n=0;
            if(s->type==LXB_CSS_VALUE_NORMAL)n=0;
            else if(s->type==LXB_CSS_VALUE__NUMBER)n=s->u.number.num*16*m->inherited_scale;
            else if(s->type==LXB_CSS_VALUE__PERCENTAGE)n=s->u.percentage.num*16*m->inherited_scale/100;
            else if(s->type==LXB_CSS_VALUE__LENGTH){
                n=s->u.length.num;
                if(s->u.length.unit==(lxb_css_unit_t)LXB_CSS_UNIT_EM)n*=16*m->inherited_scale;
                else if(s->u.length.unit==(lxb_css_unit_t)LXB_CSS_UNIT_REM)n*=16;
                else if(s->u.length.unit!=(lxb_css_unit_t)LXB_CSS_UNIT_PX)continue;
            }else continue;
            if(!(n>=0&&n<=512))continue;v=(uint32_t)n;break;
        }
        case LXB_CSS_PROPERTY_WHITE_SPACE:{
            const lxb_css_property_white_space_t *s=d->u.user;
            if(!s)continue;k=WHITE_SPACE;
            if(s->type==LXB_CSS_WHITE_SPACE_NORMAL)v=WEB_SPACE_NORMAL;
            else if(s->type==LXB_CSS_WHITE_SPACE_PRE_WRAP)v=WEB_SPACE_PRESERVE;
            else if(s->type==LXB_CSS_WHITE_SPACE_PRE_LINE)v=WEB_SPACE_PRE_LINE;
            else if(s->type==LXB_CSS_WHITE_SPACE_PRE)v=WEB_SPACE_PRE;
            else if(s->type==LXB_CSS_WHITE_SPACE_NOWRAP)v=WEB_SPACE_NOWRAP;
            else continue;
            break;
        }
        case LXB_CSS_PROPERTY_TEXT_DECORATION:
        case LXB_CSS_PROPERTY_TEXT_DECORATION_LINE:{
            const lxb_css_property_text_decoration_line_t *s=d->type==LXB_CSS_PROPERTY_TEXT_DECORATION?
                (d->u.user?&((const lxb_css_property_text_decoration_t *)d->u.user)->line:NULL):d->u.user;
            if(!s)continue;k=DECORATION;
            if(s->type==LXB_CSS_TEXT_DECORATION_LINE_NONE)v=0;
            else{
                if(s->underline==LXB_CSS_TEXT_DECORATION_LINE_UNDERLINE||s->type==LXB_CSS_TEXT_DECORATION_LINE_UNDERLINE)v|=WEB_DECOR_UNDERLINE;
                if(s->overline==LXB_CSS_TEXT_DECORATION_LINE_OVERLINE||s->type==LXB_CSS_TEXT_DECORATION_LINE_OVERLINE)v|=WEB_DECOR_OVERLINE;
                if(s->line_through==LXB_CSS_TEXT_DECORATION_LINE_LINE_THROUGH||s->type==LXB_CSS_TEXT_DECORATION_LINE_LINE_THROUGH)v|=WEB_DECOR_STRIKE;
                if(!v)continue;
            }
            break;
        }
        case LXB_CSS_PROPERTY_COLOR:
            k=COLOR; if(!rgba(d->u.color,&v,&alpha)) continue;
            if(v==WEB_TRANSPARENT){v=0;alpha=0;}
            break;
        case LXB_CSS_PROPERTY_BACKGROUND_COLOR:
            k=BACKGROUND; if(!rgba(d->u.background_color,&v,&alpha)) continue;
            if(v==WEB_TRANSPARENT||!alpha){v=WEB_TRANSPARENT;alpha=0;}
            break;
        case LXB_CSS_PROPERTY_DISPLAY:
            k=DISPLAY;
            if(!d->u.display) continue;
            switch(d->u.display->a) {
            case LXB_CSS_DISPLAY_NONE: v=WEB_DISPLAY_NONE; break;
            case LXB_CSS_DISPLAY_BLOCK: v=WEB_DISPLAY_BLOCK; break;
            case LXB_CSS_DISPLAY_INLINE: v=WEB_DISPLAY_INLINE; break;
            case LXB_CSS_DISPLAY_FLEX: v=WEB_DISPLAY_FLEX; break;
            case LXB_CSS_DISPLAY_GRID: v=WEB_DISPLAY_GRID; break;
            case LXB_CSS_DISPLAY_CONTENTS:v=WEB_DISPLAY_CONTENTS;break;
            case LXB_CSS_DISPLAY_INLINE_BLOCK:v=WEB_DISPLAY_INLINE_BLOCK;break;
            case LXB_CSS_DISPLAY_INLINE_FLEX:v=WEB_DISPLAY_INLINE_FLEX;break;
            case LXB_CSS_DISPLAY_INLINE_GRID:v=WEB_DISPLAY_INLINE_GRID;break;
            case LXB_CSS_VALUE_INHERIT:v=m->style->parent_display;break;
            case LXB_CSS_DISPLAY_FLOW_ROOT:v=WEB_DISPLAY_BLOCK;break;
            default: continue;
            }
            break;
        case LXB_CSS_PROPERTY_TEXT_ALIGN:
            k=ALIGN;
            if(!d->u.text_align) continue;
            switch(d->u.text_align->type) {
            case LXB_CSS_TEXT_ALIGN_LEFT: case LXB_CSS_TEXT_ALIGN_START: v=WEB_ALIGN_LEFT; break;
            case LXB_CSS_TEXT_ALIGN_CENTER: v=WEB_ALIGN_CENTER; break;
            case LXB_CSS_TEXT_ALIGN_RIGHT: case LXB_CSS_TEXT_ALIGN_END: v=WEB_ALIGN_RIGHT; break;
            default: continue;
            }
            break;
        case LXB_CSS_PROPERTY_FONT_FAMILY:{
            const lxb_css_property_font_family_t *s=d->u.user;
            if(!s||!s->first)continue;
            const lxb_css_property_family_name_t *f=s->first;
            char name[64]={0};
            if(f->generic){
                const char *g=f->u.type==LXB_CSS_VALUE_MONOSPACE?"monospace":f->u.type==LXB_CSS_VALUE_SERIF?"serif":f->u.type==LXB_CSS_VALUE_SANS_SERIF?"sans-serif":NULL;
                if(!g)continue;strcpy(name,g);
            }else{
                if(!f->u.str.length||f->u.str.length>=sizeof(name))continue;
                memcpy(name,f->u.str.data,f->u.str.length);
            }
            if(rank_set(m,FONT_FAMILY,rank))strcpy(m->style->font_family,name);
            continue;
        }
        case LXB_CSS_PROPERTY_FONT_WEIGHT:{
            const lxb_css_property_font_weight_t *s=d->u.user;if(!s)continue;k=FONT_WEIGHT;
            if(s->type==LXB_CSS_VALUE_NORMAL)v=400;
            else if(s->type==LXB_CSS_VALUE_BOLD)v=700;
            else if(s->type==LXB_CSS_VALUE__NUMBER&&s->number.num>=1&&s->number.num<=1000)v=(unsigned)s->number.num;
            else continue;break;
        }
        case LXB_CSS_PROPERTY_FONT_STYLE:{
            const lxb_css_property_font_style_t *s=d->u.user;if(!s)continue;k=FONT_STYLE;
            if(s->type==LXB_CSS_VALUE_NORMAL)v=0;
            else if(s->type==LXB_CSS_VALUE_ITALIC||s->type==LXB_CSS_VALUE_OBLIQUE)v=1;
            else continue;break;
        }
        case LXB_CSS_PROPERTY_FONT_SIZE: {
            k=SCALE;
            const lxb_css_property_font_size_t *s=d->u.font_size;
            if(!s || (s->type!=LXB_CSS_VALUE__LENGTH && s->type!=LXB_CSS_VALUE__PERCENTAGE)) continue;
            double px=0;
            if(s->length.type==LXB_CSS_VALUE__PERCENTAGE) px=(m->inherited_font_px?m->inherited_font_px:16)*s->length.u.percentage.num/100.0;
            else if(s->length.type==LXB_CSS_VALUE__LENGTH) {
                px=s->length.u.length.num;
                switch((unsigned)s->length.u.length.unit) {
                case LXB_CSS_UNIT_PX: break;
                case LXB_CSS_UNIT_EM: px*=m->inherited_font_px?m->inherited_font_px:16; break;
                case LXB_CSS_UNIT_REM: px*=m->root_font_px?m->root_font_px:16;break;
                case LXB_CSS_UNIT_VW:px*=m->viewport/100.0;break;
                case LXB_CSS_UNIT_VH:px*=(m->viewport_height?m->viewport_height:768)/100.0;break;
                case LXB_CSS_UNIT_PT: px*=96.0/72.0; break;
                default: continue;
                }
            } else continue;
            if(!(px>=1 && px<=96)) continue;
            v=(uint32_t)(px+0.5);
            break;
        }
        default: continue;
        }
        if(rank<m->rank[k]) continue;
        m->rank[k]=rank;
        if(k==COLOR){m->style->color=v;m->style->color_alpha_set=1;m->style->color_alpha=(unsigned char)alpha;}
        else if(k==BACKGROUND){m->style->background=v;m->style->background_alpha_set=1;m->style->background_alpha=(unsigned char)alpha;}
        else if(k==SCALE){m->style->font_px=(int)v;m->style->scale=v<18?1:v<30?2:3;}
        else if(k==FONT_WEIGHT)m->style->font_weight=(int)v;
        else if(k==FONT_STYLE)m->style->font_italic=(int)v;
        else if(k==ALIGN) m->style->align=(int)v;
        else if(k==WHITE_SPACE)m->style->whitespace=(int)v;
        else if(k==DECORATION)m->style->decoration=(int)v;
        else if(k==VISIBILITY)m->style->hidden=(int)v;
        else if(k==TEXT_TRANSFORM)m->style->transform=(int)v;
        else if(k==LINE_HEIGHT)m->style->line_height=(int)v;
        else if(k==TEXT_INDENT)m->style->text_indent=(int)v;
        else if(k==DECOR_COLOR){m->style->decoration_color=v;m->style->decoration_color_set=1;}
        else m->style->display=(int)v;
    }
}
/* Use the actual declaration parser and cascade evaluator, not just the
 * list of properties understood by Lexbor. A declaration must take effect. */
extern char *web_css_math_value(const char *,int);
int web_css_supports(const char *name,const char *value) {
    if(!name || !value || !*name || !*value || strlen(name)>63 || strlen(value)>512 ||
       strpbrk(value,";{}!") || strpbrk(name,":;{}!"))return 0;
    for(const char *n=name;*n;n++)
        if(!((*n>='a'&&*n<='z')||(*n>='A'&&*n<='Z')||*n=='-'))return 0;
    char text[580];char *math=web_css_math_value(value,1024);
    if(!math)return 0;
    int len=snprintf(text,sizeof(text),"%s:%s",name,math);free(math);
    if(len<0 || (size_t)len>=sizeof(text))return 0;
    lxb_css_parser_t *p=lxb_css_parser_create();
    lxb_css_memory_t *memory=lxb_css_memory_create();
    int ok=0;
    if(!p || !memory || lxb_css_memory_init(memory,128)!=LXB_STATUS_OK ||
       lxb_css_parser_init(p,NULL)!=LXB_STATUS_OK)goto done;
    p->memory=memory;
    const lxb_css_rule_declaration_list_t *list=lxb_css_declaration_list_parse(p,(const lxb_char_t *)text,(size_t)len);
    if(list && list->first && !list->first->next && list->first->type==LXB_CSS_RULE_DECLARATION) {
        web_style_t style={.color=0x20242b,.background=WEB_TRANSPARENT,.scale=1};
        match_t m={.style=&style,.viewport=1024,.inherited_scale=1,.inherited_background=WEB_TRANSPARENT,.opacity=255};
        apply(&m,list,0,1);
        for(unsigned i=0;i<PROPERTIES;i++)if(m.rank[i]){ok=1;break;}
    }
done:
    if(p)lxb_css_parser_destroy(p,true);
    if(memory)lxb_css_memory_destroy(memory,true);
    return ok;
}
static lxb_status_t matched(lxb_dom_node_t *node,lxb_css_selector_specificity_t spec,void *ctx) {
    (void)node;
    match_t *m=ctx;
    apply(m,m->declarations,spec,0);
    return LXB_STATUS_OK;
}
/* Deliberately restrict expensive selector constructs and nesting. */
static int dynamic_pseudo(unsigned p) {
    return p==LXB_CSS_SELECTOR_PSEUDO_CLASS_HOVER||p==LXB_CSS_SELECTOR_PSEUDO_CLASS_ACTIVE||
           p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FOCUS||p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FOCUS_WITHIN||
           p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FOCUS_VISIBLE;
}
static int dynamic_list(const lxb_css_selector_list_t *list) {
    for(;list;list=list->next)for(const lxb_css_selector_t *s=list->first;s;s=s->next){
        if(s->type==LXB_CSS_SELECTOR_TYPE_PSEUDO_CLASS&&dynamic_pseudo(s->u.pseudo.type))return 1;
        if(s->type==LXB_CSS_SELECTOR_TYPE_PSEUDO_CLASS_FUNCTION){
            unsigned p=s->u.pseudo.type;
            if((p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_IS||p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_NOT||p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_WHERE)&&dynamic_list(s->u.pseudo.data))return 1;
        }
    }
    return 0;
}
static int safe_pseudo(unsigned p) {
    if(dynamic_pseudo(p))return 1;
    switch(p) {
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_ROOT:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_EMPTY:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_FIRST_CHILD:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_LAST_CHILD:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_ONLY_CHILD:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_FIRST_OF_TYPE:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_LAST_OF_TYPE:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_ONLY_OF_TYPE:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_LINK:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_ANY_LINK:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_CHECKED:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_DISABLED:
    case LXB_CSS_SELECTOR_PSEUDO_CLASS_ENABLED: return 1;
    default:return 0;
    }
}
/* Lexbor supports functional selectors. Admit bounded nested lists instead
 * of rejecting the entire author rule whenever it uses :not/:is/:where.
 * Exclude :has and nonimplemented state-dependent pseudo classes. */
static int supported_list(const lxb_css_selector_list_t *list,unsigned depth,unsigned *budget){
    if(depth>4)return 0;
    unsigned groups=0;
    for(;list;list=list->next){
        if(++groups>16)return 0;
        unsigned n=0;
        for(const lxb_css_selector_t *s=list->first;s;s=s->next){
            if(++n>16||!*budget)return 0;
            --*budget;
            if(s->type<LXB_CSS_SELECTOR_TYPE_ANY||
               s->type>LXB_CSS_SELECTOR_TYPE_PSEUDO_CLASS_FUNCTION||
               s->combinator>LXB_CSS_SELECTOR_COMBINATOR_FOLLOWING)return 0;
            if(s->type==LXB_CSS_SELECTOR_TYPE_PSEUDO_CLASS&&!safe_pseudo(s->u.pseudo.type))return 0;
            if(s->type==LXB_CSS_SELECTOR_TYPE_PSEUDO_CLASS_FUNCTION){
                if(!s->u.pseudo.data)return 0;
                switch(s->u.pseudo.type){
                case LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_IS:
                case LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_NOT:
                case LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_WHERE:
                    if(!supported_list(s->u.pseudo.data,depth+1,budget))return 0;
                    break;
                case LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_NTH_CHILD:
                case LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_NTH_LAST_CHILD:{
                    const lxb_css_selector_anb_of_t *v=s->u.pseudo.data;
                    if(v->of&&(!supported_list(v->of,depth+1,budget)||dynamic_list(v->of)))return 0;
                    break;
                }
                case LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_NTH_OF_TYPE:
                case LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_NTH_LAST_OF_TYPE:break;
                default:return 0;
                }
            }
        }
        if(!n)return 0;
    }
    return groups!=0;
}
int web_selector_supported(const lxb_css_selector_list_t *list){
    unsigned budget=128;return supported_list(list,0,&budget);
}
/* Match stateful compounds without modifying DOM attributes or exposing
 * internal state to script. Ordinary selectors still use Lexbor's matcher. */
static int ancestor_state(lxb_dom_node_t *n,lxb_dom_node_t *target){
    for(unsigned i=0;target&&i<128;i++,target=target->parent)if(target==n)return 1;
    return 0;
}
static int state_test(web_cascade_t *c,lxb_dom_node_t *n,unsigned p){
    if(p==LXB_CSS_SELECTOR_PSEUDO_CLASS_HOVER)return ancestor_state(n,c->hover);
    if(p==LXB_CSS_SELECTOR_PSEUDO_CLASS_ACTIVE)return ancestor_state(n,c->active);
    if(p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FOCUS_WITHIN)return ancestor_state(n,c->focus);
    return n==c->focus&&(p!=LXB_CSS_SELECTOR_PSEUDO_CLASS_FOCUS_VISIBLE||c->keyboard_focus);
}
static lxb_status_t state_matched(lxb_dom_node_t *node,lxb_css_selector_specificity_t spec,void *ctx){
    (void)node;(void)spec;*(int *)ctx=1;return LXB_STATUS_OK;
}
static int state_list(web_cascade_t *,lxb_dom_node_t *,const lxb_css_selector_list_t *,unsigned *);
static int state_compound(web_cascade_t *c,lxb_dom_node_t *n,const lxb_css_selector_t *last,unsigned *budget){
    if(!n||n->type!=LXB_DOM_NODE_TYPE_ELEMENT||!*budget||!last)return 0;
    --*budget;
    const lxb_css_selector_t *first=last;
    while(first->prev&&first->combinator==LXB_CSS_SELECTOR_COMBINATOR_CLOSE)first=first->prev;
    lxb_css_selector_t nodes[16];lxb_css_selector_list_t list={0};unsigned count=0;
    for(const lxb_css_selector_t *s=first;s;s=s->next){
        int omit=0;
        if(s->type==LXB_CSS_SELECTOR_TYPE_PSEUDO_CLASS&&dynamic_pseudo(s->u.pseudo.type)){
            if(!state_test(c,n,s->u.pseudo.type))return 0;omit=1;
        }else if(s->type==LXB_CSS_SELECTOR_TYPE_PSEUDO_CLASS_FUNCTION){
            unsigned p=s->u.pseudo.type;
            if((p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_IS||p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_NOT||p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_WHERE)&&dynamic_list(s->u.pseudo.data)){
                int yes=state_list(c,n,s->u.pseudo.data,budget);
                if(!*budget||yes==(p==LXB_CSS_SELECTOR_PSEUDO_CLASS_FUNCTION_NOT))return 0;omit=1;
            }
        }
        if(!omit){
            if(count==16)return 0;
            nodes[count]=*s;nodes[count].list=&list;
            nodes[count].prev=count?&nodes[count-1]:NULL;
            nodes[count].next=NULL;
            nodes[count].combinator=count?LXB_CSS_SELECTOR_COMBINATOR_CLOSE:LXB_CSS_SELECTOR_COMBINATOR_DESCENDANT;
            if(count)nodes[count-1].next=&nodes[count];count++;
        }
        if(s==last)break;
    }
    if(count){
        int yes=0;list.first=nodes;list.last=&nodes[count-1];
        lxb_selectors_match_node(c->selectors,n,&list,state_matched,&yes);if(!yes)return 0;
    }
    if(!first->prev)return 1;
    unsigned k=first->combinator;
    if(k==LXB_CSS_SELECTOR_COMBINATOR_CHILD)return state_compound(c,n->parent,first->prev,budget);
    if(k==LXB_CSS_SELECTOR_COMBINATOR_DESCENDANT){
        for(n=n->parent;n&&*budget;n=n->parent)if(state_compound(c,n,first->prev,budget))return 1;
    }else if(k==LXB_CSS_SELECTOR_COMBINATOR_SIBLING||k==LXB_CSS_SELECTOR_COMBINATOR_FOLLOWING){
        for(n=n->prev;n&&*budget;n=n->prev)if(n->type==LXB_DOM_NODE_TYPE_ELEMENT){
            if(state_compound(c,n,first->prev,budget))return 1;
            if(k==LXB_CSS_SELECTOR_COMBINATOR_SIBLING)break;
        }
    }
    return 0;
}
static int state_list(web_cascade_t *c,lxb_dom_node_t *n,const lxb_css_selector_list_t *list,unsigned *budget){
    for(;list&&*budget;list=list->next)if(state_compound(c,n,list->last,budget))return 1;
    return 0;
}
static void cascade_match(web_cascade_t *c,lxb_dom_node_t *n,const lxb_css_selector_list_t *list,match_t *m){
    if(!dynamic_list(list)){lxb_selectors_match_node(c->selectors,n,list,matched,m);return;}
    for(;list;list=list->next){unsigned budget=256;
        if(state_compound(c,n,list->last,&budget))matched(n,list->specificity,m);
    }
}
/* A pseudo-element is not a DOM node. Match a bounded copy of its originating
 * element selector, then cascade its independent content/style declarations. */
static int pseudo_selector(const lxb_css_selector_list_t *list,int after,lxb_css_selector_list_t *copy,lxb_css_selector_t nodes[12]) {
    if(!list || list->next || !list->last || list->last->type!=LXB_CSS_SELECTOR_TYPE_PSEUDO_ELEMENT)return 0;
    unsigned want=after?LXB_CSS_SELECTOR_PSEUDO_ELEMENT_AFTER:LXB_CSS_SELECTOR_PSEUDO_ELEMENT_BEFORE;
    if(list->last->u.pseudo.type!=want)return 0;
    *copy=*list;copy->next=copy->prev=NULL;
    unsigned n=0;
    for(const lxb_css_selector_t *s=list->first;s && s!=list->last;s=s->next) {
        if(n==12)return 0;
        nodes[n]=*s;nodes[n].list=copy;nodes[n].prev=n?&nodes[n-1]:NULL;nodes[n].next=NULL;
        if(n)nodes[n-1].next=&nodes[n];
        n++;
    }
    if(!n){copy->first=copy->last=NULL;return 1;}
    copy->first=&nodes[0];copy->last=&nodes[n-1];
    return web_selector_supported(copy);
}
/* Rejected fast-path candidates still cost CPU. Previously only actual
 * matcher calls counted, leaving O(elements * rules) scans effectively
 * unbounded on documents with many unrelated class selectors. */
static int cascade_stop(web_cascade_t *c){
    if(c->stopped)return 1;
    if(c->stop&&c->stop(c->stop_ctx)){c->stopped=1;return 1;}
    return 0;
}
void web_cascade_generated(web_cascade_t *c,lxb_dom_node_t *node,int after,web_style_t *style,char out[256]) {
    out[0]=0;
    if(!c->selectors||cascade_stop(c))return;
    match_t m={.style=style,.viewport=c->viewport,.viewport_height=c->viewport_height,.root_font_px=c->root_font_px,.inherited_scale=style->scale,.inherited_font_px=style->font_px?style->font_px:12*style->scale,.inherited_background=style->background,.opacity=255,.generated=out};
    for(unsigned i=0;i<c->pseudo_count && c->pseudo_checks<250000;i++,c->pseudo_checks++){
        lxb_css_selector_t nodes[12];lxb_css_selector_list_t list;
        lxb_css_rule_style_t *rule=c->pseudo_rules[i];
        if(!pseudo_selector(rule->selector,after,&list,nodes))continue;
        m.source_url=c->pseudo_urls[i];m.declarations=rule->declarations;
        if(list.first)cascade_match(c,node,&list,&m);
        else apply(&m,m.declarations,list.specificity,0);
    }
}
int web_cascade_init(web_cascade_t *c) {
    memset(c,0,sizeof(*c));
    c->viewport=1024;c->viewport_height=768;c->root_font_px=16;c->scan_limit=WEB_CSS_CHECK_MAX;
    c->selectors=lxb_selectors_create();
    if(!c->selectors || lxb_selectors_init(c->selectors)!=LXB_STATUS_OK) {
        web_cascade_free(c); return -1;
    }
    return 0;
}
void web_cascade_free(web_cascade_t *c) {
    if(c->selectors) lxb_selectors_destroy(c->selectors,true);
    for(unsigned i=0;i<c->sheet_count;i++){lxb_css_stylesheet_destroy(c->sheets[i],true);free(c->sheet_urls[i]);}
    for(unsigned i=0;i<c->font_face_count;i++)free(c->font_faces[i].url);
    free(c->sheets);free(c->sheet_urls);free(c->rules);free(c->rule_keys);free(c->rule_urls);
    while(c->allocated_vars){web_css_var_t *v=c->allocated_vars;c->allocated_vars=v->allocated;free(v);}
    memset(c,0,sizeof(*c));
}
/* A required simple selector in the rightmost compound can reject a
 * candidate without calling the full Lexbor matcher. Never reject grouped
 * selectors or namespaced selectors on this fast path. */
static const lxb_css_selector_t *rule_key(const lxb_css_selector_list_t *list) {
    if(!list || list->next)return NULL;
    const lxb_css_selector_t *best=NULL;
    for(const lxb_css_selector_t *s=list->last;s;s=s->prev) {
        if(!s->ns.length && s->name.length &&
           (s->type==LXB_CSS_SELECTOR_TYPE_ID || s->type==LXB_CSS_SELECTOR_TYPE_CLASS ||
            s->type==LXB_CSS_SELECTOR_TYPE_ELEMENT)) {
            if(s->type==LXB_CSS_SELECTOR_TYPE_ID)return s;
            if(!best || s->type==LXB_CSS_SELECTOR_TYPE_CLASS)best=s;
        }
        if(s->combinator!=LXB_CSS_SELECTOR_COMBINATOR_CLOSE)break;
    }
    return best;
}
typedef struct {const lxb_char_t *tag,*id,*classes;size_t tag_len,id_len,class_len;} element_key_t;
static int ascii_space(unsigned char c){return c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\f';}
static int candidate(const lxb_css_selector_t *key,const element_key_t *e) {
    if(!key)return 1;
    size_t n=key->name.length;
    const char *name=(const char *)key->name.data;
    if(key->type==LXB_CSS_SELECTOR_TYPE_ELEMENT)
        return e->tag && e->tag_len==n && !strncasecmp((const char *)e->tag,name,n);
    if(key->type==LXB_CSS_SELECTOR_TYPE_ID)
        return e->id && e->id_len==n && !strncasecmp((const char *)e->id,name,n);
    if(!e->classes)return 0;
    for(size_t i=0;i<e->class_len;) {
        while(i<e->class_len && ascii_space(e->classes[i]))i++;
        size_t start=i;while(i<e->class_len && !ascii_space(e->classes[i]))i++;
        if(i-start==n && !strncasecmp((const char *)e->classes+start,name,n))return 1;
    }
    return 0;
}
static int grow_array(void **p,unsigned n,size_t size){
    void *v=realloc(*p,(size_t)n*size);if(!v)return 0;*p=v;return 1;
}
static int reserve_sheets(web_cascade_t *c){
    if(c->sheet_count<c->sheet_capacity)return 1;
    unsigned n=c->sheet_capacity?c->sheet_capacity*2:16;if(n>WEB_SHEET_MAX)n=WEB_SHEET_MAX;
    if(n<=c->sheet_count||!grow_array((void **)&c->sheets,n,sizeof(*c->sheets))||!grow_array((void **)&c->sheet_urls,n,sizeof(*c->sheet_urls)))return 0;
    c->sheet_capacity=n;return 1;
}
static int reserve_rules(web_cascade_t *c){
    if(c->rule_count<c->rule_capacity)return 1;
    unsigned n=c->rule_capacity?c->rule_capacity*2:256;if(n>WEB_RULE_MAX)n=WEB_RULE_MAX;
    if(n<=c->rule_count||!grow_array((void **)&c->rules,n,sizeof(*c->rules))||!grow_array((void **)&c->rule_keys,n,sizeof(*c->rule_keys))||!grow_array((void **)&c->rule_urls,n,sizeof(*c->rule_urls)))return 0;
    c->rule_capacity=n;return 1;
}
void web_cascade_add(web_cascade_t *c,const char *text,size_t length) {
    if(cascade_stop(c)||!c->selectors || !length || length>WEB_CSS_BYTES_MAX || c->sheet_count==WEB_SHEET_MAX ||
       c->rule_count==WEB_RULE_MAX || length>8u*1024u*1024u-c->css_bytes || !reserve_sheets(c)) return;
    size_t prepared_len=0;
    char *prepared=web_css_prepare(c,text,length,&prepared_len);
    if(!prepared)return;
    lxb_css_parser_t *p=lxb_css_parser_create();
    lxb_css_stylesheet_t *sheet=NULL;
    if(!p || lxb_css_parser_init(p,NULL)!=LXB_STATUS_OK) goto done;
    sheet=lxb_css_stylesheet_create(NULL);
    if(!sheet || lxb_css_stylesheet_parse(sheet,p,(const lxb_char_t *)prepared,prepared_len)!=LXB_STATUS_OK) goto done;
    if(!sheet->root || sheet->root->type!=LXB_CSS_RULE_LIST) goto done;
    const char *source=c->source_url?c->source_url:c->base;
    char *owned=source?strdup(source):NULL;
    if(source&&!owned)goto done;
    c->css_bytes+=length;
    c->sheet_urls[c->sheet_count]=owned;c->sheets[c->sheet_count++]=sheet;
    lxb_css_rule_list_t *list=(lxb_css_rule_list_t *)sheet->root;
    sheet=NULL;
    for(lxb_css_rule_t *r=list->first;r && c->rule_count<WEB_RULE_MAX;r=r->next) {
        if(c->stop&&(c->rule_count&255u)==0&&cascade_stop(c))break;
        if(r->type!=LXB_CSS_RULE_STYLE) continue;
        lxb_css_rule_style_t *rule=(lxb_css_rule_style_t *)r;
        if(web_selector_supported(rule->selector)) {
            if(!reserve_rules(c))break;
            if(dynamic_list(rule->selector))c->state_rules=1;
            c->rule_keys[c->rule_count]=rule_key(rule->selector);
            c->rule_urls[c->rule_count]=owned;c->rules[c->rule_count++]=rule;
        }
        else if(c->pseudo_count<256) {
            lxb_css_selector_t nodes[12];lxb_css_selector_list_t copy;
            if(pseudo_selector(rule->selector,0,&copy,nodes)||pseudo_selector(rule->selector,1,&copy,nodes)){if(dynamic_list(&copy))c->state_rules=1;c->pseudo_urls[c->pseudo_count]=owned;c->pseudo_rules[c->pseudo_count++]=rule;}
        }
    }
done:
    if(p) lxb_css_parser_destroy(p,true);
    if(sheet) lxb_css_stylesheet_destroy(sheet,true);
    free(prepared);
}
void web_cascade_apply(web_cascade_t *c,lxb_dom_node_t *node,web_style_t *style) {
    if(cascade_stop(c))return;
    match_t m={.style=style,.viewport=c->viewport,.viewport_height=c->viewport_height,.root_font_px=c->root_font_px,.inherited_scale=style->scale,.inherited_font_px=style->font_px?style->font_px:12*style->scale,.inherited_background=style->background,.opacity=255};
    element_key_t e={0};
    lxb_dom_element_t *el=lxb_dom_interface_element(node);
    e.tag=lxb_dom_element_local_name(el,&e.tag_len);
    e.id=lxb_dom_element_get_attribute(el,(const lxb_char_t *)"id",2,&e.id_len);
    e.classes=lxb_dom_element_get_attribute(el,(const lxb_char_t *)"class",5,&e.class_len);
    m.cascade=c;m.inherited_scope=style->scope;
    size_t len=0;const lxb_char_t *raw=lxb_dom_element_get_attribute(el,(const lxb_char_t *)"style",5,&len);
    lxb_css_parser_t *p=NULL;lxb_css_memory_t *memory=NULL;
    const lxb_css_rule_declaration_list_t *inline_list=NULL;char *prepared=NULL;
    if(raw&&len&&len<=8192&&c->inline_count<16384&&web_csp_allow(c->csp,CSP_STYLE_ATTR,c->base,NULL,NULL,0,(const char *)raw,len)){
        c->inline_count++;p=lxb_css_parser_create();memory=lxb_css_memory_create();
        if(p&&memory&&lxb_css_memory_init(memory,128)==LXB_STATUS_OK&&lxb_css_parser_init(p,NULL)==LXB_STATUS_OK){
            p->memory=memory;size_t n=len;prepared=web_css_prepare(c,(const char *)raw,len,&n);
            if(prepared)inline_list=lxb_css_declaration_list_parse(p,(const lxb_char_t *)prepared,n);
        }
    }
    for(int pass=0;pass<2;pass++){
        m.collect_vars=pass==0;
        if(c->selectors)for(unsigned i=0;i<c->rule_count&&c->checks<WEB_CSS_CHECK_MAX&&c->scans<c->scan_limit;i++){
            if((c->scans++&255u)==0&&cascade_stop(c))break;
            if(!candidate(c->rule_keys[i],&e))continue;
            c->checks++;m.source_url=c->rule_urls[i];m.declarations=c->rules[i]->declarations;
            cascade_match(c,node,c->rules[i]->selector,&m);
        }
        m.source_url=c->base;apply(&m,inline_list,0,1);
    }
    if(p)lxb_css_parser_destroy(p,true);if(memory)lxb_css_memory_destroy(memory,true);free(prepared);
    style->font_local[0]=0;style->font_remote=NULL;
    for(unsigned i=c->font_face_count;i>0;){i--;if(!strcasecmp(c->font_faces[i].family,style->font_family)){strcpy(style->font_local,c->font_faces[i].local);style->font_remote=c->font_faces[i].url;break;}}
    if(style->box.animation_ms&&style->animation_name[0])for(unsigned i=0;i<c->keyframe_count;i++)if(!strcmp(c->keyframes[i].name,style->animation_name)){
        style->box.animation_defined=1;memcpy(style->box.animation_from,c->keyframes[i].from,sizeof(style->box.animation_from));memcpy(style->box.animation_to,c->keyframes[i].to,sizeof(style->box.animation_to));break;
    }
    if(node->local_name==LXB_TAG_HTML&&style->font_px)c->root_font_px=style->font_px;
    if(m.opacity<255){style->box.opacity_set=1;style->box.opacity=m.opacity;}
}

int web_css_keyframe_translation(const char *s,size_t n,int xy[2]){
    if(!s||!n||n>256)return 0;
    char value[257];memcpy(value,s,n);value[n]=0;
    web_style_t style={0};match_t m={.style=&style,.inherited_scale=1,.viewport=1024};
    if(!logical(&m,"transform",value,1)||style.box.translate_percent||style.box.transform_scale||style.box.affine_set)return 0;
    xy[0]=style.box.translate_x;xy[1]=style.box.translate_y;return 1;
}
