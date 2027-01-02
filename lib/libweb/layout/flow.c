/* Block layout: widths, collapsing margins, floats, and the dispatch to the
 * other kinds of layout. Interface: box.h. */
#include "box.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- floats ---- */
typedef struct {unsigned count;float margin;const float *at;} shape_t; /* corners as x y pairs */
typedef struct {float x0,x1,y0,y1;uint8_t right;const shape_t *shape;} float_t_;
struct web_floats {web_arena_t *arena;float_t_ *list;unsigned count,capacity;float last_y;};
web_floats_t *web_floats_new(web_tree_t *t){web_floats_t *f=WEB_NEW(&t->arena,web_floats_t);if(f)f->arena=&t->arena;else t->failed=1;return f;}
int web_floats_any(const web_floats_t *f){return f&&f->count>0;}
void web_floats_room(const web_floats_t *f,float y,float h,float *left,float *right){
    if(h<=0)h=0.01f;
    for(unsigned i=0;f&&i<f->count;i++){const float_t_ *k=&f->list[i];if(k->y1<=y+0.01f||k->y0>=y+h-0.005f)continue;if(k->right)*right=min_f(*right,k->x0);else *left=max_f(*left,k->x1);}
}
/* How far the shape reaches to one side between two heights. */
static int reaches(const shape_t *s,float y0,float y1,int right,float *x){
    int any=0;float best=right?INFINITY:-INFINITY,m=s->margin;
    for(unsigned i=0;i<s->count;i++){
        const float *a=&s->at[i*2],*b=&s->at[(i+1)%s->count*2];int parts=m>0?(int)min_f(hypotf(b[0]-a[0],b[1]-a[1])/2+1,64):1;
        for(int k=0;k<parts;k++){
            float t0=(float)k/(float)parts,t1=(float)(k+1)/(float)parts,ax=a[0]+(b[0]-a[0])*t0,ay=a[1]+(b[1]-a[1])*t0,bx=a[0]+(b[0]-a[0])*t1,by=a[1]+(b[1]-a[1])*t1;
            if(ay>by){float q=ax;ax=bx;bx=q;q=ay;ay=by;by=q;}
            if(by<=y0-m||ay>=y1+m)continue;
            float lo=max_f(ay,y0-m),hi=min_f(by,y1+m),h=by-ay;
            for(int q=0;q<2;q++){
                float y=q?hi:lo,x0=h>0?ax+(bx-ax)*(y-ay)/h:q?bx:ax,d=y<y0?y0-y:y>y1?y-y1:0,out=m>0?sqrtf(max_f(m*m-d*d,0)):0;
                best=right?min_f(best,x0-out):max_f(best,x0+out);any=1;
            }
        }
    }
    *x=best;return any;
}
void web_floats_lines(const web_floats_t *f,float y,float h,float *left,float *right){
    if(h<=0)h=0.01f;
    for(unsigned i=0;f&&i<f->count;i++){
        const float_t_ *k=&f->list[i];float x=k->right?k->x0:k->x1;if(k->y1<=y+0.01f||k->y0>=y+h-0.005f)continue;
        if(k->shape){if(!reaches(k->shape,y,y+h,k->right,&x))continue;x=max_f(k->x0,min_f(k->x1,x));}
        if(k->right)*right=min_f(*right,x);else *left=max_f(*left,x);
    }
}
float web_floats_next_line(const web_floats_t *f,float y){
    for(unsigned i=0;f&&i<f->count;i++)if(f->list[i].shape&&f->list[i].y0<=y+0.01f&&f->list[i].y1>y+1)return y+1;
    return web_floats_next(f,y);
}
void web_floats_shape(web_tree_t *t,web_floats_t *f,const web_box_t *b){
    const css_clip_t *c=b->style->shape_outside;if(!c||!f->count||(c->type>4))return;
    float_t_ *k=&f->list[f->count-1];float x=k->x0,y=k->y0,w=k->x1-k->x0,h=k->y1-k->y0,r[8]={0};int box=c->box?c->box:CSS_BOX_MARGIN;
    for(int i=0;i<box;i++){const float zero[4]={0},*e=i==1?b->margin:i==2?b->border:i==3?b->padding:zero;x+=e[3];y+=e[0];w-=e[1]+e[3];h-=e[0]+e[2];}
    if(w<0)w=0;
    if(h<0)h=0;
    shape_t *o=WEB_NEW(&t->arena,shape_t);float *p=WEB_NEW_N(&t->arena,float,2*(c->type==4?c->count:68));if(!o||!p){t->failed=1;return;}
    o->at=p;o->margin=css_len(&b->style->shape_margin,t->width);
    if(c->type==4){for(unsigned i=0;i<c->count;i++){p[i*2]=x+css_len(&c->points[i*2],w);p[i*2+1]=y+css_len(&c->points[i*2+1],h);}o->count=c->count;k->shape=o;return;}
    if(c->type==2||c->type==3){
        float cx=css_len(&c->v[2],w),cy=css_len(&c->v[3],h),rx,ry;
        if(c->type==2)rx=ry=c->v[0].t==CSS_AUTO?min_f(min_f(fabsf(cx),fabsf(w-cx)),min_f(fabsf(cy),fabsf(h-cy))):css_len(&c->v[0],hypotf(w,h)/1.41421356f);
        else{rx=c->v[0].t==CSS_AUTO?min_f(fabsf(cx),fabsf(w-cx)):css_len(&c->v[0],w);ry=c->v[1].t==CSS_AUTO?min_f(fabsf(cy),fabsf(h-cy)):css_len(&c->v[1],h);}
        for(int i=0;i<64;i++){float a=(float)i*6.2831853f/64;p[i*2]=x+cx+rx*cosf(a);p[i*2+1]=y+cy+ry*sinf(a);}
        o->count=64;k->shape=o;return;
    }
    if(c->type==1){
        float e[4];for(int i=0;i<4;i++)e[i]=css_len(&c->v[i],i&1?w:h);
        for(int i=0;c->round&&i<8;i++)r[i]=css_len(&c->v[4+i/2],i&1?h:w);
        x+=e[3];y+=e[0];w=max_f(w-e[1]-e[3],0);h=max_f(h-e[0]-e[2],0);
    }else for(int i=0;i<8;i++){ /* the corners of the border, moved to that box */
        float q=css_len(&b->style->radius[i/2][i&1],i&1?b->h:b->w);int side=i&1?(i<4?0:2):(i==0||i==6?3:1);
        if(box==CSS_BOX_MARGIN&&q>0)q+=b->margin[side];
        if(box>=CSS_BOX_PADDING)q-=b->border[side];
        if(box==CSS_BOX_CONTENT)q-=b->padding[side];
        r[i]=max_f(q,0);
    }
    float fit=1;for(int i=0;i<4;i++){float all=i&1?h:w,sum=i==0?r[0]+r[2]:i==1?r[3]+r[5]:i==2?r[4]+r[6]:r[1]+r[7];if(sum>all)fit=min_f(fit,all/sum);}
    for(int i=0;i<68;i++){ /* 17 points for each corner */
        int q=i/17;float rx=r[q*2]*fit,ry=r[q*2+1]*fit,a=((float)q-2+(float)(i%17)/16)*1.5707963f;
        float cx=q==0||q==3?x+rx:x+w-rx,cy=q<2?y+ry:y+h-ry;p[i*2]=cx+rx*cosf(a);p[i*2+1]=cy+ry*sinf(a);
    }
    o->count=68;k->shape=o;
}
float web_floats_next(const web_floats_t *f,float y){
    float best=INFINITY;for(unsigned i=0;f&&i<f->count;i++)if(f->list[i].y1>y+0.01f&&f->list[i].y1<best)best=f->list[i].y1;
    return best==INFINITY?y:best;
}
float web_floats_clear(const web_floats_t *f,int clear,float y){
    for(unsigned i=0;f&&i<f->count;i++)if((f->list[i].right?clear&2:clear&1)&&f->list[i].y1>y)y=f->list[i].y1;
    return y;
}
float web_floats_bottom(const web_floats_t *f){float y=-INFINITY;for(unsigned i=0;f&&i<f->count;i++)y=max_f(y,f->list[i].y1);return y;}
float web_floats_place(web_floats_t *f,int right,float y,float w,float h,float left,float end,float *x){
    y=max_f(y,f->last_y);
    for(unsigned turn=0;turn<=f->count;turn++){
        float l=left,r=end;web_floats_room(f,y,h>0?h:1,&l,&r);
        if(w<=r-l+0.02f||(l<=left&&r>=end)){*x=right?r-w:l;break;}
        float next=INFINITY;for(unsigned i=0;i<f->count;i++)if(f->list[i].y1>y+0.01f)next=min_f(next,f->list[i].y1);
        if(next==INFINITY){*x=right?end-w:left;break;}
        y=next;
    }
    if(f->count==f->capacity){unsigned n=f->capacity?f->capacity*2:8;float_t_ *k=WEB_NEW_N(f->arena,float_t_,n);if(!k)return y;if(f->count)memcpy(k,f->list,f->count*sizeof(*k));f->list=k;f->capacity=n;}
    f->list[f->count++]=(float_t_){*x,*x+w,y,y+max_f(h,0),(uint8_t)right,NULL};f->last_y=y;return y;
}
/* ---- sizes ---- */
void web_edges(web_box_t *b,float base){
    const css_style_t *s=b->style;if(base<0)base=0;
    for(int i=0;i<4;i++){
        b->margin[i]=web_grid(css_len(&s->margin[i],base));b->padding[i]=web_grid(max_f(css_len(&s->padding[i],base),0));
        if(!b->collapsed_borders)b->border[i]=s->border_width[i];
    }
    if(b->inner==BOX_TABLE&&s->border_collapse)for(int i=0;i<4;i++)b->padding[i]=0;
    if(b->no_start)b->margin[3]=b->padding[3]=b->border[3]=0;
    if(b->no_end)b->margin[1]=b->padding[1]=b->border[1]=0;
    if(b->inner==BOX_ROW||b->inner==BOX_GROUP||b->inner==BOX_COLUMN||b->inner==BOX_COLUMN_GROUP)for(int i=0;i<4;i++)b->margin[i]=b->padding[i]=b->border[i]=0;
    else if(b->inner==BOX_CELL)for(int i=0;i<4;i++)b->margin[i]=0;
}
float web_size(web_tree_t *t,web_box_t *b,const css_len_t *l,float base,int vertical){
    if(css_is_len(l)){
        if(css_has_pct(l)&&base<0)return -1;
        float v=web_grid(max_f(css_len(l,base),0)),pad=vertical?box_vpad(b):box_hpad(b);
        return b->style->box_sizing?max_f(v,pad):v+pad;
    }
    if(vertical||l->t<CSS_MIN_CONTENT||l->t>CSS_FIT_CONTENT)return -1;
    float min,max;web_intrinsic(t,b,&min,&max);
    if(l->t==CSS_MIN_CONTENT)return b->min_w;
    if(l->t==CSS_MAX_CONTENT||base<0)return b->max_w;
    return max_f(b->min_w,min_f(b->max_w,base-b->margin[1]-b->margin[3]));
}
float web_clamp_w(web_tree_t *t,web_box_t *b,float w,float base){
    float max=web_size(t,b,&b->style->max_width,base,0),min=web_size(t,b,&b->style->min_width,base,0);
    if(max>=0&&w>max)w=max;
    return w<min?min:w;
}
float web_clamp_h(web_tree_t *t,web_box_t *b,float h,float base){
    float max=web_size(t,b,&b->style->max_height,base,1),min=web_size(t,b,&b->style->min_height,base,1);
    if(max>=0&&h>max)h=max;
    return h<min?min:h;
}
float web_shrink_width(web_tree_t *t,web_box_t *b,float avail){
    float min,max;web_intrinsic(t,b,&min,&max);return max_f(b->min_w,min_f(b->max_w,avail-b->margin[1]-b->margin[3]));
}
static void control_size(web_tree_t *t,web_box_t *b,float *w,float *h){ /* of the content box */
    float a,d,line,x;const css_style_t *s=b->style;t->host->metrics(t->host->ctx,s,&a,&d,&line,&x);float lh=css_line_height(s);if(lh>0&&b->control==CONTROL_TEXTAREA)line=lh;
    float avg=0,widest=0;if(b->control==CONTROL_TEXT||b->control==CONTROL_TEXTAREA)t->host->letters(t->host->ctx,s,&avg,&widest);size_t k;const char *v;
    switch(b->control){
    case CONTROL_TEXT:{int n=20;v=css_attr(b->node,"size",&k);if(v&&atoi(v)>0)n=atoi(v);*w=ceilf(avg*(float)(n-1)+widest); *h=ceilf(max_f(line,lh));break;}
    case CONTROL_DATE:{
        float room=0;const char *q=b->text?b->text:"",*e;for(;*q;q=e+(*e!=0)){e=strchrnul(q,1);if(e>q)room+=web_text_width(t,s,q,(size_t)(e-q));room+=*e!=0;}
        *w=room+web_date_button(b->node,s);*h=max_f(line,s->font_size*(web_date_kind(b->node)==WEB_DATE_TIME?1.5f:1.3f));break;
    }
    case CONTROL_TEXTAREA:{
        int cols=20,rows=2;v=css_attr(b->node,"cols",&k);if(v&&atoi(v)>0)cols=atoi(v);
        v=css_attr(b->node,"rows",&k);if(v&&atoi(v)>0)rows=atoi(v);
        *w=ceilf(avg*(float)cols)+15;*h=line*(float)rows;break; /* room for a scrollbar */
    }
    case CONTROL_SELECT:{
        /* of all options, so that a choice does not move the page */
        for(const lxb_dom_node_t *o=b->node->first_child;o;){
            if(o->local_name==LXB_TAG_OPTION){
                const lxb_dom_node_t *c=o->first_child;size_t n=0;const char *text=css_attr(o,"label",&n);lxb_char_t *own=NULL;
                if(!text&&c){own=lxb_dom_node_text_content((lxb_dom_node_t *)(uintptr_t)o,&n);text=(char *)own;}
                if(text){while(n&&(unsigned char)*text<=' '){text++;n--;}while(n&&(unsigned char)text[n-1]<=' ')n--;widest=max_f(widest,web_text_width(t,s,text,n));}
                if(own)lxb_dom_document_destroy_text(o->owner_document,own);
            }
            if(o->first_child&&o->local_name==LXB_TAG_OPTGROUP){o=o->first_child;continue;}
            while(!o->next&&o->parent!=b->node)o=o->parent;
            o=o->next;
        }
        *w=ceilf(max_f(widest,b->length?web_text_width(t,s,b->text,b->length):0))+(s->appearance==1?0:20); /* room for the arrow */ *h=ceilf(line)+(s->appearance==1?0:2);break;
    }
    case CONTROL_FILE:*w=ceilf(web_text_width(t,s,"Choose File  No file chosen",27))+16;*h=ceilf(line)+6;break;
    default:*w=*h=0;break;
    }
}
void web_replaced_size(web_tree_t *t,web_box_t *b,web_space_t sp,float *w,float *h){
    const css_style_t *s=b->style;float pw=box_hpad(b),ph=box_vpad(b);
    float cw=web_size(t,b,&s->width,sp.avail_w,0),ch=web_size(t,b,&s->height,sp.avail_h,1);
    float nw=b->has_natural&1?b->nat_w:-1,nh=b->has_natural&2?b->nat_h:-1,ratio=b->ratio;
    if(b->control&&(cw<0||ch<0)){control_size(t,b,&nw,&nh);ratio=0;}
    if(s->ratio>0&&(!s->ratio_auto||ratio<=0))ratio=s->ratio;
    if(sp.force_w>=0)cw=sp.force_w;
    if(sp.force_h>=0)ch=sp.force_h;
    if(s->width.t==CSS_MIN_CONTENT||s->width.t==CSS_MAX_CONTENT||s->width.t==CSS_FIT_CONTENT)cw=-1;
    float w1=cw>=0?cw-pw:-1,h1=ch>=0?ch-ph:-1;
    float maxw=web_size(t,b,&s->max_width,sp.avail_w,0),minw=web_size(t,b,&s->min_width,sp.avail_w,0),maxh=web_size(t,b,&s->max_height,sp.avail_h,1),minh=web_size(t,b,&s->min_height,sp.avail_h,1);
    maxw=maxw<0?INFINITY:maxw-pw;maxh=maxh<0?INFINITY:maxh-ph;minw=minw<0?0:minw-pw;minh=minh<0?0:minh-ph;
    if(maxw<minw)maxw=minw;
    if(maxh<minh)maxh=minh;
    if(w1<0&&h1<0){
        float a=nw,c=nh;
        if(a<0&&c<0){ /* only a shape, or nothing */
            if(ratio>0){a=sp.avail_w>=0&&sp.avail_w<INFINITY?max_f(sp.avail_w-pw-b->margin[1]-b->margin[3],0):300;c=a/ratio;}else{a=300;c=150;}
        }else if(a<0)a=ratio>0?c*ratio:300;
        else if(c<0)c=ratio>0?a/ratio:150;
        if(ratio>0&&a>0&&c>0){ /* keeps its shape within the limits */
            if(a>maxw){a=maxw;c=max_f(a/ratio,minh);}
            if(c>maxh){c=maxh;a=max_f(c*ratio,minw);if(a>maxw)a=maxw;}
            if(a<minw){a=minw;c=min_f(a/ratio,maxh);}
            if(c<minh){c=minh;a=min_f(c*ratio,maxw);}
        }
        w1=a;h1=c;
    }else if(w1<0)w1=ratio>0?min_f(maxw,max_f(minw,h1))>=0?h1*ratio:0:nw>=0?nw:300;
    else if(h1<0){float a=sp.force_w>=0?w1:max_f(minw,min_f(maxw,w1));h1=ratio>0?a/ratio:nh>=0?nh:150;}
    if(sp.force_w<0)w1=max_f(minw,min_f(maxw,w1));
    if(sp.force_h<0)h1=max_f(minh,min_f(maxh,h1));
    *w=max_f(w1,0)+pw;*h=max_f(h1,0)+ph;
}
/* ---- intrinsic widths ---- */
static void content_widths(web_tree_t *t,web_box_t *b){ /* min_w and max_w: the border box, its own width ignored */
    if(b->intrinsic_known)return;
    b->intrinsic_known=1;float min=0,max=0;
    float fixed=web_size(t,b,&b->style->height,-1,1);
    if(b->inner==BOX_REPLACED){
        float w,h;web_space_t sp={.avail_w=0,.avail_h=-1,.force_w=-1,.force_h=-1};css_style_t *own=(css_style_t *)(uintptr_t)b->style;css_len_t keep=own->width,high=own->max_width,low=own->min_width;own->width=(css_len_t){.t=CSS_AUTO};
        if(css_is_len(&high)&&css_has_pct(&high))own->max_width=(css_len_t){.t=CSS_NONE};
        if(css_is_len(&low)&&css_has_pct(&low))own->min_width=(css_len_t){.t=CSS_AUTO};
        if(!b->has_natural&&!b->control&&b->ratio>0&&fixed<0){w=box_hpad(b);}else web_replaced_size(t,b,sp,&w,&h);
        own->width=keep;own->max_width=high;own->min_width=low;b->min_w=b->max_w=w;return;
    }
    if(b->style->ratio>0&&fixed>=0&&b->inner!=BOX_TABLE){float h=fixed-(b->style->box_sizing?0:box_vpad(b));min=max=h*b->style->ratio+(b->style->box_sizing?0:box_hpad(b));b->min_w=min;b->max_w=max;return;}
    switch(b->inner){
    case BOX_FLEX:web_intrinsic_flex(t,b,&min,&max);break;
    case BOX_GRID:web_intrinsic_grid(t,b,&min,&max);break;
    case BOX_TABLE:web_intrinsic_table(t,b,&min,&max);break;
    default:
        if(b->lines_only)web_intrinsic_lines(t,b,&min,&max);
        else{
            float floats=0;
            for(web_box_t *k=b->first;k;k=k->next){
                if(k->out)continue;
                float a,c;web_edges(k,0);web_intrinsic(t,k,&a,&c);float m=k->margin[1]+k->margin[3];a+=m;c+=m;min=max_f(min,a);
                if(is_float(k)){if(k->style->clear)floats=0;floats+=c;max=max_f(max,floats);}
                else{if(k->style->clear)floats=0;max=max_f(max,c+(k->bfc?floats:0));if(!k->bfc)max=max_f(max,floats);}
            }
        }
        if(b->style->column_count>1||css_is_len(&b->style->column_width)){
            float gap=b->style->column_gap.t==CSS_NORMAL?b->style->font_size:css_len(&b->style->column_gap,0),one=css_is_len(&b->style->column_width)?css_len(&b->style->column_width,0):0;int n=b->style->column_count>1?b->style->column_count:1;
            max=max_f(max,one)*(float)n+gap*(float)(n-1);if(b->style->column_count)min=min*(float)n+gap*(float)(n-1);
        }
        break;
    }
    if(b->style->contain&4||b->style->container_type)min=max=0;
    float pad=box_hpad(b);b->min_w=min+pad;b->max_w=max_f(max,min)+pad;
}
void web_intrinsic(web_tree_t *t,web_box_t *b,float *min,float *max){
    content_widths(t,b);*min=b->min_w;*max=b->max_w;
    const css_len_t *w=&b->style->width;
    if(css_is_len(w)&&!css_has_pct(w))*min=*max=web_size(t,b,w,0,0);
    else if(w->t==CSS_MIN_CONTENT)*max=*min;
    else if(w->t==CSS_MAX_CONTENT)*min=*max;
    else if(css_is_len(w)&&(b->inner==BOX_REPLACED))*min=box_hpad(b);
    if(b->inner==BOX_REPLACED&&css_has_pct(&b->style->max_width)&&css_is_len(&b->style->max_width))*min=box_hpad(b);
    const css_len_t *hi=&b->style->max_width,*lo=&b->style->min_width;float v;
    if(css_is_len(hi)&&!css_has_pct(hi)){v=web_size(t,b,hi,0,0);*min=min_f(*min,v);*max=min_f(*max,v);}
    if(css_is_len(lo)&&!css_has_pct(lo)){v=web_size(t,b,lo,0,0);*min=max_f(*min,v);*max=max_f(*max,v);}
}
/* ---- collapsing margins ---- */
static void join(float *pos,float *neg,float m){if(m>=0)*pos=max_f(*pos,m);else *neg=min_f(*neg,m);}
/* What of its margins (and of its first children) stands above the box. `through`: the box has no
 * height and the margins below it count too. */
static void strut(web_tree_t *t,web_box_t *b,float base){
    if(b->strut_known&&b->strut_base==base)return;
    b->strut_known=1;b->strut_base=base;web_edges(b,base);b->strut_pos=b->strut_neg=0;b->through=0;join(&b->strut_pos,&b->strut_neg,b->margin[0]);
    if(b->bfc||b->inner!=BOX_FLOW)return;
    const css_style_t *s=b->style;int zero=css_is_len(&s->height)?css_len(&s->height,0)==0:1;
    if(css_is_len(&s->min_height)&&css_len(&s->min_height,0)>0)zero=0;
    if(s->ratio>0||(t->old==2&&css_has_pct(&s->height)))zero=0;
    if(b->list_item&&b->marker&&!b->first)zero=0;
    int open_top=b->padding[0]+b->border[0]==0,open_bottom=b->padding[2]+b->border[2]==0;
    if(b->lines_only)return;
    float pos=b->strut_pos,neg=b->strut_neg;int all=1;
    for(web_box_t *k=b->first;k;k=k->next){
        if(k->out||is_float(k))continue;
        if(k->style->clear){all=0;break;}
        strut(t,k,base);
        if(open_top){join(&pos,&neg,k->strut_pos);join(&pos,&neg,k->strut_neg);}
        if(!k->through){all=0;break;}
    }
    b->strut_pos=pos;b->strut_neg=neg;
    if(all&&zero&&open_top&&open_bottom){b->through=1;join(&b->strut_pos,&b->strut_neg,b->margin[2]);}
}
/* ---- the flow ---- */
void web_relative(web_box_t *k,float w,float h){
    const css_style_t *s=k->style;if(s->position!=CSS_RELATIVE)return;
    if(s->inset[3].t!=CSS_AUTO&&!(s->direction&&s->inset[1].t!=CSS_AUTO))k->x+=css_len(&s->inset[3],w);else if(s->inset[1].t!=CSS_AUTO)k->x-=css_len(&s->inset[1],w);
    if(s->inset[0].t!=CSS_AUTO&&!(css_has_pct(&s->inset[0])&&h<0))k->y+=css_len(&s->inset[0],max_f(h,0));
    else if(s->inset[2].t!=CSS_AUTO&&!(css_has_pct(&s->inset[2])&&h<0))k->y-=css_len(&s->inset[2],max_f(h,0));
}
void web_out_of_flow(web_tree_t *t,web_box_t *k,float x,float y){
    k->static_x=x;k->static_y=y;if(k->registered)return;
    if(WEB_GROW(t->absolute,t->absolute_capacity,t->absolute_count+1)){t->failed=1;return;}
    t->absolute[t->absolute_count++]=k;k->registered=1;
}
static void size_width(web_tree_t *t,web_box_t *b,web_space_t sp){
    if(sp.force_w>=0){b->w=sp.force_w;return;}
    float w=web_size(t,b,&b->style->width,sp.avail_w,0);
    if(w<0){
        float h=sp.force_h>=0?sp.force_h:web_size(t,b,&b->style->height,sp.avail_h,1);
        if(b->style->ratio>0&&h>=0){h=web_clamp_h(t,b,h,sp.avail_h);w=b->style->box_sizing?h*b->style->ratio:(h-box_vpad(b))*b->style->ratio+box_hpad(b);}
        else w=sp.shrink||b->inner==BOX_TABLE||b->control?web_shrink_width(t,b,sp.avail_w):max_f(sp.avail_w-b->margin[1]-b->margin[3],box_hpad(b));
    }
    b->w=max_f(web_clamp_w(t,b,w,sp.avail_w),box_hpad(b));
}
static float flow(web_tree_t *,web_box_t *,float cw,float ch,web_floats_t *,float fx,float fy,int open_top,int open_bottom,float *pos,float *neg);
static float columns(web_tree_t *,web_box_t *,float cw,float ch);
static void move_children(web_box_t *k,float dy){for(;k;k=k->next){k->y+=dy;k->static_y+=dy;if(k->inner==BOX_INLINE)move_children(k->first,dy);}}
/* The content of a box whose w, margins and paddings are known. */
static void fill(web_tree_t *t,web_box_t *b,web_space_t sp,web_floats_t *f,float fx,float fy){
    const css_style_t *s=b->style;float cw=max_f(b->w-box_hpad(b),0);
    float h=sp.force_h>=0?sp.force_h:web_size(t,b,&s->height,sp.avail_h,1),from_ratio=-1;
    if(h<0&&s->ratio>0&&b->inner!=BOX_TABLE){from_ratio=s->box_sizing?b->w/s->ratio:cw/s->ratio+box_vpad(b);}
    if(h>=0&&sp.force_h<0)h=web_clamp_h(t,b,h,sp.avail_h);
    float ch=h>=0?max_f(h-box_vpad(b),0):from_ratio>=0?max_f(web_clamp_h(t,b,from_ratio,sp.avail_h)-box_vpad(b),0):-1,pos=0,neg=0,height=0;
    if(b->is_root)ch=t->height;
    int body=t->old==2&&b->node&&b->node->local_name==LXB_TAG_BODY&&b->inner==BOX_FLOW; /* without a doctype it fills the window, and percents of a height go up to one that is known */
    if(t->old==2&&ch<0&&b->inner==BOX_FLOW&&!b->out&&!is_float(b))ch=body?max_f(t->height-b->margin[0]-b->margin[2]-box_vpad(b),0):sp.avail_h;
    b->baseline=b->last_baseline=-1;b->end_pos=b->end_neg=0;join(&b->end_pos,&b->end_neg,b->margin[2]);
    switch(b->inner){
    case BOX_FLEX:web_layout_flex(t,b,cw,ch,sp);height=b->h-box_vpad(b);break;
    case BOX_GRID:web_layout_grid(t,b,cw,ch,sp);height=b->h-box_vpad(b);break;
    default:{
        int own=b->bfc||!f;if(own){f=web_floats_new(t);fx=fy=0;if(!f)return;}
        int open_top=!own&&b->padding[0]+b->border[0]==0,open_bottom=!own&&h<0&&b->padding[2]+b->border[2]==0;
        if(s->column_count>1||css_is_len(&s->column_width))height=columns(t,b,cw,ch);
        else height=flow(t,b,cw,ch,f,fx,fy,open_top,open_bottom,&pos,&neg);
        if(own)height=max_f(height,web_floats_bottom(f)-fy);
        if(open_bottom&&!b->through){
            /* A min-height below the content keeps the margin inside. */
            float min=web_size(t,b,&s->min_height,sp.avail_h,1);
            if(min>height+box_vpad(b)+max_f(pos+neg,0))min=-1;
            else{join(&b->end_pos,&b->end_neg,pos);join(&b->end_pos,&b->end_neg,neg);}
        }
        if(b->list_item&&b->marker&&!b->first&&height==0){float a,d,line,x;t->host->metrics(t->host->ctx,s,&a,&d,&line,&x);float lh=css_line_height(s);height=lh>0?lh:line;b->baseline=content_y(b)+(height-(a+d))/2+a;}
    }}
    if(h<0){h=max_f(height,0)+box_vpad(b);if(from_ratio>=0)h=css_is_len(&s->min_height)||s->overflow_y!=CSS_OVERFLOW_VISIBLE?from_ratio:max_f(h,from_ratio);h=web_clamp_h(t,b,h,sp.avail_h);}
    if(body&&h<t->height-b->margin[0]-b->margin[2]&&!css_is_len(&s->height)&&sp.force_h<0)h=t->height-b->margin[0]-b->margin[2];
    if(b->control==CONTROL_LIST&&!css_is_len(&s->height)&&sp.force_h<0){ /* as many lines as the attribute says */
        const web_box_t *o=b->first;while(o&&o->first&&o->first->inner!=BOX_TEXT&&o->node&&o->node->local_name!=LXB_TAG_OPTION)o=o->first;size_t k;const char *v=css_attr(b->node,"size",&k);int rows=v&&atoi(v)>0?atoi(v):4;
        float a,d,line,x;t->host->metrics(t->host->ctx,s,&a,&d,&line,&x);h=web_clamp_h(t,b,(float)rows*(o?o->h:max_f(line,s->font_size*1.2f)+1)+box_vpad(b),sp.avail_h);
    }
    b->h=max_f(h,box_vpad(b));
    if(b->control==CONTROL_BUTTON&&b->inner==BOX_FLOW&&b->h-box_vpad(b)>height+0.01f){ /* what a button says stands in the middle */
        float dy=(b->h-box_vpad(b)-height)/2;for(uint32_t i=0;i<b->frag_count;i++)b->frags[i].y+=dy;
        for(uint32_t i=0;i<b->line_count;i++)b->lines[i].y+=dy;
        move_children(b->first,dy);
        if(b->baseline>=0)b->baseline+=dy;
        if(b->last_baseline>=0)b->last_baseline+=dy;
    }
}
static int same_space(const web_space_t *a,const web_space_t *b){return a->avail_w==b->avail_w&&a->avail_h==b->avail_h&&a->force_w==b->force_w&&a->force_h==b->force_h&&a->shrink==b->shrink;}
void web_layout_box(web_tree_t *t,web_box_t *b,web_space_t sp){
    if(t->failed)return;
    if(b->current&&same_space(&b->placed,&sp))return;
    if(sp.measure)for(unsigned i=0;i<b->cached&&i<4;i++)if(same_space(&b->cache[i].space,&sp)){b->w=b->cache[i].w;b->h=b->cache[i].h;b->baseline=b->cache[i].baseline;b->current=0;return;}
    web_edges(b,sp.avail_w);
    if(b->inner==BOX_REPLACED){
        web_replaced_size(t,b,sp,&b->w,&b->h);
        if(!sp.measure)for(web_box_t *k=b->first;k;k=k->next){ /* what lies over a film: as big as it */
            float w=max_f(b->w-box_hpad(b),0),h=max_f(b->h-box_vpad(b),0);web_layout_box(t,k,(web_space_t){.avail_w=w,.avail_h=h,.force_w=w,.force_h=h});k->x=content_x(b);k->y=content_y(b);
        }
    }
    else if(b->inner==BOX_TABLE)web_layout_table(t,b,sp);
    else{size_width(t,b,sp);fill(t,b,sp,NULL,0,0);}
    unsigned at=b->cached%4;b->cache[at].space=sp;b->cache[at].w=b->w;b->cache[at].h=b->h;b->cache[at].baseline=b->baseline;b->cached=(uint8_t)(b->cached<4?b->cached+1:4+(at+1)%4);
    b->placed=sp;b->current=1;
}
static void align_x(const web_box_t *b,web_box_t *k,float left,float room){ /* x of a block within [left,left+room] */
    const css_style_t *s=k->style;float free=room-k->w-k->margin[1]-k->margin[3];
    if(s->margin[3].t==CSS_AUTO&&s->margin[1].t==CSS_AUTO){k->margin[3]=k->margin[1]=max_f(free,0)/2;if(free<0&&b->style->direction)k->margin[3]=free;}
    else if(s->margin[3].t==CSS_AUTO)k->margin[3]=max_f(free,0);
    else if(s->margin[1].t==CSS_AUTO)k->margin[1]=max_f(free,0);
    else if(b->style->text_align&CSS_TA_BLOCKS&&!k->anonymous){int a=b->style->text_align&15;if(a==CSS_TA_CENTER)k->margin[3]+=max_f(free,0)/2;else if(a==CSS_TA_RIGHT)k->margin[3]+=max_f(free,0);}
    else if(b->style->direction)k->margin[3]+=free;
    k->x=left+k->margin[3];
}
static float flow(web_tree_t *t,web_box_t *b,float cw,float ch,web_floats_t *f,float fx,float fy,int open_top,int open_bottom,float *end_pos,float *end_neg){
    float ox=content_x(b),oy=content_y(b);
    if(b->lines_only){float h=web_layout_lines(t,b,cw,ch,f,fx,fy);return h;}
    float y=0,pos=0,neg=0;int started=!open_top;web_box_t *legend=NULL;
    if(b->node&&b->node->local_name==LXB_TAG_FIELDSET&&!b->pseudo)for(web_box_t *k=b->first;k;k=k->next)if(k->node&&k->node->local_name==LXB_TAG_LEGEND&&!k->out&&!is_float(k)){legend=k;break;}
    for(web_box_t *k=b->first;k;k=k->next){
        float gap=started?pos+neg:0;
        if(k->out){web_out_of_flow(t,k,ox,oy+y+gap);continue;}
        web_space_t sp={.avail_w=cw,.avail_h=ch,.force_w=-1,.force_h=-1};
        if(is_float(k)){
            sp.shrink=1;web_edges(k,cw);web_layout_box(t,k,sp);
            float top=fy+y+gap,x,w=k->w+k->margin[1]+k->margin[3],h=k->h+k->margin[0]+k->margin[2];
            if(k->style->clear)top=web_floats_clear(f,k->style->clear,top);
            top=web_floats_place(f,k->style->float_==2,top,w,h,fx,fx+cw,&x);if(k->style->shape_outside)web_floats_shape(t,f,k);
            k->x=ox+x-fx+k->margin[3];k->y=oy+top-fy+k->margin[0];web_relative(k,cw,ch);continue;
        }
        strut(t,k,cw);web_edges(k,cw);
        if(k==legend){ /* stands on the upper border */
            sp.shrink=1;web_layout_box(t,k,sp);align_x(b,k,ox,cw);k->y=0;
            float over=k->h-b->border[0];if(over>0){y=over;k->y=0;}started=1;continue;
        }
        float top=y+(started?max_f(pos,k->strut_pos)+min_f(neg,k->strut_neg):0);
        if(k->style->clear&&web_floats_any(f)){
            float c=web_floats_clear(f,k->style->clear,fy+top)-fy;
            if(c>top+0.01f){top=c;started=1;if(k->through){y=top;pos=neg=0;}}
        }
        if(k->bfc||k->inner!=BOX_FLOW){
            float left=fx,right=fx+cw;
            if(web_floats_any(f)){
                /* Stands beside the floats, or below when there is no room. */
                for(int turn=0;turn<64;turn++){
                    left=fx;right=fx+cw;web_floats_room(f,fy+top,1,&left,&right);
                    float room=right-left;
                    int automatic=k->inner!=BOX_TABLE&&k->inner!=BOX_REPLACED&&!css_is_len(&k->style->width);
                    if(automatic){float min,max;web_intrinsic(t,k,&min,&max);if(room>=min_f(min,cw)-0.02f)break;}
                    else{web_layout_box(t,k,sp);if(k->w+k->margin[1]+k->margin[3]<=room+0.02f||(left<=fx&&right>=fx+cw))break;}
                    float next=web_floats_next(f,fy+top);if(next<=fy+top)break;
                    top=next-fy;
                }
                if(right-left<cw&&k->inner!=BOX_TABLE&&k->inner!=BOX_REPLACED&&!css_is_len(&k->style->width)){
                    /* Its margins may lie under the float. */
                    float l=max_f(left-fx,k->margin[3]),r=max_f(fx+cw-right,k->margin[1]);
                    sp.force_w=max_f(web_clamp_w(t,k,max_f(cw-l-r,0),cw),0);web_layout_box(t,k,sp);k->x=ox+(left>fx?left-fx:k->margin[3]);if(left>fx)k->x=ox+l;
                    goto placed;
                }
            }
            web_layout_box(t,k,sp);align_x(b,k,ox+left-fx,right-left);
        }else{
            k->current=0;size_width(t,k,sp);align_x(b,k,ox,cw);
            fill(t,k,sp,f,fx+k->x-ox+content_x(k),fy+top+content_y(k));
        }
    placed:
        if(k->bfc||k->inner!=BOX_FLOW){k->end_pos=k->end_neg=0;join(&k->end_pos,&k->end_neg,k->margin[2]);}
        k->y=oy+top;
        if(k->baseline>=0){if(b->baseline<0)b->baseline=k->y+k->baseline;}
        if(k->last_baseline>=0)b->last_baseline=k->y+k->last_baseline;else if(k->baseline>=0)b->last_baseline=k->y+k->baseline;
        web_relative(k,cw,ch);
        if(k->through){if(started){pos=max_f(pos,k->strut_pos);neg=min_f(neg,k->strut_neg);}continue;}
        y=top+k->h;pos=k->end_pos;neg=k->end_neg;started=1;
    }
    if(open_bottom){*end_pos=pos;*end_neg=neg;return y;}
    return started?max_f(y+pos+neg,0):y;
}
/* ---- columns ---- */
/* All is laid out as one narrow strip first. Then the pieces that stay whole (lines, and blocks
 * that can't be cut) are dealt to the columns, and every box moves with its first piece. */
typedef struct { float y0,y1; web_box_t *owner; uint32_t line,lines; float dx,dy; } piece_t; /* owner: whose lines they are, or the block itself (lines 0) */
typedef struct { web_tree_t *t; piece_t *v; size_t count,capacity; size_t at; } pieces_t;
static void piece(pieces_t *l,float y0,float y1,web_box_t *k,uint32_t line,uint32_t lines){if(WEB_GROW(l->v,l->capacity,l->count+1)){l->t->failed=1;return;}l->v[l->count++]=(piece_t){.y0=y0,.y1=y1,.owner=k,.line=line,.lines=lines};}
static int can_cut(const web_box_t *k){return k->inner==BOX_FLOW&&!k->bfc&&!k->is_inline&&!k->out&&!is_float(k)&&!k->style->break_inside&&!k->control&&(k->first||k->line_count);}
static void line_pieces(pieces_t *l,web_box_t *k,float y){ /* not one line of a paragraph alone */
    uint32_t n=k->line_count;
    for(uint32_t i=0;i<n;){uint32_t c=n<4?n:i==0||i==n-2?2:1;if(k->style->break_inside)c=n;const web_line_box_t *a=&k->lines[i],*z=&k->lines[i+c-1];piece(l,y+a->y,y+z->y+z->h,k,i,c);i+=c;}
}
static void cut(pieces_t *l,web_box_t *k,float y){ /* y: of its edge */
    if(k->lines_only){line_pieces(l,k,y);return;}
    for(web_box_t *c=k->first;c;c=c->next){if(c->out)continue;if(can_cut(c))cut(l,c,y+c->y);else piece(l,y+c->y,y+c->y+c->h,c,0,0);}
}
static void deal(pieces_t *l,web_box_t *k,float dx,float dy){ /* moves what is inside; the box has moved by dx, dy already */
    if(k->lines_only){
        while(l->at<l->count&&l->v[l->at].owner==k&&l->v[l->at].lines){
            const piece_t *p=&l->v[l->at++];float x=p->dx-dx,y=p->dy-dy;
            for(uint32_t i=p->line;i<p->line+p->lines;i++){web_line_box_t *n=&k->lines[i];n->y+=y;for(uint32_t q=n->frag;q<n->frag+n->count;q++){k->frags[q].x+=x;k->frags[q].y+=y;if(k->frags[q].type==FRAG_ATOM){k->frags[q].box->x+=x;k->frags[q].box->y+=y;}}}
        }
        return;
    }
    for(web_box_t *c=k->first;c;c=c->next){
        if(c->out)continue;
        if(l->at>=l->count)return;
        size_t from=l->at;const piece_t *p=&l->v[from];c->x+=p->dx-dx;c->y+=p->dy-dy;
        if(p->owner==c&&!p->lines){l->at++;continue;}
        float top=p->y0,x=p->dx,bottom=p->y1;deal(l,c,x,p->dy);
        for(size_t i=from;i<l->at&&l->v[i].dx==x;i++)bottom=l->v[i].y1;
        if(l->at>from&&l->v[l->at-1].dx!=x)c->h=bottom-top; /* the part in the first column */
    }
}
static int fits(const pieces_t *l,size_t from,size_t to,float high,int n){
    float start=l->v[from].y0;int used=1;
    for(size_t i=from;i<to;i++)if(l->v[i].y1-start>high+0.01f&&l->v[i].y0>start+0.01f){start=l->v[i].y0;if(++used>n)return 0;}
    return 1;
}
static float columns(web_tree_t *t,web_box_t *b,float cw,float ch){
    const css_style_t *s=b->style;float gap=s->column_gap.t==CSS_NORMAL?s->font_size:css_len(&s->column_gap,cw),want=css_is_len(&s->column_width)?max_f(css_len(&s->column_width,0),1):0;
    int n=s->column_count?s->column_count:1000;if(want>0){int fit=(int)floorf((cw+gap)/(want+gap));n=n<fit?n:fit;}
    if(n<1)n=1;
    float w=(cw-gap*(float)(n-1))/(float)n,pos=0,neg=0;web_floats_t *f=web_floats_new(t);if(!f)return 0;
    float all=flow(t,b,w,-1,f,0,0,0,0,&pos,&neg);all=max_f(all,web_floats_bottom(f));b->columns=NULL;
    if(n==1||t->failed)return all;
    pieces_t l={.t=t};cut(&l,b,0);float oy=content_y(b),y=oy,tallest=0;web_columns_t **tail=&b->columns;
    for(size_t i=0;i<l.count;){
        web_box_t *wide=l.v[i].lines?NULL:l.v[i].owner;
        if(wide&&wide->parent==b&&wide->style->column_span){ /* over all columns */
            web_space_t sp={.avail_w=cw,.avail_h=-1,.force_w=-1,.force_h=-1};web_layout_box(t,wide,sp);y+=i?wide->margin[0]:0;l.v[i].dx=0;l.v[i].dy=y-l.v[i].y0;y+=wide->h+wide->margin[2];tallest=max_f(tallest,y-oy);i++;continue;
        }
        size_t to=i;while(to<l.count){const web_box_t *k=l.v[to].lines?NULL:l.v[to].owner;if(k&&k->parent==b&&k->style->column_span)break;to++;}
        float top=l.v[i].y0,end=top,low=0;for(size_t k=i;k<to;k++){end=max_f(end,l.v[k].y1);low=max_f(low,l.v[k].y1-l.v[k].y0);}
        float first=i==0?top-oy:0,high=end-top;low=max_f(low,(end-top)/(float)n); /* the margin of the first block stays */
        if(ch>=0&&s->column_count==0)low=high=ch;
        if(fits(&l,i,to,low,n))high=low;
        for(int turn=0;turn<24&&high-low>0.5f;turn++){float mid=(low+high)/2;if(fits(&l,i,to,mid,n))high=mid;else low=mid;}
        if(ch>=0)high=min_f(high,max_f(ch-(y-oy),1));
        float start=top,dx=0,deep=0;int used=1;
        for(size_t k=i;k<to;k++){
            if(l.v[k].y1-start>high+0.01f&&l.v[k].y0>start+0.01f){start=l.v[k].y0;dx+=w+gap;used++;first=0;}
            l.v[k].dx=dx;l.v[k].dy=y+(used==1?first:0)-start;deep=max_f(deep,l.v[k].y1-start+(used==1?first:0));
        }
        web_columns_t *c=WEB_NEW(&t->arena,web_columns_t);if(c){*c=(web_columns_t){.x=content_x(b),.y=y,.w=w,.h=deep,.gap=gap,.count=used};*tail=c;tail=&c->next;}
        y+=deep;tallest=max_f(tallest,y-oy);i=to;
    }
    l.at=0;deal(&l,b,0,0);free(l.v);return tallest;
}
/* ---- absolute boxes ---- */
static int contains_absolute(const web_box_t *b,int fixed){
    const css_style_t *s=b->style;if(b->is_root)return 1;
    if(s->transform||s->translate||s->rotate||s->scale||s->keep_3d||s->perspective.t==CSS_LEN||s->filter||s->backdrop||(s->contain&3)||s->will_change||s->container_type)return b->inner!=BOX_INLINE;
    return !fixed&&s->position!=CSS_STATIC;
}
static const web_box_t *placer(const web_box_t *b){b=b->parent;while(b&&b->inner==BOX_INLINE)b=b->parent;return b;}
static float aligned(int a,float free){return a==CSS_A_CENTER||a==CSS_A_AROUND||a==CSS_A_EVENLY?free/2:a==CSS_A_END||a==CSS_A_FLEX_END||a==CSS_A_RIGHT||a==CSS_A_SELF_END?free:0;}
void web_place_absolute(web_tree_t *t){
    for(size_t i=0;i<t->absolute_count&&!t->failed;i++){
        web_box_t *b=t->absolute[i];const css_style_t *s=b->style;const web_box_t *p=placer(b),*c=b->parent;if(!p)continue;
        while(c&&!contains_absolute(c,s->position==CSS_FIXED))c=c->parent;
        if(!c)c=t->root;
        float cx,cy,cw,chh,px,py;web_box_origin(p,&px,&py);
        if(c->is_root){cx=cy=0;cw=t->width;chh=t->height;}
        else if(c->inner==BOX_INLINE){
            /* The first piece of the inline box stands for it. */
            const web_box_t *l=placer(c);cx=px;cy=py;cw=p->w;chh=p->h;
            for(uint32_t k=0;l&&k<l->frag_count;k++)if(l->frags[k].box==c){float lx,ly;web_box_origin(l,&lx,&ly);const web_frag_t *q=&l->frags[k];cx=lx+q->x+c->border[3];cy=ly+q->y+c->border[0];cw=q->w-c->border[1]-c->border[3];chh=q->h-c->border[0]-c->border[2];break;}
        }else{web_box_origin(c,&cx,&cy);cx+=c->border[3];cy+=c->border[0];cw=c->w-c->border[1]-c->border[3];chh=c->h-c->border[0]-c->border[2];}
        if(c==p&&p->inner==BOX_GRID&&p->track_x&&(s->grid_line[0].line||s->grid_line[2].line)){ /* only plain numbers */
            int c0=s->grid_line[2].line,c1=s->grid_line[3].line,r0=s->grid_line[0].line,r1=s->grid_line[1].line,nc=p->track_cols,nr=p->track_rows;
            if(c0<0)c0+=nc+2;
            if(c1<0)c1+=nc+2;
            if(r0<0)r0+=nr+2;
            if(r1<0)r1+=nr+2;
            if(c0>0&&c0<=nc){float x0=p->track_x[(c0-1)*2],x1=c1>1&&c1<=nc+1?p->track_x[(c1-2)*2]+p->track_x[(c1-2)*2+1]:c1?x0:cw-p->padding[1];cx+=x0+p->padding[3];cw=x1-x0;}
            if(r0>0&&r0<=nr){float y0=p->track_y[(r0-1)*2],y1=r1>1&&r1<=nr+1?p->track_y[(r1-2)*2]+p->track_y[(r1-2)*2+1]:r1?y0:chh-p->padding[2];cy+=y0+p->padding[0];chh=y1-y0;}
        }
        int l=s->inset[3].t!=CSS_AUTO,r=s->inset[1].t!=CSS_AUTO,top=s->inset[0].t!=CSS_AUTO,bot=s->inset[2].t!=CSS_AUTO;
        float left=css_len(&s->inset[3],cw),right=css_len(&s->inset[1],cw),up=css_len(&s->inset[0],chh),down=css_len(&s->inset[2],chh);
        web_edges(b,cw);
        float sx=px+b->static_x-cx,room=cw-(l?left:r?0:max_f(sx,0))-(r?right:0);
        web_space_t sp={.avail_w=max_f(room,0),.avail_h=chh,.force_w=-1,.force_h=-1,.shrink=1};
        float w=web_size(t,b,&s->width,cw,0),h=web_size(t,b,&s->height,chh,1);
        if(s->width.t==CSS_FIT_CONTENT)w=web_shrink_width(t,b,room);
        int natural=b->inner==BOX_REPLACED||b->inner==BOX_TABLE;
        if(h<0&&top&&bot&&!natural&&s->height.t==CSS_AUTO&&!(s->ratio>0&&(w>=0||(l&&r))))h=max_f(chh-up-down-b->margin[0]-b->margin[2],0);
        if(h>=0)h=web_clamp_h(t,b,h,chh);
        if(w<0&&l&&r&&!natural&&s->width.t==CSS_AUTO&&!(s->ratio>0&&h>=0))w=max_f(room-b->margin[1]-b->margin[3],0);
        if(w>=0&&!natural)sp.force_w=max_f(web_clamp_w(t,b,w,cw),box_hpad(b));
        if(natural){sp.avail_w=cw;if(b->inner==BOX_TABLE&&w>=0)sp.force_w=w;if(b->inner==BOX_TABLE&&h>=0)sp.force_h=h;}
        else if(h>=0)sp.force_h=max_f(h,box_vpad(b));
        b->current=0;
        if(natural){web_layout_box(t,b,sp);}
        else{
            web_edges(b,cw);
            if(sp.force_w<0){if(s->ratio>0&&sp.force_h>=0)b->w=web_clamp_w(t,b,sp.force_h*s->ratio,cw);else b->w=max_f(web_clamp_w(t,b,web_shrink_width(t,b,room),cw),box_hpad(b));sp.force_w=b->w;}
            float m[4];memcpy(m,b->margin,sizeof(m));
            sp.avail_w=cw;web_layout_box(t,b,sp);
            if(sp.force_h<0){float clamped=web_clamp_h(t,b,b->h,chh);if(clamped!=b->h){sp.force_h=clamped;web_layout_box(t,b,sp);}}
            memcpy(b->margin,m,sizeof(m));
        }
        float x,y,fw=cw-left-right-b->w-b->margin[1]-b->margin[3],fh=chh-up-down-b->h-b->margin[0]-b->margin[2];
        if(l&&r){
            if(s->margin[3].t==CSS_AUTO&&s->margin[1].t==CSS_AUTO)b->margin[3]=b->margin[1]=max_f(fw,0)/2;
            else if(s->margin[3].t==CSS_AUTO)b->margin[3]=max_f(fw,0);
            else if(s->margin[1].t==CSS_AUTO)b->margin[1]=max_f(fw,0);
            x=c->style->direction&&s->margin[3].t!=CSS_AUTO&&s->margin[1].t!=CSS_AUTO?cw-right-b->margin[1]-b->w:left+b->margin[3];
            if(s->justify_self!=CSS_A_AUTO&&s->justify_self!=CSS_A_NORMAL&&s->margin[3].t!=CSS_AUTO)x=left+b->margin[3]+aligned(s->justify_self,fw);
        }else if(l)x=left+b->margin[3];
        else if(r)x=cw-right-b->margin[1]-b->w;
        else{
            x=sx+b->margin[3];
            if(p->inner==BOX_FLEX||p->inner==BOX_GRID){
                float free=p->w-box_hpad(p)-b->w-b->margin[1]-b->margin[3];int column=p->inner==BOX_FLEX&&p->style->flex_direction>=2;
                int a=p->inner==BOX_GRID?(s->justify_self!=CSS_A_AUTO?s->justify_self:p->style->justify_items):column?(s->align_self!=CSS_A_AUTO?s->align_self:p->style->align_items):p->style->justify_content;
                if(p->inner==BOX_FLEX&&p->style->flex_direction==1)a=a==CSS_A_CENTER?a:a==CSS_A_FLEX_END?CSS_A_START:CSS_A_END;
                x+=aligned(a,free);
            }else if(p->style->direction)x-=b->w;
        }
        if(top&&bot){
            if(s->margin[0].t==CSS_AUTO&&s->margin[2].t==CSS_AUTO)b->margin[0]=b->margin[2]=max_f(fh,0)/2;
            else if(s->margin[0].t==CSS_AUTO)b->margin[0]=max_f(fh,0);
            y=up+b->margin[0];
            if(s->align_self!=CSS_A_AUTO&&s->align_self!=CSS_A_NORMAL&&s->margin[0].t!=CSS_AUTO)y+=aligned(s->align_self,fh);
        }else if(top)y=up+b->margin[0];
        else if(bot)y=chh-down-b->margin[2]-b->h;
        else{
            y=py+b->static_y-cy+b->margin[0];
            if(p->inner==BOX_FLEX||p->inner==BOX_GRID){
                float free=p->h-box_vpad(p)-b->h-b->margin[0]-b->margin[2];int column=p->inner==BOX_FLEX&&p->style->flex_direction>=2;
                int a=p->inner==BOX_GRID||!column?(s->align_self!=CSS_A_AUTO?s->align_self:p->style->align_items):p->style->justify_content;
                y+=aligned(a,free);
            }
        }
        b->x=x+cx-px;b->y=y+cy-py;
    }
}
/* ---- the document ---- */
static void extent(web_box_t *b,float *right,float *bottom){ /* of what is visible outside, from the border box */
    float r=b->w-b->border[1]-b->border[3],d=b->h-b->border[0]-b->border[2],bx=b->border[3],by=b->border[0];
    for(uint32_t i=0;i<b->frag_count;i++)if(b->frags[i].type==FRAG_TEXT||b->frags[i].type==FRAG_BOX){r=max_f(r,b->frags[i].x+b->frags[i].w-bx);d=max_f(d,b->frags[i].y+b->frags[i].h-by);}
    float cr=0,cd=0;
    for(web_box_t *k=b->first;k;){
        if(k->inner==BOX_INLINE&&k->first){k=k->first;continue;}
        if(k->inner!=BOX_TEXT&&k->inner!=BOX_BREAK&&k->inner!=BOX_INLINE&&k->inner!=BOX_COLUMN){
            float a,c;extent(k,&a,&c);
            if(k->style->position!=CSS_FIXED||b->is_root){if(k->style->position!=CSS_FIXED){r=max_f(r,k->x+a-bx);d=max_f(d,k->y+c-by);if(!k->out){cr=max_f(cr,k->x+k->w+k->margin[1]-bx);cd=max_f(cd,k->y+k->h+k->margin[2]-by);}}}
        }
        while(!k->next&&k->parent!=b)k=k->parent;
        k=k->next;
    }
    b->scroll_w=r;b->scroll_h=d;
    if(b->style->overflow_x!=CSS_OVERFLOW_VISIBLE&&!b->is_root&&!web_box_of_window(b)){b->scroll_w=max_f(r,cr+b->padding[1]);b->scroll_h=max_f(d,cd+b->padding[2]);*right=b->w;*bottom=b->h;}
    else{*right=max_f(b->w,r+bx);*bottom=max_f(b->h,d+by);}
    if(b->style->clip_path||b->style->clip){*right=b->w;*bottom=b->h;}
}
void web_tree_layout(web_tree_t *t){
    web_box_t *r=t->root;web_space_t sp={.avail_w=t->width,.avail_h=t->height,.force_w=t->width,.force_h=-1};
    web_layout_box(t,r,sp);
    /* The background and height:100% of the page go to the lower end of the window at least. */
    web_place_absolute(t);float x,y;extent(r,&x,&y);r->h=max_f(r->h,t->height);
}
void web_tree_free(web_tree_t *t){if(!t)return;web_arena_free(&t->arena);web_map_free(&t->boxes);free(t->absolute);free(t->widths);free(t);}
