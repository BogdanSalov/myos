/* Values of CSS properties that are more than a keyword or a number: images,
 * shadows, transforms, grid tracks and so on. Interface: css.h, values.h. */
#include "values.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

int css_delim(css_cur_t *c,char ch){css_cur_t n=*c;css_tok_t t=css_next_solid(&n);if(t.t!=CSS_T_DELIM||t.c!=ch)return 0;*c=n;return 1;}
int css_take(css_cur_t *c,const char *word){css_cur_t n=*c;css_tok_t t=css_next_solid(&n);if(t.t!=CSS_T_IDENT||!css_is(&t,word))return 0;*c=n;return 1;}
int css_end(css_cur_t c){return css_peek(c).t==CSS_T_END;}
int css_read_len(css_cur_t *c,const css_env_t *e,css_len_t *out){
    css_cur_t back=*c;int kind;css_value_t v;
    if(!css_read_number(c,e,&kind,&v))return 0;
    if(kind==1){*out=css_compute_len(&v,e);return 1;}
    if(kind==0&&v.n==0){*out=(css_len_t){0};return 1;}
    *c=back;return 0;
}
static int angle(css_cur_t *c,const css_env_t *e,double *out){
    css_cur_t back=*c;int kind;css_value_t v;
    if(css_read_number(c,e,&kind,&v)&&(kind==2||(kind==0&&(v.n==0||v.kw))) ){*out=v.n;return 1;}
    *c=back;return 0;
}
static int plain_number(css_cur_t *c,const css_env_t *e,double *out){ /* a percentage is a fraction */
    css_cur_t back=*c;int kind;css_value_t v;
    if(css_read_number(c,e,&kind,&v)){
        if(kind==0){*out=v.n;return 1;}
        if(kind==1){css_len_t l=css_compute_len(&v,e);if(l.t==CSS_LEN&&l.px==0){*out=l.pct/100;return 1;}}
    }
    *c=back;return 0;
}
/* ---- positions and sizes ---- */
int css_read_position(css_cur_t *c,const css_env_t *e,css_len_t *x,css_len_t *y){
    css_len_t v[2]={{.pct=50},{.pct=50}};int axis[4],n=0,keyword[4];css_len_t val[4];
    while(n<4){
        css_cur_t at=*c;css_tok_t t=css_next_solid(&at);
        int k=css_is(&t,"left")?0:css_is(&t,"right")?1:css_is(&t,"top")?2:css_is(&t,"bottom")?3:css_is(&t,"center")?4:-1;
        if(t.t==CSS_T_IDENT&&k>=0){keyword[n]=k;axis[n]=k<2?0:k<4?1:2;val[n]=(css_len_t){.pct=k==4?50:k&1?100:0};*c=at;}
        else if(css_read_len(c,e,&val[n])){keyword[n]=-1;axis[n]=2;}
        else break;
        n++;
    }
    if(!n)return 0;
    if(n<=2){
        int first=axis[0]==1||(n==2&&axis[1]==0)?1:0;
        v[first]=val[0];if(n==2)v[!first]=val[1];
    }else for(int i=0,next=0;i<n;i++){ /* right 10px bottom 5px */
        int a=axis[i]==2?next:axis[i];next=1;
        v[a]=val[i];
        if(i+1<n&&keyword[i+1]<0){
            css_len_t o=val[++i];
            if(o.t!=CSS_LEN)return 0;
            if(keyword[i-1]==1||keyword[i-1]==3){v[a].px=-o.px;v[a].pct=100-o.pct;}else v[a]=o;
        }
    }
    *x=v[0];*y=v[1];return 1;
}
#define APPEND(type,tail,arena) ({type *n_=WEB_NEW(arena,type);if(!n_)return 0;*(tail)=n_;(tail)=(const type **)&n_->next;n_;})
static int positions(css_cur_t *c,const css_env_t *e,web_arena_t *a,const void **out){
    const css_pos_list_t *head=NULL,**tail=&head;
    do{css_pos_list_t *n=APPEND(css_pos_list_t,tail,a);if(!css_read_position(c,e,&n->x,&n->y))return 0;}while(css_delim(c,','));
    *out=head;return 1;
}
static int bg_size(css_cur_t *c,const css_env_t *e,css_pos_list_t *n){
    if(css_take(c,"cover")){n->kind=CSS_SIZE_COVER;return 1;}
    if(css_take(c,"contain")){n->kind=CSS_SIZE_CONTAIN;return 1;}
    n->kind=CSS_SIZE_LEN;
    if(css_take(c,"auto"))n->x.t=CSS_AUTO;else if(!css_read_len(c,e,&n->x))return 0;
    if(css_take(c,"auto")||!css_read_len(c,e,&n->y))n->y=(css_len_t){.t=CSS_AUTO};
    if(n->x.t==CSS_AUTO&&n->y.t==CSS_AUTO)n->kind=CSS_SIZE_AUTO;
    return 1;
}
static int sizes(css_cur_t *c,const css_env_t *e,web_arena_t *a,const void **out){
    const css_pos_list_t *head=NULL,**tail=&head;
    do{css_pos_list_t *n=APPEND(css_pos_list_t,tail,a);if(!bg_size(c,e,n))return 0;}while(css_delim(c,','));
    *out=head;return 1;
}
static int repeat_word(css_cur_t *c){return css_take(c,"repeat")?CSS_REPEAT:css_take(c,"no-repeat")?CSS_NO_REPEAT:css_take(c,"space")?CSS_REPEAT_SPACE:css_take(c,"round")?CSS_REPEAT_ROUND:-1;}
static int repeat_one(css_cur_t *c,css_kw_list_t *n){
    if(css_take(c,"repeat-x")){n->a=CSS_REPEAT;n->b=CSS_NO_REPEAT;return 1;}
    if(css_take(c,"repeat-y")){n->a=CSS_NO_REPEAT;n->b=CSS_REPEAT;return 1;}
    int x=repeat_word(c);if(x<0)return 0;
    int y=repeat_word(c);n->a=(uint8_t)x;n->b=(uint8_t)(y<0?x:y);return 1;
}
static int repeats(css_cur_t *c,web_arena_t *a,const void **out){
    const css_kw_list_t *head=NULL,**tail=&head;
    do{css_kw_list_t *n=APPEND(css_kw_list_t,tail,a);if(!repeat_one(c,n))return 0;}while(css_delim(c,','));
    *out=head;return 1;
}
int css_keyword(const css_tok_t *t,const char *words){
    for(int i=0;t->t==CSS_T_IDENT&&words;i++){
        const char *end=strchr(words,'|');size_t n=end?(size_t)(end-words):strlen(words);
        if(n==t->n){size_t k=0;while(k<n&&(t->s[k]==words[k]||(t->s[k]>='A'&&t->s[k]<='Z'&&t->s[k]+32==words[k])))k++;if(k==n)return i;}
        if(!end)break;
        words=end+1;
    }
    return -1;
}
static int keywords(css_cur_t *c,web_arena_t *a,const char *words,const void **out){
    const css_kw_list_t *head=NULL,**tail=&head;
    do{css_kw_list_t *n=APPEND(css_kw_list_t,tail,a);css_tok_t t=css_next_solid(c);int k=css_keyword(&t,words);if(k<0)return 0;n->a=(uint8_t)k;}while(css_delim(c,','));
    *out=head;return 1;
}
/* ---- images ---- */
static int stops(css_cur_t *c,const css_env_t *e,web_arena_t *a,css_image_t *img,int angles){
    css_stop_t list[64];unsigned n=0;
    do{
        if(n>=62)return 0;
        css_stop_t *s=&list[n];*s=(css_stop_t){0};double deg;
        #define STOP_POS(l) (angles?(angle(c,e,&deg)?((l)=(css_len_t){.pct=(float)(deg/3.6)},1):css_read_len(c,e,&(l))):css_read_len(c,e,&(l)))
        int before=STOP_POS(s->pos);
        if(!css_read_color(c,e,&s->color,NULL)){if(!before)return 0;s->hint=1;s->has_pos=1;n++;continue;}
        s->has_pos=(uint8_t)(before||STOP_POS(s->pos));n++;
        css_len_t second;if(s->has_pos&&STOP_POS(second)){list[n]=*s;list[n].pos=second;n++;}
        #undef STOP_POS
    }while(css_delim(c,','));
    if(n<1||!css_end(*c))return 0;
    img->stops=WEB_NEW_N(a,css_stop_t,n);if(!img->stops)return 0;
    memcpy(img->stops,list,n*sizeof(*list));img->stop_count=n;return 1;
}
static void space(css_cur_t *c,css_image_t *img){ /* where colors are mixed, after "in" */
    css_tok_t t=css_next_solid(c);img->oklab=css_is(&t,"oklab")||css_is(&t,"oklch");
    if(css_take(c,"shorter")||css_take(c,"longer")||css_take(c,"increasing")||css_take(c,"decreasing"))css_take(c,"hue");
}
static int gradient(const css_tok_t *name,css_cur_t c,const css_env_t *e,web_arena_t *a,css_image_t *img){
    const char *s=name->s;size_t n=name->n;int old=0;
    if(n>8&&css_word(s,8,"-webkit-")){s+=8;n-=8;old=1;}
    if(n>10&&css_word(s,10,"repeating-")){s+=10;n-=10;img->repeating=1;}
    if(css_take(&c,"in"))space(&c,img);
    if(css_word(s,n,"linear-gradient")){
        img->type=CSS_IMG_LINEAR;img->angle=180;double deg;int given=0;
        if(angle(&c,e,&deg)){img->angle=(float)(old?90-deg:deg);given=1;}
        else if(css_take(&c,"to")||(old&&css_peek(c).t==CSS_T_IDENT)){
            css_cur_t back=c;
            for(int i=0;i<2;i++){if(css_take(&c,"left"))img->dx=-1;else if(css_take(&c,"right"))img->dx=1;else if(css_take(&c,"top"))img->dy=-1;else if(css_take(&c,"bottom"))img->dy=1;else break;given=1;}
            if(!given)c=back;
            if(old){img->dx=(int8_t)-img->dx;img->dy=(int8_t)-img->dy;}
            if(given){img->to_corner=img->dx&&img->dy;img->angle=img->dx>0?90:img->dx<0?270:img->dy<0?0:180;}
        }
        if(css_take(&c,"in"))space(&c,img);
        if(given&&!css_delim(&c,','))return 0;
        if(!given)css_delim(&c,',');
        return stops(&c,e,a,img,0);
    }
    if(css_word(s,n,"radial-gradient")){
        img->type=CSS_IMG_RADIAL;img->extent=3;img->x=img->y=(css_len_t){.pct=50};int given=0;
        for(;;){
            if(css_take(&c,"circle"))img->circle=1;
            else if(css_take(&c,"ellipse"))img->circle=0;
            else if(css_take(&c,"closest-side")||css_take(&c,"contain"))img->extent=0;
            else if(css_take(&c,"closest-corner"))img->extent=1;
            else if(css_take(&c,"farthest-side"))img->extent=2;
            else if(css_take(&c,"farthest-corner")||css_take(&c,"cover"))img->extent=3;
            else if(!img->sized&&css_read_len(&c,e,&img->rx)){img->sized=1;if(!css_read_len(&c,e,&img->ry)){img->ry=img->rx;img->circle=1;}}
            else if(css_take(&c,"at")){if(!css_read_position(&c,e,&img->x,&img->y))return 0;}
            else if(css_take(&c,"in"))space(&c,img);
            else break;
            given=1;
        }
        if(given&&!css_delim(&c,','))return 0;
        return stops(&c,e,a,img,0);
    }
    if(css_word(s,n,"conic-gradient")){
        img->type=CSS_IMG_CONIC;img->x=img->y=(css_len_t){.pct=50};double deg=0;int given=0;
        for(;;){
            if(css_take(&c,"from")){if(!angle(&c,e,&deg))return 0;img->angle=(float)deg;}
            else if(css_take(&c,"at")){if(!css_read_position(&c,e,&img->x,&img->y))return 0;}
            else if(css_take(&c,"in"))space(&c,img);
            else break;
            given=1;
        }
        if(given&&!css_delim(&c,','))return 0;
        return stops(&c,e,a,img,1);
    }
    return 0;
}
static int url_value(web_arena_t *a,const char *s,size_t n,const char *base,css_image_t *img){
    char *raw=css_dup(a,s,n);if(!raw)return 0;
    img->type=CSS_IMG_URL;
    if(!strncasecmp(raw,"data:",5)||raw[0]=='#'){img->url=raw;return 1;}
    char *full=web_url_resolve(base,raw);
    img->url=full?web_arena_strndup(a,full,strlen(full)):raw;free(full);
    return img->url!=NULL;
}
int css_read_image(css_cur_t *c,const css_env_t *e,web_arena_t *a,const char *base,css_image_t *img){
    css_tok_t t=css_next_solid(c);*img=(css_image_t){0};
    if(css_is(&t,"none")&&t.t==CSS_T_IDENT)return 1;
    if(t.t==CSS_T_URL)return url_value(a,t.s,t.n,base,img);
    if(t.t!=CSS_T_FUNC)return 0;
    css_cur_t in=css_block(c,')');
    if(css_is(&t,"url")){css_tok_t s=css_next_solid(&in);return s.t==CSS_T_STRING&&url_value(a,s.s,s.n,base,img);}
    if(css_is(&t,"image-set")||css_is(&t,"-webkit-image-set")){ /* the first one */
        css_cur_t k=in;css_tok_t s=css_next_solid(&k);
        if(s.t==CSS_T_STRING)return url_value(a,s.s,s.n,base,img);
        return css_read_image(&in,e,a,base,img);
    }
    return gradient(&t,in,e,a,img);
}
static int images(css_cur_t *c,const css_env_t *e,web_arena_t *a,const char *base,const void **out){
    const css_image_list_t *head=NULL,**tail=&head;
    do{css_image_list_t *n=APPEND(css_image_list_t,tail,a);if(!css_read_image(c,e,a,base,&n->image))return 0;}while(css_delim(c,','));
    *out=head->next||head->image.type?head:NULL;return 1;
}
/* ---- shadows, filters, transforms ---- */
static int shadow(css_cur_t *c,const css_env_t *e,css_shadow_t *s){
    int color=0,lens=0;s->color=e->current;
    for(;;){
        if(css_take(c,"inset")){s->inset=1;continue;}
        css_len_t v[4];int n=0;
        if(!lens){
            while(n<4&&css_read_len(c,e,&v[n]))n++;
            if(n){if(n<2)return 0;s->x=css_len(&v[0],0);s->y=css_len(&v[1],0);s->blur=n>2?css_len(&v[2],0):0;s->spread=n>3?css_len(&v[3],0):0;if(s->blur<0)return 0;lens=1;continue;}
        }
        if(!color&&css_read_color(c,e,&s->color,NULL)){color=1;continue;}
        return lens;
    }
}
static int shadows(css_cur_t *c,const css_env_t *e,web_arena_t *a,const void **out){
    *out=NULL;if(css_take(c,"none"))return 1;
    const css_shadow_t *head=NULL,**tail=&head;
    do{css_shadow_t *n=APPEND(css_shadow_t,tail,a);if(!shadow(c,e,n))return 0;}while(css_delim(c,','));
    *out=head;return 1;
}
static int border_image(css_cur_t *c,const css_env_t *e,web_arena_t *a,const char *base,const void **out){
    *out=NULL;if(css_take(c,"none")&&css_end(*c))return 1;
    css_border_image_t *b=WEB_NEW(a,css_border_image_t);if(!b)return 0;
    for(int i=0;i<4;i++){b->slice[i]=100;b->width[i].px=1;}
    b->slice_pct=b->width_n=b->outset_n=15;int image=0,sliced=0,rep=0;
    static const char *const words[]={"stretch","repeat","round","space"};
    while(!css_end(*c)){
        int w=-1;for(int i=0;i<4&&w<0;i++)if(css_take(c,words[i]))w=i;
        if(w>=0){if(rep==2)return 0;b->repeat[rep++]=(uint8_t)w;if(rep==1)b->repeat[1]=(uint8_t)w;continue;}
        if(css_take(c,"fill")){b->fill=1;continue;}
        css_cur_t back=*c;int kind,n=0;css_value_t v;
        if(!sliced&&css_read_number(c,e,&kind,&v)){
            *c=back;sliced=1;b->slice_pct=0;
            while(n<4){back=*c;if(!css_read_number(c,e,&kind,&v)||(kind!=0&&(kind!=1||v.unit!=20))){*c=back;if(css_take(c,"fill")){b->fill=1;continue;}break;}b->slice[n]=(float)v.n*(kind==1&&v.n<1&&0?100:1);b->slice_pct|=(uint8_t)((kind==1)<<n);n++;}
            if(!n)return 0;
#define SPREAD(x) do{if(n<2)x[1]=x[0];if(n<3)x[2]=x[0];if(n<4)x[3]=x[1];}while(0)
#define BITS(m) do{if(n<2)m|=(uint8_t)((m&1)<<1);if(n<3)m|=(uint8_t)((m&1)<<2);if(n<4)m|=(uint8_t)((m&2)<<2);}while(0)
            SPREAD(b->slice);BITS(b->slice_pct);
            for(int part=0;part<2&&css_delim(c,'/');part++){
                css_len_t *q=part?b->outset:b->width;uint8_t m=0;n=0;
                while(n<4){
                    back=*c;if(!part&&css_take(c,"auto")){q[n]=(css_len_t){.px=1};m|=(uint8_t)(1<<n++);continue;}
                    if(!css_read_number(c,e,&kind,&v)||kind>1){*c=back;break;}
                    if(kind==0){q[n]=(css_len_t){.px=(float)v.n};m|=(uint8_t)(1<<n);}else q[n]=css_compute_len(&v,e);
                    n++;
                }
                if(!n){if(part)return 0;continue;} /* slice / / outset */
                SPREAD(q);BITS(m);if(part)b->outset_n=m;else b->width_n=m;
            }
#undef SPREAD
#undef BITS
            continue;
        }
        *c=back;if(image||!css_read_image(c,e,a,base,&b->image))return 0;
        image=1;
    }
    if(b->image.type)*out=b;
    return 1;
}
static int filters(css_cur_t *c,const css_env_t *e,web_arena_t *a,const void **out){
    *out=NULL;if(css_take(c,"none"))return 1;
    static const char *const words[]={"blur","brightness","contrast","grayscale","invert","opacity","saturate","sepia","hue-rotate","drop-shadow"};
    const css_filter_t *head=NULL,**tail=&head;
    while(!css_end(*c)){
        css_tok_t t=css_next_solid(c);
        if(t.t==CSS_T_URL){css_filter_t *n=APPEND(css_filter_t,tail,a);n->fn=CSS_F_URL;n->url=css_dup(a,t.s,t.n);continue;}
        if(t.t!=CSS_T_FUNC)return 0;
        css_cur_t in=css_block(c,')');
        if(css_is(&t,"url")){css_tok_t u=css_next_solid(&in);css_filter_t *n=APPEND(css_filter_t,tail,a);n->fn=CSS_F_URL;n->url=css_dup(a,u.s,u.n);continue;}
        unsigned k=0;while(k<10&&!css_is(&t,words[k]))k++;
        if(k==10)return 0;
        css_filter_t *n=APPEND(css_filter_t,tail,a);n->fn=(uint8_t)k;double v=k==CSS_F_BLUR||k==CSS_F_HUE?0:1;
        if(k==CSS_F_BLUR){css_len_t l={0};if(!css_end(in)&&!css_read_len(&in,e,&l))return 0;v=css_len(&l,0);}
        else if(k==CSS_F_SHADOW){if(!shadow(&in,e,&n->shadow))return 0;}
        else if(k==CSS_F_HUE){if(!css_end(in)&&!angle(&in,e,&v))return 0;}
        else if(!css_end(in)&&!plain_number(&in,e,&v))return 0;
        n->v=(float)v;if(!css_end(in))return 0;
    }
    *out=head;return head!=NULL;
}
void css_mat_one(double m[16]){for(int i=0;i<16;i++)m[i]=i%5==0;}
void css_mat_mul(double o[16],const double a[16],const double b[16]){
    double r[16];for(int c=0;c<4;c++)for(int i=0;i<4;i++)r[c*4+i]=a[i]*b[c*4]+a[4+i]*b[c*4+1]+a[8+i]*b[c*4+2]+a[12+i]*b[c*4+3];
    memcpy(o,r,sizeof(r));
}
int css_mat_flat(const double m[16]){return m[2]==0&&m[3]==0&&m[6]==0&&m[7]==0&&m[8]==0&&m[9]==0&&m[10]==1&&m[11]==0&&m[14]==0&&m[15]==1;}
void css_transform_apply(double m[16],const css_transform_t *t,float w,float h){
    for(;t;t=t->next){
        if(t->fn!=CSS_TF_TRANSLATE){css_mat_mul(m,m,t->m);continue;}
        double k[16];css_mat_one(k);k[12]=css_len(&t->x,w);k[13]=css_len(&t->y,h);k[14]=t->z;css_mat_mul(m,m,k);
    }
}
static css_transform_t *matrix(css_transform_t *n,double a,double b,double c,double d,double x,double y){
    css_mat_one(n->m);n->fn=CSS_TF_MATRIX;n->m[0]=a;n->m[1]=b;n->m[4]=c;n->m[5]=d;n->m[12]=x;n->m[13]=y;return n;
}
void css_transform_make(css_transform_t *n){ /* m from the angles or the distance */
    if(n->fn==CSS_TF_PERSPECTIVE){css_mat_one(n->m);if(n->z>0)n->m[11]=-1/(n->z<1?1:n->z);return;}
    double r=n->turn[0]*M_PI/180,c=cos(r),s=sin(r);int fn=n->fn;
    if(fn==CSS_TF_ROTATE){
        double x=n->axis==1,y=n->axis==2,z=n->axis==0;if(n->axis==3){x=n->v[0];y=n->v[1];z=n->v[2];double l=sqrt(x*x+y*y+z*z);if(l>0){x/=l;y/=l;z/=l;}else{c=1;s=0;}}
        double k=1-c,m[16]={x*x*k+c,x*y*k+z*s,x*z*k-y*s,0,x*y*k-z*s,y*y*k+c,y*z*k+x*s,0,x*z*k+y*s,y*z*k-x*s,z*z*k+c,0,0,0,0,1};memcpy(n->m,m,sizeof(m));
    }else if(fn==CSS_TF_SKEW)matrix(n,1,tan(n->turn[1]*M_PI/180),tan(r),1,0,0);
    n->fn=(uint8_t)fn;
}
static void turned(css_transform_t *n,int axis,double degrees){n->fn=CSS_TF_ROTATE;n->axis=(uint8_t)axis;n->turn[0]=degrees;css_transform_make(n);}
static void skewed(css_transform_t *n,double x,double y){n->fn=CSS_TF_SKEW;n->turn[0]=x;n->turn[1]=y;css_transform_make(n);}
static void scaled(css_transform_t *n,double x,double y,double z){matrix(n,x,0,0,y,0,0);n->m[10]=z;n->fn=CSS_TF_SCALE;}
static int transforms(css_cur_t *c,const css_env_t *e,web_arena_t *a,const void **out){
    *out=NULL;if(css_take(c,"none"))return 1;
    const css_transform_t *head=NULL,**tail=&head;
    while(!css_end(*c)){
        css_tok_t t=css_next_solid(c);if(t.t!=CSS_T_FUNC)return 0;
        css_cur_t in=css_block(c,')');css_transform_t *n=APPEND(css_transform_t,tail,a);
        double v[16]={0};unsigned k=0;css_len_t l[3]={{0}};
        if(css_is(&t,"translate")||css_is(&t,"translatex")||css_is(&t,"translatey")||css_is(&t,"translate3d")||css_is(&t,"translatez")){
            while(k<3&&css_read_len(&in,e,&l[k])){k++;if(!css_delim(&in,','))break;}
            if(!k||!css_end(in))return 0;
            n->fn=CSS_TF_TRANSLATE;
            if(css_is(&t,"translatey"))n->y=l[0];else if(css_is(&t,"translatez"))n->z=css_len(&l[0],0);else{n->x=l[0];if(k>1)n->y=l[1];n->z=css_len(&l[2],0);}
            continue;
        }
        if(css_is(&t,"rotate")||css_is(&t,"rotatez")||css_is(&t,"rotatex")||css_is(&t,"rotatey")||css_is(&t,"skew")||css_is(&t,"skewx")||css_is(&t,"skewy")){
            while(k<2&&angle(&in,e,&v[k])){k++;if(!css_delim(&in,','))break;}
            if(!k||!css_end(in))return 0;
            if(css_is(&t,"rotate")||css_is(&t,"rotatez"))turned(n,0,v[0]);
            else if(css_is(&t,"rotatex"))turned(n,1,v[0]);
            else if(css_is(&t,"rotatey"))turned(n,2,v[0]);
            else if(css_is(&t,"skewy"))skewed(n,0,v[0]);
            else skewed(n,v[0],v[1]);
            continue;
        }
        if(css_is(&t,"rotate3d")){
            for(k=0;k<3;k++)if(!plain_number(&in,e,&n->v[k])||!css_delim(&in,','))return 0;
            if(!angle(&in,e,&v[3]))return 0;
            turned(n,3,v[3]);continue;
        }
        if(css_is(&t,"perspective")){if(!css_take(&in,"none")){if(!css_read_len(&in,e,&l[0])||css_len(&l[0],0)<0)return 0;n->z=css_len(&l[0],0);if(n->z<1)n->z=1;}n->fn=CSS_TF_PERSPECTIVE;css_transform_make(n);continue;}
        while(k<16&&plain_number(&in,e,&v[k])){k++;if(!css_delim(&in,','))break;}
        if(!k||!css_end(in))return 0;
        if(css_is(&t,"scale")&&k<=2)scaled(n,v[0],k>1?v[1]:v[0],1);
        else if(css_is(&t,"scalex")&&k==1)scaled(n,v[0],1,1);
        else if(css_is(&t,"scaley")&&k==1)scaled(n,1,v[0],1);
        else if(css_is(&t,"scalez")&&k==1)scaled(n,1,1,v[0]);
        else if(css_is(&t,"scale3d")&&k==3)scaled(n,v[0],v[1],v[2]);
        else if(css_is(&t,"matrix")&&k==6)matrix(n,v[0],v[1],v[2],v[3],v[4],v[5]);
        else if(css_is(&t,"matrix3d")&&k==16)memcpy(n->m,v,sizeof(v));
        else return 0;
    }
    *out=head;return head!=NULL;
}
/* The translate, rotate and scale properties. */
static int transform_part(css_cur_t *c,const css_env_t *e,web_arena_t *a,int type,const void **out){
    *out=NULL;if(css_take(c,"none"))return 1;
    css_transform_t *n=WEB_NEW(a,css_transform_t);if(!n)return 0;
    double v[3]={0};unsigned k=0;
    if(type==CSS_TYPE_TRANSLATE){css_len_t z={0};n->fn=CSS_TF_TRANSLATE;if(!css_read_len(c,e,&n->x))return 0;if(css_read_len(c,e,&n->y)&&css_read_len(c,e,&z))n->z=css_len(&z,0);}
    else if(type==CSS_TYPE_ROTATE){ /* the axis stands before or after the angle */
        int axis=-1,done=0;for(int i=0;i<3;i++){
            if(axis<0&&css_take(c,"x"))axis=1;else if(axis<0&&css_take(c,"y"))axis=2;else if(axis<0&&css_take(c,"z"))axis=0;
            else if(!done&&angle(c,e,&v[0]))done=1;
            else if(axis<0&&plain_number(c,e,&n->v[0])&&plain_number(c,e,&n->v[1])&&plain_number(c,e,&n->v[2]))axis=3;
            else break;
        }
        if(!done)return 0;
        turned(n,axis<0?0:axis,v[0]);
    }else{while(k<3&&plain_number(c,e,&v[k]))k++;if(!k)return 0;scaled(n,v[0],k>1?v[1]:v[0],k>2?v[2]:1);}
    *out=n;return 1;
}
/* ---- grid ---- */
static int breadth(css_cur_t *c,const css_env_t *e,css_breadth_t *b){
    css_cur_t back=*c;int kind;css_value_t v;*b=(css_breadth_t){0};
    if(css_take(c,"auto")){b->t=CSS_TRACK_AUTO;return 1;}
    if(css_take(c,"min-content")){b->t=CSS_TRACK_MIN;return 1;}
    if(css_take(c,"max-content")){b->t=CSS_TRACK_MAX;return 1;}
    if(css_read_number(c,e,&kind,&v)){
        if(kind==4&&v.n>=0){b->t=CSS_TRACK_FR;b->fr=(float)v.n;return 1;}
        if(kind==1){b->len=css_compute_len(&v,e);return 1;}
        if(kind==0&&v.n==0)return 1;
    }
    *c=back;return 0;
}
static int track(css_cur_t *c,const css_env_t *e,css_track_t *t){
    css_cur_t back=*c,k=*c;css_tok_t f=css_next_solid(&k);
    if(css_is(&f,"minmax")&&f.t==CSS_T_FUNC){
        css_cur_t in=css_block(&k,')');
        if(!breadth(&in,e,&t->min)||!css_delim(&in,',')||!breadth(&in,e,&t->max)||!css_end(in)||t->min.t==CSS_TRACK_FR)return 0;
        *c=k;return 1;
    }
    if(css_is(&f,"fit-content")&&f.t==CSS_T_FUNC){
        css_cur_t in=css_block(&k,')');t->min=(css_breadth_t){.t=CSS_TRACK_AUTO};t->max=(css_breadth_t){.t=CSS_TRACK_FIT};
        if(!css_read_len(&in,e,&t->max.len))return 0;
        *c=k;return 1;
    }
    if(!breadth(c,e,&t->max)){*c=back;return 0;}
    t->min=t->max;if(t->min.t==CSS_TRACK_FR)t->min=(css_breadth_t){.t=CSS_TRACK_AUTO};
    return 1;
}
typedef struct {css_track_t t[1000];unsigned n;const css_line_name_t *names,**tail;} tracks_t;
static int line_names(css_cur_t *c,web_arena_t *a,tracks_t *l){
    while(css_delim(c,'[')){
        css_cur_t in=css_block(c,']');css_tok_t t;
        while((t=css_next_solid(&in)).t==CSS_T_IDENT){css_line_name_t *n=APPEND(css_line_name_t,l->tail,a);n->name=css_dup(a,t.s,t.n);n->line=(int)l->n;}
        if(t.t!=CSS_T_END)return 0;
    }
    return 1;
}
static int tracks(css_cur_t *c,const css_env_t *e,web_arena_t *a,const void **out){
    *out=NULL;if(css_take(c,"none")||css_take(c,"masonry"))return 1;
    css_tracks_t *r=WEB_NEW(a,css_tracks_t);tracks_t *l=malloc(sizeof(*l));int ok=0;
    if(!r||!l)goto done;
    l->n=0;l->names=NULL;l->tail=&l->names;
    if(css_take(c,"subgrid")){r->subgrid=1;ok=line_names(c,a,l);*out=r;goto done;}
    for(;;){
        if(!line_names(c,a,l))goto done;
        if(css_end(*c))break;
        css_cur_t k=*c;css_tok_t f=css_next_solid(&k);
        if(f.t==CSS_T_FUNC&&css_is(&f,"repeat")){
            css_cur_t in=css_block(&k,')');*c=k;int count=1,kind;css_value_t v;
            if(css_take(&in,"auto-fill"))r->auto_repeat=1;
            else if(css_take(&in,"auto-fit"))r->auto_repeat=2;
            else if(css_read_number(&in,e,&kind,&v)&&kind==0&&v.n>=1)count=v.n>1000?1000:(int)v.n;
            else goto done;
            if(!css_delim(&in,','))goto done;
            int fill=r->auto_repeat&&!r->repeat_n;unsigned first=l->n;css_cur_t body=in;
            for(int i=0;i<count;i++){
                in=body;
                for(;;){
                    if(!line_names(&in,a,l))goto done;
                    if(css_end(in))break;
                    if(l->n>=1000)goto cut;
                    l->t[l->n]=(css_track_t){0};if(!track(&in,e,&l->t[l->n]))goto done;
                    l->n++;
                }
            }
        cut:if(fill){r->repeat_at=first;r->repeat_n=l->n-first;if(!r->repeat_n)goto done;}
            continue;
        }
        if(l->n>=1000)goto done;
        l->t[l->n]=(css_track_t){0};if(!track(c,e,&l->t[l->n]))goto done;
        l->n++;
    }
    if(!l->n)goto done;
    r->count=l->n;r->names=l->names;r->tracks=WEB_NEW_N(a,css_track_t,l->n);if(!r->tracks)goto done;
    memcpy(r->tracks,l->t,l->n*sizeof(*l->t));*out=r;ok=1;
done:free(l);return ok;
}
static int areas(css_cur_t *c,web_arena_t *a,const void **out){
    *out=NULL;if(css_take(c,"none"))return 1;
    css_areas_t *r=WEB_NEW(a,css_areas_t);const char **cells=WEB_NEW_N(a,const char *,1024);unsigned n=0;
    if(!r||!cells)return 0;
    while(!css_end(*c)){
        css_tok_t t=css_next_solid(c);if(t.t!=CSS_T_STRING)return 0;
        unsigned cols=0;
        for(size_t i=0;i<t.n;){
            while(i<t.n&&(t.s[i]==' '||t.s[i]=='\t'||t.s[i]=='\n'))i++;
            size_t at=i;int dots=i<t.n&&t.s[i]=='.';while(i<t.n&&t.s[i]!=' '&&t.s[i]!='\t'&&t.s[i]!='\n'&&(t.s[i]=='.')==dots)i++;
            if(i==at)break;
            if(n==1024)return 0;
            cells[n++]=t.s[at]=='.'?NULL:web_arena_strndup(a,t.s+at,i-at);cols++;
        }
        if(!cols||(r->rows&&cols!=r->cols))return 0;
        r->cols=cols;r->rows++;
    }
    r->cells=cells;*out=r;return r->rows>0;
}
static int grid_line(css_cur_t *c,web_arena_t *a,css_grid_line_t *g){
    *g=(css_grid_line_t){0};if(css_take(c,"auto"))return 1;
    int span=0,any=0,number=0;
    for(;;){
        css_cur_t k=*c;css_tok_t t=css_next_solid(&k);
        if(t.t==CSS_T_IDENT&&css_is(&t,"span"))span=1;
        else if(t.t==CSS_T_NUM&&t.integer&&t.v!=0){number=(int)t.v;if(number>10000||number<-10000)return 0;}
        else if(t.t==CSS_T_IDENT)g->name=css_dup(a,t.s,t.n);
        else break;
        any=1;*c=k;
    }
    if(!any)return 0;
    if(span){if(number<0)return 0;g->span=number?number:1;}else g->line=number;
    return 1;
}
/* ---- content, counters, clips, timing ---- */
static int counter_list(css_cur_t *c,web_arena_t *a,int initial,const void **out){
    *out=NULL;if(css_take(c,"none"))return 1;
    const css_counter_t *head=NULL,**tail=&head;
    while(!css_end(*c)){
        css_tok_t t=css_next_solid(c);if(t.t!=CSS_T_IDENT)return 0;
        css_counter_t *n=APPEND(css_counter_t,tail,a);n->name=css_dup(a,t.s,t.n);n->value=initial;
        css_cur_t k=*c;t=css_next_solid(&k);if(t.t==CSS_T_NUM&&t.integer){n->value=(int)t.v;*c=k;}
    }
    *out=head;return head!=NULL;
}
static int content(css_cur_t *c,web_arena_t *a,const char *base,const char *list_words,const void **out){
    const css_content_t *head=NULL,**tail=&head;
    while(!css_end(*c)){
        css_cur_t k=*c;css_tok_t t=css_next_solid(c);
        if(t.t==CSS_T_DELIM&&t.c=='/')break; /* alternative text */
        css_content_t *n=APPEND(css_content_t,tail,a);
        if(t.t==CSS_T_STRING){n->type=CSS_CONTENT_STRING;n->text=css_dup(a,t.s,t.n);}
        else if(css_is(&t,"open-quote"))n->type=CSS_CONTENT_OPEN_QUOTE;
        else if(css_is(&t,"close-quote"))n->type=CSS_CONTENT_CLOSE_QUOTE;
        else if(css_is(&t,"no-open-quote")||css_is(&t,"no-close-quote"))n->text="";
        else if(t.t==CSS_T_URL||css_is(&t,"url")||css_is(&t,"image-set")||css_is(&t,"linear-gradient")){
            css_image_t img;css_env_t e={.em=16,.rem=16};if(!css_read_image(&k,&e,a,base,&img))return 0;
            *c=k;n->type=CSS_CONTENT_URL;n->text=img.url?img.url:"";
        }else if(t.t==CSS_T_FUNC){
            css_cur_t in=css_block(c,')');css_tok_t name=css_next_solid(&in);if(name.t!=CSS_T_IDENT)return 0;
            n->text=css_dup(a,name.s,name.n);n->style=CSS_LIST_DECIMAL;
            if(css_is(&t,"attr"))n->type=CSS_CONTENT_ATTR;
            else if(css_is(&t,"counter")||css_is(&t,"counters")){
                n->type=CSS_CONTENT_COUNTER;
                if(css_is(&t,"counters")){if(!css_delim(&in,','))return 0;css_tok_t s=css_next_solid(&in);if(s.t!=CSS_T_STRING)return 0;n->separator=css_dup(a,s.s,s.n);}
                if(css_delim(&in,',')){css_tok_t s=css_next_solid(&in);int w=css_keyword(&s,list_words);if(w>=0)n->style=(uint8_t)w;}
            }else return 0;
        }else return 0;
    }
    *out=head;return head!=NULL;
}
static int shape_box(css_cur_t *c,css_clip_t *r){
    static const struct {const char *name;int box;} boxes[]={{"margin-box",CSS_BOX_MARGIN},{"border-box",CSS_BOX_BORDER},{"padding-box",CSS_BOX_PADDING},{"content-box",CSS_BOX_CONTENT},{"fill-box",CSS_BOX_CONTENT},{"stroke-box",CSS_BOX_BORDER},{"view-box",CSS_BOX_BORDER}};
    for(size_t i=0;i<sizeof(boxes)/sizeof(*boxes);i++)if(css_take(c,boxes[i].name)){r->box=(uint8_t)boxes[i].box;return 1;}
    return 0;
}
static int shape(css_cur_t *c,const css_env_t *e,web_arena_t *a,css_clip_t *r){
    css_skip_ws(c);css_cur_t at=*c;css_tok_t t=css_next_solid(c);
    if(t.t==CSS_T_URL){r->type=7;r->text=css_dup(a,at.p,(size_t)(c->p-at.p));return 1;}
    if(t.t!=CSS_T_FUNC)return 0;
    css_cur_t in=css_block(c,')');
    if(css_is(&t,"url")){r->type=7;r->text=css_dup(a,at.p,(size_t)(c->p-at.p));return 1;}
    if(css_is(&t,"path")){if(css_take(&in,"evenodd")||css_take(&in,"nonzero"))css_delim(&in,',');t=css_next_solid(&in);if(t.t!=CSS_T_STRING)return 0;r->type=6;r->text=css_dup(a,t.s,t.n);return 1;}
    if(css_is(&t,"inset")||css_is(&t,"rect")||css_is(&t,"xywh")){
        int n=0,plain=css_is(&t,"inset");r->type=1;
        while(n<4){if(!plain&&css_take(&in,"auto"))r->v[n]=(css_len_t){.pct=n==1||n==2?100:0};else if(!css_read_len(&in,e,&r->v[n]))break;n++;}
        if(!n||(!plain&&n<4))return 0;
        #define REST(at,n) do{if(n<2)r->v[at+1]=r->v[at];if(n<3)r->v[at+2]=r->v[at];if(n<4)r->v[at+3]=r->v[at+1];}while(0)
        REST(0,n);
        if(css_take(&in,"round")){for(n=0;n<4&&css_read_len(&in,e,&r->v[4+n]);)n++;if(!n)return 0;REST(4,n);r->round=1;}
        #undef REST
        #define FROM_END(l) l=(css_len_t){.px=-l.px,.pct=100-l.pct}
        if(!plain){ /* rect() counts from the top left corner, xywh() has a size */
            if(css_is(&t,"xywh")){css_len_t x=r->v[0],y=r->v[1],w=r->v[2],h=r->v[3];r->v[0]=y;r->v[3]=x;r->v[1]=(css_len_t){.px=x.px+w.px,.pct=x.pct+w.pct};r->v[2]=(css_len_t){.px=y.px+h.px,.pct=y.pct+h.pct};}
            FROM_END(r->v[1]);FROM_END(r->v[2]);
        }
        return 1;
    }
    if(css_is(&t,"circle")||css_is(&t,"ellipse")){
        r->type=css_is(&t,"circle")?2:3;r->v[2]=r->v[3]=(css_len_t){.pct=50};
        for(int i=0;i<r->type-1;i++)if(css_take(&in,"closest-side")||css_take(&in,"farthest-side")||!css_read_len(&in,e,&r->v[i]))r->v[i].t=CSS_AUTO;
        if(!css_take(&in,"at"))return css_end(in);
        r->at=1;return css_read_position(&in,e,&r->v[2],&r->v[3]);
    }
    if(css_is(&t,"polygon")){
        r->type=4;if(css_take(&in,"evenodd")||css_take(&in,"nonzero"))css_delim(&in,',');
        r->points=WEB_NEW_N(a,css_len_t,512);if(!r->points)return 0;
        do{if(r->count==256||!css_read_len(&in,e,&r->points[r->count*2])||!css_read_len(&in,e,&r->points[r->count*2+1]))return 0;r->count++;}while(css_delim(&in,','));
        return 1;
    }
    return 0;
}
static int clip_path(css_cur_t *c,const css_env_t *e,web_arena_t *a,const void **out){
    *out=NULL;if(css_take(c,"none"))return 1;
    css_clip_t *r=WEB_NEW(a,css_clip_t);if(!r)return 0;
    int box=shape_box(c,r),any=0;if(!css_end(*c)){if(!shape(c,e,a,r))return 0;any=1;}
    if(!box)box=shape_box(c,r);
    *out=r;return box||any;
}
static int old_clip(css_cur_t *c,const css_env_t *e,web_arena_t *a,const void **out){
    *out=NULL;if(css_take(c,"auto"))return 1;
    css_tok_t t=css_next_solid(c);if(t.t!=CSS_T_FUNC||!css_is(&t,"rect"))return 0;
    css_cur_t in=css_block(c,')');css_clip_t *r=WEB_NEW(a,css_clip_t);if(!r)return 0;
    r->type=5;
    for(int i=0;i<4;i++){if(css_take(&in,"auto"))r->v[i].t=CSS_AUTO;else if(!css_read_len(&in,e,&r->v[i]))return 0;css_delim(&in,',');}
    *out=r;return 1;
}
int css_read_timing(css_cur_t *c,css_timing_t *t){
    static const struct {const char *name;css_timing_t t;} words[]={{"ease",{0,0.25,0.1,0.25,1}},{"linear",{0,0,0,1,1}},{"ease-in",{0,0.42,0,1,1}},{"ease-out",{0,0,0,0.58,1}},{"ease-in-out",{0,0.42,0,0.58,1}},{"step-start",{1,1,1,0,0}},{"step-end",{1,1,0,0,0}}};
    css_cur_t back=*c;css_tok_t k=css_next_solid(c);
    for(size_t i=0;k.t==CSS_T_IDENT&&i<sizeof(words)/sizeof(*words);i++)if(css_is(&k,words[i].name)){*t=words[i].t;return 1;}
    if(k.t==CSS_T_FUNC){
        css_cur_t in=css_block(c,')');double v[4];static const css_env_t e={.em=16,.rem=16};
        if(css_is(&k,"cubic-bezier")){
            for(int i=0;i<4;i++)if(!plain_number(&in,&e,&v[i])||(i<3&&!css_delim(&in,',')))return 0;
            *t=(css_timing_t){0,v[0],v[1],v[2],v[3]};return css_end(in);
        }
        if(css_is(&k,"steps")){
            if(!plain_number(&in,&e,&v[0])||v[0]<1)return 0;
            *t=(css_timing_t){1,v[0],0,0,0};
            if(css_delim(&in,',')){css_tok_t w=css_next_solid(&in);if(css_is(&w,"start")||css_is(&w,"jump-start"))t->b=1;}
            return 1;
        }
        if(css_is(&k,"linear")){*t=words[1].t;return 1;}
    }
    *c=back;return 0;
}
static int time_value(css_cur_t *c,float *out){
    css_cur_t back=*c;int kind;css_value_t v;
    if(css_read_number(c,NULL,&kind,&v)&&kind==3){*out=(float)v.n;return 1;}
    *c=back;return 0;
}
static int transitions(css_cur_t *c,web_arena_t *a,const void **out){
    *out=NULL;if(css_take(c,"none"))return 1;
    const css_anim_t *head=NULL,**tail=&head;
    do{
        css_anim_t *n=APPEND(css_anim_t,tail,a);int times=0;n->prop=-1;n->timing=(css_timing_t){0,0.25,0.1,0.25,1};
        for(;;){
            float s;css_cur_t k=*c;css_tok_t t=css_next_solid(&k);
            if(t.t==CSS_T_END||(t.t==CSS_T_DELIM&&t.c==','))break;
            if(time_value(c,&s)){if(times==0)n->duration=s;else n->delay=s;times++;continue;}
            if(css_read_timing(c,&n->timing))continue;
            if(t.t!=CSS_T_IDENT)return 0;
            *c=k;if(css_is(&t,"allow-discrete")||css_is(&t,"normal"))continue;
            if(css_is(&t,"none"))n->prop=-2;
            else if(!css_is(&t,"all")){n->prop=css_find_property(t.s,t.n);n->name=css_dup(a,t.s,t.n);if(n->prop<0)n->prop=-2;}
        }
    }while(css_delim(c,','));
    *out=head;return 1;
}
static int animations(css_cur_t *c,web_arena_t *a,const void **out){
    *out=NULL;
    const css_anim_t *head=NULL,**tail=&head;
    do{
        css_anim_t *n=APPEND(css_anim_t,tail,a);int times=0;n->count=1;n->timing=(css_timing_t){0,0.25,0.1,0.25,1};
        for(;;){
            float s;css_cur_t k=*c;css_tok_t t=css_next_solid(&k);int w;
            if(t.t==CSS_T_END||(t.t==CSS_T_DELIM&&t.c==','))break;
            if(time_value(c,&s)){if(times==0)n->duration=s;else n->delay=s;times++;continue;}
            if(css_read_timing(c,&n->timing))continue;
            if(t.t==CSS_T_NUM&&t.v>=0){n->count=(float)t.v;*c=k;continue;}
            if(t.t!=CSS_T_IDENT&&t.t!=CSS_T_STRING)return 0;
            *c=k;
            if(css_is(&t,"infinite"))n->count=-1;
            else if((w=css_keyword(&t,"normal|reverse|alternate|alternate-reverse"))>=0)n->direction=(uint8_t)w;
            else if((w=css_keyword(&t,"none|forwards|backwards|both"))>=0)n->fill=(uint8_t)w;
            else if(css_is(&t,"running")||css_is(&t,"auto"))continue;
            else if(css_is(&t,"paused"))n->paused=1;
            else n->name=css_dup(a,t.s,t.n);
        }
    }while(css_delim(c,','));
    *out=head;return 1;
}
/* ---- entry ---- */
int css_read_structure(int type,const char *words,css_cur_t *c,const css_env_t *e,web_arena_t *a,const char *base,const void **out){
    *out=NULL;
    switch(type){
    case CSS_TYPE_IMAGES:return images(c,e,a,base,out);
    case CSS_TYPE_IMAGE:{css_image_t *i=WEB_NEW(a,css_image_t);if(!i||!css_read_image(c,e,a,base,i))return 0;*out=i->type?i:NULL;return 1;}
    case CSS_TYPE_POSITIONS:return positions(c,e,a,out);
    case CSS_TYPE_BG_SIZES:return sizes(c,e,a,out);
    case CSS_TYPE_REPEATS:return repeats(c,a,out);
    case CSS_TYPE_KWS:return keywords(c,a,words,out);
    case CSS_TYPE_SHADOW:return shadows(c,e,a,out);
    case CSS_TYPE_BORDER_IMAGE:return border_image(c,e,a,base,out);
    case CSS_TYPE_FILTER:return filters(c,e,a,out);
    case CSS_TYPE_TRANSFORM:return transforms(c,e,a,out);
    case CSS_TYPE_TRANSLATE:case CSS_TYPE_ROTATE:case CSS_TYPE_SCALE:return transform_part(c,e,a,type,out);
    case CSS_TYPE_TRACKS:return tracks(c,e,a,out);
    case CSS_TYPE_AREAS:return areas(c,a,out);
    case CSS_TYPE_GRID_LINE:{css_grid_line_t *g=WEB_NEW(a,css_grid_line_t);*out=g;return g&&grid_line(c,a,g);}
    case CSS_TYPE_COUNTER:return counter_list(c,a,words&&*words=='1',out);
    case CSS_TYPE_CONTENT:return content(c,a,base,words,out);
    case CSS_TYPE_CLIP_PATH:return clip_path(c,e,a,out);
    case CSS_TYPE_CLIP:return old_clip(c,e,a,out);
    case CSS_TYPE_TRANSITION:return transitions(c,a,out);
    case CSS_TYPE_ANIMATION:return animations(c,a,out);
    case CSS_TYPE_ORIGIN:{css_pos_list_t *p=WEB_NEW(a,css_pos_list_t);css_len_t z={0};if(!p||!css_read_position(c,e,&p->x,&p->y))return 0;css_read_len(c,e,&z);p->z=css_len(&z,0);*out=p;return 1;}
    case CSS_TYPE_RADIUS:{css_pos_list_t *p=WEB_NEW(a,css_pos_list_t);if(!p||!css_read_len(c,e,&p->x))return 0;if(!css_read_len(c,e,&p->y))p->y=p->x;*out=p;return 1;}
    case CSS_TYPE_PAIR:{css_pos_list_t *p=WEB_NEW(a,css_pos_list_t);if(!p||!css_read_len(c,e,&p->x))return 0;if(!css_read_len(c,e,&p->y))p->y=p->x;*out=p;return 1;}
    default:return 0;
    }
}
