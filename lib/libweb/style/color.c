/* CSS colours: every notation becomes sRGB 0xAARRGGBB. Interface: css.h. */
#include "css.h"
#include <math.h>
#include <string.h>

static const struct {const char *name;uint32_t rgb;} names[]={
    {"-webkit-link",0x0000ee},{"accentcolor",0x0075ff},{"accentcolortext",0xffffff},{"activetext",0xff0000},{"aliceblue",0xf0f8ff},{"antiquewhite",0xfaebd7},{"aqua",0x00ffff},{"aquamarine",0x7fffd4},{"azure",0xf0ffff},{"beige",0xf5f5dc},{"bisque",0xffe4c4},{"black",0x000000},{"blanchedalmond",0xffebcd},{"blue",0x0000ff},{"blueviolet",0x8a2be2},{"brown",0xa52a2a},{"burlywood",0xdeb887},{"buttonborder",0x767676},{"buttonface",0xefefef},{"buttontext",0x000000},{"cadetblue",0x5f9ea0},{"canvas",0xffffff},{"canvastext",0x000000},{"chartreuse",0x7fff00},{"chocolate",0xd2691e},{"coral",0xff7f50},{"cornflowerblue",0x6495ed},{"cornsilk",0xfff8dc},{"crimson",0xdc143c},{"cyan",0x00ffff},{"darkblue",0x00008b},{"darkcyan",0x008b8b},{"darkgoldenrod",0xb8860b},{"darkgray",0xa9a9a9},{"darkgreen",0x006400},{"darkgrey",0xa9a9a9},{"darkkhaki",0xbdb76b},{"darkmagenta",0x8b008b},{"darkolivegreen",0x556b2f},{"darkorange",0xff8c00},{"darkorchid",0x9932cc},{"darkred",0x8b0000},{"darksalmon",0xe9967a},{"darkseagreen",0x8fbc8f},{"darkslateblue",0x483d8b},{"darkslategray",0x2f4f4f},{"darkslategrey",0x2f4f4f},{"darkturquoise",0x00ced1},{"darkviolet",0x9400d3},{"deeppink",0xff1493},{"deepskyblue",0x00bfff},{"dimgray",0x696969},{"dimgrey",0x696969},{"dodgerblue",0x1e90ff},{"field",0xffffff},{"fieldtext",0x000000},{"firebrick",0xb22222},{"floralwhite",0xfffaf0},{"forestgreen",0x228b22},{"fuchsia",0xff00ff},{"gainsboro",0xdcdcdc},{"ghostwhite",0xf8f8ff},{"gold",0xffd700},{"goldenrod",0xdaa520},{"gray",0x808080},{"graytext",0x808080},{"green",0x008000},{"greenyellow",0xadff2f},{"grey",0x808080},{"highlight",0x3367d1},{"highlighttext",0xffffff},{"honeydew",0xf0fff0},{"hotpink",0xff69b4},{"indianred",0xcd5c5c},{"indigo",0x4b0082},{"ivory",0xfffff0},{"khaki",0xf0e68c},{"lavender",0xe6e6fa},{"lavenderblush",0xfff0f5},{"lawngreen",0x7cfc00},{"lemonchiffon",0xfffacd},{"lightblue",0xadd8e6},{"lightcoral",0xf08080},{"lightcyan",0xe0ffff},{"lightgoldenrodyellow",0xfafad2},{"lightgray",0xd3d3d3},{"lightgreen",0x90ee90},{"lightgrey",0xd3d3d3},{"lightpink",0xffb6c1},{"lightsalmon",0xffa07a},{"lightseagreen",0x20b2aa},{"lightskyblue",0x87cefa},{"lightslategray",0x778899},{"lightslategrey",0x778899},{"lightsteelblue",0xb0c4de},{"lightyellow",0xffffe0},{"lime",0x00ff00},{"limegreen",0x32cd32},{"linen",0xfaf0e6},{"linktext",0x0000ee},{"magenta",0xff00ff},{"mark",0xffff00},{"marktext",0x000000},{"maroon",0x800000},{"mediumaquamarine",0x66cdaa},{"mediumblue",0x0000cd},{"mediumorchid",0xba55d3},{"mediumpurple",0x9370db},{"mediumseagreen",0x3cb371},{"mediumslateblue",0x7b68ee},{"mediumspringgreen",0x00fa9a},{"mediumturquoise",0x48d1cc},{"mediumvioletred",0xc71585},{"midnightblue",0x191970},{"mintcream",0xf5fffa},{"mistyrose",0xffe4e1},{"moccasin",0xffe4b5},{"navajowhite",0xffdead},{"navy",0x000080},{"oldlace",0xfdf5e6},{"olive",0x808000},{"olivedrab",0x6b8e23},{"orange",0xffa500},{"orangered",0xff4500},{"orchid",0xda70d6},{"palegoldenrod",0xeee8aa},{"palegreen",0x98fb98},{"paleturquoise",0xafeeee},{"palevioletred",0xdb7093},{"papayawhip",0xffefd5},{"peachpuff",0xffdab9},{"peru",0xcd853f},{"pink",0xffc0cb},{"plum",0xdda0dd},{"powderblue",0xb0e0e6},{"purple",0x800080},{"rebeccapurple",0x663399},{"red",0xff0000},{"rosybrown",0xbc8f8f},{"royalblue",0x4169e1},{"saddlebrown",0x8b4513},{"salmon",0xfa8072},{"sandybrown",0xf4a460},{"seagreen",0x2e8b57},{"seashell",0xfff5ee},{"selecteditem",0x3367d1},{"selecteditemtext",0xffffff},{"sienna",0xa0522d},{"silver",0xc0c0c0},{"skyblue",0x87ceeb},{"slateblue",0x6a5acd},{"slategray",0x708090},{"slategrey",0x708090},{"snow",0xfffafa},{"springgreen",0x00ff7f},{"steelblue",0x4682b4},{"tan",0xd2b48c},{"teal",0x008080},{"thistle",0xd8bfd8},{"tomato",0xff6347},{"turquoise",0x40e0d0},{"violet",0xee82ee},{"visitedtext",0x551a8b},{"wheat",0xf5deb3},{"white",0xffffff},{"whitesmoke",0xf5f5f5},{"yellow",0xffff00},{"yellowgreen",0x9acd32}
};
typedef struct {double c[3],a;} rgba_t; /* sRGB 0..1 or the channels of another space */
enum {SPACE_SRGB,SPACE_LINEAR,SPACE_HSL,SPACE_HWB,SPACE_LAB,SPACE_LCH,SPACE_OKLAB,SPACE_OKLCH,SPACE_P3,SPACE_XYZ};

static double unit(double v){return v>0?v<1?v:1:0;}
static double linear(double v){double a=fabs(v);return a<=0.04045?v/12.92:copysign(pow((a+0.055)/1.055,2.4),v);}
static double gamma_of(double v){double a=fabs(v);return a<=0.0031308?v*12.92:copysign(1.055*pow(a,1/2.4)-0.055,v);}
static void each(double c[3],double (*f)(double)){for(int i=0;i<3;i++)c[i]=f(c[i]);}
static void multiply(const double m[9],double c[3]){
    double r[3];for(int i=0;i<3;i++)r[i]=m[i*3]*c[0]+m[i*3+1]*c[1]+m[i*3+2]*c[2];
    memcpy(c,r,sizeof(r));
}
static double hue_part(double p,double q,double t){
    t-=floor(t);
    return t<1.0/6?p+(q-p)*6*t:t<0.5?q:t<2.0/3?p+(q-p)*(2.0/3-t)*6:p;
}
static void hsl(double c[3]){
    double h=c[0]/360,s=unit(c[1]),l=unit(c[2]),q=l<0.5?l*(1+s):l+s-l*s,p=2*l-q;
    c[0]=hue_part(p,q,h+1.0/3);c[1]=hue_part(p,q,h);c[2]=hue_part(p,q,h-1.0/3);
}
static void polar(double c[3]){double h=c[2]*M_PI/180,k=c[1];c[1]=k*cos(h);c[2]=k*sin(h);}
static void xyz_to_linear(double c[3]){ /* D65 */
    static const double m[9]={3.2409699419045226,-1.537383177570094,-0.4986107602930034,-0.9692436362808796,1.8759675015077202,0.04155505740717559,0.05563007969699366,-0.20397695888897652,1.0569715142428786};
    multiply(m,c);
}
static void to_srgb(int space,double c[3]){
    switch(space){
    case SPACE_LINEAR:each(c,gamma_of);break;
    case SPACE_HSL:hsl(c);break;
    case SPACE_HWB:{
        double w=unit(c[1]),b=unit(c[2]);if(w+b>=1){c[0]=c[1]=c[2]=w/(w+b);break;}
        c[1]=1;c[2]=0.5;hsl(c);for(int i=0;i<3;i++)c[i]=c[i]*(1-w-b)+w;break;
    }
    case SPACE_LCH:polar(c); /* fall through */
    case SPACE_LAB:{
        double fy=(c[0]+16)/116,fx=c[1]/500+fy,fz=fy-c[2]/200,k=24389.0/27,e=216.0/24389;
        double x=fx*fx*fx>e?fx*fx*fx:(116*fx-16)/k,y=c[0]>k*e?fy*fy*fy:c[0]/k,z=fz*fz*fz>e?fz*fz*fz:(116*fz-16)/k;
        static const double d50[9]={0.9554734527042182,-0.023098536874261423,0.0632593086610217,-0.028369706963208136,1.0099954580058226,0.021041398966943008,0.012314001688319899,-0.020507696433477912,1.3303659366080753};
        c[0]=x*0.9642956764295677;c[1]=y;c[2]=z*0.8251046025104602;multiply(d50,c);xyz_to_linear(c);each(c,gamma_of);break;
    }
    case SPACE_OKLCH:polar(c); /* fall through */
    case SPACE_OKLAB:{
        double l=c[0]+0.3963377774*c[1]+0.2158037573*c[2],m=c[0]-0.1055613458*c[1]-0.0638541728*c[2],s=c[0]-0.0894841775*c[1]-1.2914855480*c[2];
        l=l*l*l;m=m*m*m;s=s*s*s;
        c[0]=4.0767416621*l-3.3077115913*m+0.2309699292*s;c[1]=-1.2684380046*l+2.6097574011*m-0.3413193965*s;c[2]=-0.0041960863*l-0.7034186147*m+1.7076147010*s;
        each(c,gamma_of);break;
    }
    case SPACE_P3:{
        static const double m[9]={1.2249401762805598,-0.22494017628055996,0,-0.042056954709688163,1.0420569547096881,0,-0.019637554590334432,-0.078636045550631889,1.0982736001409663};
        each(c,linear);multiply(m,c);each(c,gamma_of);break;
    }
    case SPACE_XYZ:xyz_to_linear(c);each(c,gamma_of);break;
    default:break;
    }
}
static void to_oklab(double c[3]){
    each(c,linear);
    double l=cbrt(0.4122214708*c[0]+0.5363325363*c[1]+0.0514459929*c[2]),m=cbrt(0.2119034982*c[0]+0.6806995451*c[1]+0.1073969566*c[2]),s=cbrt(0.0883024619*c[0]+0.2817188376*c[1]+0.6299787005*c[2]);
    c[0]=0.2104542553*l+0.7936177850*m-0.0040720468*s;c[1]=1.9779984951*l-2.4285922050*m+0.4505937099*s;c[2]=0.0259040371*l+0.7827717662*m-0.8086757660*s;
}
static void to_hsl(double c[3]){
    double r=c[0],g=c[1],b=c[2],mx=fmax(r,fmax(g,b)),mn=fmin(r,fmin(g,b)),d=mx-mn,l=(mx+mn)/2,h=0;
    if(d>1e-9){h=mx==r?fmod((g-b)/d+6,6):mx==g?(b-r)/d+2:(r-g)/d+4;}
    c[0]=h*60;c[1]=d>1e-9?d/(1-fabs(2*l-1)):0;c[2]=l;
}
static css_color_t pack(const rgba_t *v){
    uint32_t out=(uint32_t)(unit(v->a)*255+0.5)<<24;
    for(int i=0;i<3;i++)out|=(uint32_t)(unit(v->c[i])*255+0.5)<<(16-8*i);
    return out==CSS_CURRENT?0:out;
}
static rgba_t unpack(css_color_t c){return (rgba_t){{(c>>16&255)/255.0,(c>>8&255)/255.0,(c&255)/255.0},(c>>24)/255.0};}
static int hexdigit(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;}
static int parse(css_cur_t *,const css_env_t *,rgba_t *,unsigned depth);
/* r g b h s l a b c: names of the channels of a relative colour. */
typedef struct {const char *names;double v[4];} origin_t;
static int channel(css_cur_t *c,const css_env_t *env,double percent,const origin_t *o,double *out){
    css_cur_t n=*c;css_tok_t t=css_next_solid(&n);
    if(css_is(&t,"none")){*c=n;*out=0;return 1;}
    if(o&&t.t==CSS_T_IDENT){
        if(css_is(&t,"alpha")){*out=o->v[3];*c=n;return 1;}
        if(t.n==1)for(int i=0;i<3;i++)if(o->names[i]==t.s[0]){*out=o->v[i];*c=n;return 1;}
        return 0;
    }
    int kind;css_value_t v;if(!css_read_number(c,env,&kind,&v))return 0;
    if(kind==0||kind==2){*out=v.n;return 1;}
    if(kind!=1)return 0;
    css_len_t l=css_compute_len(&v,env);if(l.t!=CSS_LEN||l.px!=0)return 0;
    *out=l.pct*percent/100;return 1;
}
static int comma(css_cur_t *c){css_cur_t n=*c;css_tok_t t=css_next_solid(&n);if(t.t!=CSS_T_DELIM||t.c!=',')return 0;*c=n;return 1;}
static int mix(css_cur_t c,const css_env_t *env,rgba_t *out,unsigned depth){
    css_tok_t t=css_next_solid(&c);if(!css_is(&t,"in"))return 0;
    t=css_next_solid(&c);
    int space=css_is(&t,"oklab")||css_is(&t,"oklch")||css_is(&t,"lab")||css_is(&t,"lch")?SPACE_OKLAB:css_is(&t,"srgb-linear")?SPACE_LINEAR:SPACE_SRGB;
    while(!comma(&c))if(css_next_solid(&c).t==CSS_T_END)return 0;
    rgba_t v[2];double p[2]={-1,-1};
    for(int i=0;i<2;i++){
        double n;css_cur_t at=c;
        if(channel(&at,env,1,NULL,&n)){p[i]=n;c=at;}
        if(!parse(&c,env,&v[i],depth))return 0;
        at=c;if(p[i]<0&&channel(&at,env,1,NULL,&n)){p[i]=n;c=at;}
        if(!i&&!comma(&c))return 0;
    }
    if(p[0]<0&&p[1]<0)p[0]=p[1]=0.5;
    else if(p[0]<0)p[0]=1-p[1];
    else if(p[1]<0)p[1]=1-p[0];
    double sum=p[0]+p[1];if(!(sum>0))return 0;
    double scale=sum<1?sum:1;p[0]/=sum;p[1]/=sum;
    for(int i=0;i<2;i++){
        if(space==SPACE_OKLAB)to_oklab(v[i].c);else if(space==SPACE_LINEAR)each(v[i].c,linear);
    }
    out->a=v[0].a*p[0]+v[1].a*p[1];
    for(int i=0;i<3;i++)out->c[i]=out->a>0?(v[0].c[i]*v[0].a*p[0]+v[1].c[i]*v[1].a*p[1])/out->a:0;
    out->a*=scale;to_srgb(space,out->c);return 1;
}
static int function(const css_tok_t *name,css_cur_t c,const css_env_t *env,rgba_t *out,unsigned depth){
    static const struct {const char *name,*channels;int space;double scale[3];} kinds[]={
        {"rgb","rgb",SPACE_SRGB,{255,255,255}},{"rgba","rgb",SPACE_SRGB,{255,255,255}},{"hsl","hsl",SPACE_HSL,{360,100,100}},{"hsla","hsl",SPACE_HSL,{360,100,100}},
        {"hwb","hwb",SPACE_HWB,{360,100,100}},{"lab","lab",SPACE_LAB,{100,125,125}},{"lch","lch",SPACE_LCH,{100,150,360}},
        {"oklab","lab",SPACE_OKLAB,{1,0.4,0.4}},{"oklch","lch",SPACE_OKLCH,{1,0.4,360}},{"color","rgb",SPACE_SRGB,{1,1,1}}};
    if(css_is(name,"color-mix"))return mix(c,env,out,depth);
    if(css_is(name,"light-dark")){
        rgba_t a,b;if(!parse(&c,env,&a,depth)||!comma(&c)||!parse(&c,env,&b,depth))return 0;
        *out=env->dark?b:a;return 1;
    }
    unsigned k=0;while(k<sizeof(kinds)/sizeof(*kinds)&&!css_is(name,kinds[k].name))k++;
    if(k==sizeof(kinds)/sizeof(*kinds))return 0;
    int space=kinds[k].space;origin_t from;const origin_t *o=NULL;
    css_cur_t at=c;css_tok_t t=css_next_solid(&at);
    if(css_is(&t,"from")){
        rgba_t v;if(!parse(&at,env,&v,depth))return 0;
        from.names=kinds[k].channels;from.v[3]=v.a;
        if(space==SPACE_HSL){to_hsl(v.c);v.c[1]*=100;v.c[2]*=100;}
        else if(space==SPACE_OKLAB||space==SPACE_OKLCH){
            to_oklab(v.c);
            if(space==SPACE_OKLCH){double a=v.c[1],b=v.c[2];v.c[1]=hypot(a,b);v.c[2]=atan2(b,a)*180/M_PI;}
        }else if(space==SPACE_SRGB&&kinds[k].scale[0]==255)for(int i=0;i<3;i++)v.c[i]*=255;
        else if(space!=SPACE_SRGB)return 0;
        memcpy(from.v,v.c,sizeof(v.c));o=&from;c=at;
    }
    if(css_is(name,"color")){
        t=css_next_solid(&c);
        space=css_is(&t,"srgb")?SPACE_SRGB:css_is(&t,"srgb-linear")?SPACE_LINEAR:css_is(&t,"display-p3")?SPACE_P3:css_is(&t,"xyz")||css_is(&t,"xyz-d65")?SPACE_XYZ:-1;
        if(space<0)return 0;
    }
    int commas=0;
    for(int i=0;i<3;i++){
        if(i){if(comma(&c))commas++;else if(commas)return 0;}
        if(!channel(&c,env,kinds[k].scale[i],o,&out->c[i]))return 0;
    }
    out->a=o?o->v[3]:1;
    t=css_next_solid(&c);
    if(t.t==CSS_T_DELIM&&(t.c=='/'||t.c==',')){if(!channel(&c,env,1,o,&out->a))return 0;t=css_next_solid(&c);}
    if(t.t!=CSS_T_END)return 0;
    if(space==SPACE_SRGB&&kinds[k].scale[0]==255)for(int i=0;i<3;i++)out->c[i]/=255;
    if(space==SPACE_HSL||space==SPACE_HWB){out->c[1]/=100;out->c[2]/=100;}
    out->a=unit(out->a);to_srgb(space,out->c);return 1;
}
static int parse(css_cur_t *c,const css_env_t *env,rgba_t *out,unsigned depth){
    css_tok_t t=css_next_solid(c);
    if(depth>6)return 0;
    if(t.t==CSS_T_HASH){
        uint32_t v=0;size_t n=t.n;if(n!=3&&n!=4&&n!=6&&n!=8)return 0;
        for(size_t i=0;i<n;i++){int d=hexdigit(t.s[i]);if(d<0)return 0;v=v<<4|(unsigned)d;if(n<6)v=v<<4|(unsigned)d;}
        *out=unpack(n==4||n==8?(v>>8)|(v<<24):v|0xff000000u);return 1;
    }
    if(t.t==CSS_T_FUNC){css_cur_t in=css_block(c,')');return function(&t,in,env,out,depth+1);}
    if(t.t!=CSS_T_IDENT)return 0;
    if(css_is(&t,"transparent")){*out=(rgba_t){0};return 1;}
    if(css_is(&t,"currentcolor")){*out=unpack(env->current);return 1;}
    size_t lo=0,hi=sizeof(names)/sizeof(*names);char word[24];if(t.n>=sizeof(word))return 0;
    for(size_t i=0;i<t.n;i++)word[i]=t.s[i]>='A'&&t.s[i]<='Z'?t.s[i]+32:t.s[i];
    word[t.n]=0;
    while(lo<hi){size_t m=(lo+hi)/2;int d=strcmp(word,names[m].name);if(!d){*out=unpack(names[m].rgb|0xff000000u);return 1;}if(d<0)hi=m;else lo=m+1;}
    return 0;
}
/* The colour at the cursor; `current` tells whether it depends on currentColor or on the colour scheme. */
int css_read_color(css_cur_t *c,const css_env_t *env,css_color_t *out,int *current){
    css_cur_t at=*c;rgba_t v;css_skip_ws(&at);css_cur_t start=at;
    if(!parse(&at,env,&v,0))return 0;
    if(current){
        *current=0;css_cur_t in={start.p,at.p};
        for(css_tok_t t=css_next(&in);t.t!=CSS_T_END;t=css_next(&in))if(css_is(&t,"currentcolor")||css_is(&t,"light-dark")||(t.t==CSS_T_FUNC&&css_is(&t,"calc")))*current=1;
    }
    *out=pack(&v);*c=at;return 1;
}
int css_parse_color(const char *s,size_t n,const css_env_t *env,css_color_t *out){
    css_cur_t c={s,s+n};return css_read_color(&c,env,out,NULL)&&css_peek(c).t==CSS_T_END;
}
