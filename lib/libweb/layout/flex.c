/* Flexible boxes. Interface: box.h. */
#include "box.h"
#include <math.h>
#include <string.h>

typedef struct {
    web_box_t *b;float base,hypo,main,cross,min,max,grow,shrink; /* border-box sizes */
    float before,after,cross_before,cross_after; /* margins */
    float ascent;uint8_t frozen,align,auto_start,auto_end,auto_cross_start,auto_cross_end,over,under;int order;
} item_t;
static int order_of(const web_box_t *b){return b->style->order;}
static unsigned collect(web_tree_t *t,web_box_t *b,item_t **out){
    unsigned n=0;for(web_box_t *k=b->first;k;k=k->next)if(!k->out)n++;
    item_t *v=*out=WEB_NEW_N(&t->arena,item_t,n+1);if(!v){t->failed=1;return 0;}
    unsigned m=0;int sorted=1;
    for(web_box_t *k=b->first;k;k=k->next){if(k->out)continue;v[m].b=k;v[m].order=order_of(k);if(m&&v[m].order<v[m-1].order)sorted=0;m++;}
    if(!sorted)for(unsigned i=1;i<m;i++){item_t x=v[i];unsigned j=i;while(j&&v[j-1].order>x.order){v[j]=v[j-1];j--;}v[j]=x;}
    return m;
}
static float gap_of(const css_len_t *l,float base){return l->t==CSS_NORMAL?0:max_f(css_len(l,max_f(base,0)),0);}
static web_space_t space(float w,float h,float fw,float fh,int shrink,int measure){return (web_space_t){.avail_w=w,.avail_h=h,.force_w=fw,.force_h=fh,.shrink=(uint8_t)shrink,.measure=(uint8_t)measure};}
void web_intrinsic_flex(web_tree_t *t,web_box_t *b,float *min,float *max){
    const css_style_t *s=b->style;int column=s->flex_direction>=2,n=0;float gap=gap_of(column?&s->row_gap:&s->column_gap,0),lo=0,hi=0,sum=0;
    for(web_box_t *k=b->first;k;k=k->next){
        if(k->out)continue;
        float a,c;web_edges(k,0);web_intrinsic(t,k,&a,&c);
        if(!column&&css_is_len(&k->style->flex_basis)&&!css_has_pct(&k->style->flex_basis)&&!css_is_len(&k->style->width)){
            /* A fixed basis counts, but not below the content. */
            float basis=web_size(t,k,&k->style->flex_basis,0,0);if(k->style->flex_grow>0)c=max_f(c,basis);else if(k->style->flex_shrink==0)a=c=basis;else c=max_f(basis,a);
        }
        if(!column&&k->style->flex_shrink==0&&k->style->flex_grow==0)a=max_f(a,c); /* cannot get smaller */
        float m=k->margin[1]+k->margin[3];a+=m;c+=m;
        if(column||s->flex_wrap)lo=max_f(lo,a);else lo+=a;
        if(column)hi=max_f(hi,c);else sum+=c;
        n++;
    }
    if(!column){hi=sum+gap*(float)(n>1?n-1:0);if(!s->flex_wrap)lo+=gap*(float)(n>1?n-1:0);}
    *min=lo;*max=hi;
}
static float main_margin(const item_t *i){return i->before+i->after;}
static int alignment(const web_box_t *b,const web_box_t *k){int a=k->style->align_self;if(a==CSS_A_AUTO)a=b->style->align_items;return a==CSS_A_NORMAL?CSS_A_STRETCH:a;}
/* Leading space and the space between for justify-content and align-content. */
static void distribute(int how,float free,unsigned n,int reverse,float *lead,float *between){
    *lead=*between=0;
    switch(how){
    case CSS_A_CENTER:*lead=free/2;break;
    case CSS_A_FLEX_END:*lead=free;break;
    case CSS_A_END:case CSS_A_RIGHT:*lead=reverse?0:free;break;
    case CSS_A_START:case CSS_A_LEFT:*lead=reverse?free:0;break;
    case CSS_A_BETWEEN:if(n>1&&free>0)*between=free/(float)(n-1);break;
    case CSS_A_AROUND:if(free>0){*between=free/(float)n;*lead=*between/2;}else *lead=free/2;break;
    case CSS_A_EVENLY:if(free>0)*lead=*between=free/(float)(n+1);else *lead=free/2;break;
    default:break;
    }
}
void web_layout_flex(web_tree_t *t,web_box_t *b,float cw,float ch,web_space_t sp){
    const css_style_t *s=b->style;int column=s->flex_direction>=2,reverse=s->flex_direction&1,wrap=s->flex_wrap;if(!column&&s->direction)reverse=!reverse;
    if(s->display==CSS_D_WEBKIT_BOX||s->display==CSS_D_WEBKIT_INLINE_BOX)column=s->box_orient==1||s->box_orient==3;
    float main=column?ch:cw,cross=column?cw:ch,main_gap=gap_of(column?&s->row_gap:&s->column_gap,main),cross_gap=gap_of(column?&s->column_gap:&s->row_gap,cross);
    item_t *v;unsigned n=collect(t,b,&v);if(t->failed)return;
    float ox=content_x(b),oy=content_y(b);
    for(web_box_t *k=b->first;k;k=k->next)if(k->out)web_out_of_flow(t,k,ox,oy);
    /* The limits of an automatic height. */
    float max_main=INFINITY,min_main=0;
    if(column&&main<0){float m=web_size(t,b,&s->max_height,sp.avail_h,1);if(m>=0)max_main=m-box_vpad(b);m=web_size(t,b,&s->min_height,sp.avail_h,1);if(m>=0)min_main=max_f(m-box_vpad(b),0);}
    for(unsigned i=0;i<n;i++){
        item_t *k=&v[i];web_box_t *x=k->b;const css_style_t *c=x->style;web_edges(x,cw);k->align=(uint8_t)alignment(b,x);
        int ms=column?0:3,me=column?2:1,cs=column?3:0,ce=column?1:2;
        k->before=x->margin[ms];k->after=x->margin[me];k->cross_before=x->margin[cs];k->cross_after=x->margin[ce];
        k->auto_start=c->margin[ms].t==CSS_AUTO;k->auto_end=c->margin[me].t==CSS_AUTO;k->auto_cross_start=c->margin[cs].t==CSS_AUTO;k->auto_cross_end=c->margin[ce].t==CSS_AUTO;
        k->grow=c->flex_grow;k->shrink=c->flex_shrink;
        const css_len_t *basis=&c->flex_basis,*size=column?&c->height:&c->width;if(basis->t==CSS_AUTO)basis=size;
        float pad=column?box_vpad(x):box_hpad(x);
        /* A stretched item has a definite cross size. */
        float fixed_cross=web_size(t,x,column?&c->width:&c->height,cross,!column);
        int stretch=k->align==CSS_A_STRETCH&&!k->auto_cross_start&&!k->auto_cross_end&&(column?c->width.t:c->height.t)==CSS_AUTO;
        if(fixed_cross<0&&stretch&&!wrap&&cross>=0)fixed_cross=max_f(cross-k->cross_before-k->cross_after,column?box_hpad(x):box_vpad(x));
        if(fixed_cross>=0)fixed_cross=column?web_clamp_w(t,x,fixed_cross,cw):web_clamp_h(t,x,fixed_cross,ch);
        float base=web_size(t,x,basis,main,column);
        if(base<0&&c->ratio>0&&fixed_cross>=0&&x->inner!=BOX_REPLACED)base=column?(c->box_sizing?fixed_cross/c->ratio:(fixed_cross-box_hpad(x))/c->ratio+pad):(c->box_sizing?fixed_cross*c->ratio:(fixed_cross-box_vpad(x))*c->ratio+pad);
        float min_content=-1;
        if(!column){
            if(base<0){
                if(x->inner==BOX_REPLACED){web_space_t q=space(cw,ch,-1,stretch?-1:-1,1,1);if(fixed_cross>=0&&x->ratio>0)q.force_h=fixed_cross;float w,h;web_replaced_size(t,x,q,&w,&h);base=w;}
                else{float lo,hi;web_intrinsic(t,x,&lo,&hi);base=basis->t==CSS_MIN_CONTENT?x->min_w:basis->t==CSS_FIT_CONTENT?max_f(x->min_w,min_f(x->max_w,cw)):x->max_w;}
            }
        }else if(base<0){
            float w=fixed_cross;if(w<0){w=x->inner==BOX_REPLACED?-1:web_clamp_w(t,x,web_shrink_width(t,x,cw),cw);}
            web_space_t q=space(cw,-1,w,-1,1,1);
            css_style_t *own=(css_style_t *)(uintptr_t)c;css_len_t keep=own->height,low=own->min_height,high=own->max_height;
            own->height=own->min_height=(css_len_t){.t=CSS_AUTO};own->max_height=(css_len_t){.t=CSS_NONE}; /* the content itself */
            web_layout_box(t,x,q);own->height=keep;own->min_height=low;own->max_height=high;base=min_content=x->h;
            for(unsigned z=0;z<4;z++)x->cache[z].space.avail_w=-7;x->current=0; /* measured under other rules */
        }
        k->base=max_f(base,pad);
        float lo=web_size(t,x,column?&c->min_height:&c->min_width,main,column),hi=web_size(t,x,column?&c->max_height:&c->max_width,main,column);
        if(lo<0){
            lo=0;
            if((column?c->overflow_y:c->overflow_x)==CSS_OVERFLOW_VISIBLE||(column?c->overflow_y:c->overflow_x)==CSS_OVERFLOW_CLIP){ /* not below its content */
                float given=web_size(t,x,size,main,column),content;
                if(column){
                    if(min_content<0&&k->shrink>0&&main>=0){web_space_t q=space(cw,-1,fixed_cross>=0?fixed_cross:-1,-1,1,1);css_style_t *own=(css_style_t *)(uintptr_t)c;css_len_t keep=own->height;own->height=(css_len_t){.t=CSS_AUTO};web_layout_box(t,x,q);own->height=keep;min_content=x->h;for(unsigned z=0;z<4;z++)x->cache[z].space.avail_w=-7;x->current=0;}
                    content=min_content<0?0:min_content;
                }else{
                    float a,d;web_intrinsic(t,x,&a,&d);content=x->min_w;
                    if(x->inner==BOX_REPLACED){content=k->base;if(css_is_len(&c->width)&&css_has_pct(&c->width))content=min_f(content,x->max_w);}
                }
                lo=given>=0?min_f(given,content):content;if(hi>=0)lo=min_f(lo,hi);
            }
        }
        k->min=max_f(lo,pad);k->max=hi<0?INFINITY:max_f(hi,k->min);k->hypo=max_f(k->min,min_f(k->max,k->base));
    }
    /* Lines. */
    float y=0,used_main=0;unsigned line_count=0,first=0;
    typedef struct {unsigned from,to;float cross,y,ascent;} line_t;line_t *lines=WEB_NEW_N(&t->arena,line_t,n+1);if(!lines){t->failed=1;return;}
    while(first<n){
        unsigned end=first;float sum=0;
        for(;end<n;end++){float add=v[end].hypo+main_margin(&v[end])+(end>first?main_gap:0);if(wrap&&end>first&&sum+add>(main>=0?main:max_main)+0.02f)break;sum+=add;}
        lines[line_count++]=(line_t){.from=first,.to=end};used_main=max_f(used_main,sum);first=end;
    }
    if(main<0)main=max_f(min_main,min_f(max_main,used_main));
    for(unsigned l=0;l<line_count;l++){ /* flexible lengths */
        line_t *q=&lines[l];float gaps=main_gap*(float)(q->to-q->from-1),sum=gaps;
        for(unsigned i=q->from;i<q->to;i++)sum+=v[i].hypo+main_margin(&v[i]);
        int growing=sum<main;float initial=main-gaps;
        for(unsigned i=q->from;i<q->to;i++){
            item_t *k=&v[i];k->main=k->hypo;k->frozen=(growing?k->grow:k->shrink)==0||(growing?k->base>k->hypo:k->base<k->hypo);
            initial-=(k->frozen?k->main:k->base)+main_margin(k);
        }
        for(;;){
            float rest=main-gaps,factors=0,scaled=0;unsigned open=0;
            for(unsigned i=q->from;i<q->to;i++){item_t *k=&v[i];rest-=(k->frozen?k->main:k->base)+main_margin(k);if(!k->frozen){open++;factors+=growing?k->grow:k->shrink;scaled+=k->shrink*max_f(k->base-(column?box_vpad(k->b):box_hpad(k->b)),0);}}
            if(!open)break;
            if(factors<1&&fabsf(initial*factors)<fabsf(rest))rest=initial*factors;
            float violation=0;
            for(unsigned i=q->from;i<q->to;i++){
                item_t *k=&v[i];if(k->frozen)continue;
                float w=k->base;
                if(growing)w+=factors>0?rest*k->grow/factors:0;
                else if(scaled>0)w+=rest*k->shrink*max_f(k->base-(column?box_vpad(k->b):box_hpad(k->b)),0)/scaled;
                float c=max_f(k->min,min_f(k->max,w));k->under=c>w;k->over=c<w;violation+=c-w;k->main=c;
            }
            int all=fabsf(violation)<1e-4f;
            for(unsigned i=q->from;i<q->to;i++){item_t *k=&v[i];if(!k->frozen&&(all||(violation>0?k->under:k->over)))k->frozen=1;}
        }
        /* Cross sizes. */
        float tall=0,up=0,down=0;
        for(unsigned i=q->from;i<q->to;i++){
            item_t *k=&v[i];web_box_t *x=k->b;const css_style_t *c=x->style;float other=cross>=0?max_f(cross-k->cross_before-k->cross_after,0):-1;
            int stretch=k->align==CSS_A_STRETCH&&!k->auto_cross_start&&!k->auto_cross_end&&(column?c->width.t:c->height.t)==CSS_AUTO;
            web_space_t z;
            if(column){
                float w=web_size(t,x,&c->width,cw,0);if(w<0){if(stretch&&!wrap)w=other;else if(x->inner!=BOX_REPLACED)w=web_shrink_width(t,x,cw);}
                if(w>=0)w=max_f(web_clamp_w(t,x,w,cw),box_hpad(x));
                z=space(cw,main,w,k->main,1,1);
            }else{
                float h=-1;if(stretch&&!wrap&&cross>=0)h=max_f(web_clamp_h(t,x,other,ch),box_vpad(x));
                z=space(cw,ch,k->main,h,1,1);
            }
            web_layout_box(t,x,z);k->cross=column?x->w:x->h;
            float outer=k->cross+k->cross_before+k->cross_after;
            if(k->align==CSS_A_BASELINE&&!column){float a=(x->baseline>=0?x->baseline:x->h)+k->cross_before;k->ascent=a;up=max_f(up,a);down=max_f(down,outer-a);}
            else tall=max_f(tall,outer);
        }
        q->cross=max_f(tall,up+down);q->ascent=up;
        if(!wrap&&cross>=0)q->cross=cross;
        q->y=y;y+=q->cross+cross_gap;
    }
    if(line_count)y-=cross_gap;
    float total=y,cross_size=cross>=0?cross:total;
    if(cross<0&&!column){ /* a minimum height makes room too */
        float h=web_clamp_h(t,b,total+box_vpad(b),sp.avail_h)-box_vpad(b);if(h>total)cross_size=h;else if(!wrap&&h<total)cross_size=max_f(h,0);
        if(!wrap&&line_count)lines[0].cross=cross_size;
    }
    float lead=0,between=0;
    if(wrap&&line_count){
        float free=cross_size-total;int how=s->align_content;
        if(how==CSS_A_NORMAL||how==CSS_A_STRETCH){if(free>0)for(unsigned l=0;l<line_count;l++){lines[l].cross+=free/(float)line_count;lines[l].y+=free/(float)line_count*(float)l;}}
        else{distribute(how,free,line_count,wrap==2,&lead,&between);for(unsigned l=0;l<line_count;l++)lines[l].y+=lead+between*(float)l;}
    }
    for(unsigned l=0;l<line_count;l++){ /* places */
        line_t *q=&lines[l];float free=main-main_gap*(float)(q->to-q->from-1);unsigned autos=0,count=q->to-q->from;
        for(unsigned i=q->from;i<q->to;i++){free-=v[i].main+main_margin(&v[i]);autos+=v[i].auto_start+v[i].auto_end;}
        float at=0,step=0;if(!autos||free<=0)distribute(s->justify_content,free,count,reverse,&at,&step);
        for(unsigned i=q->from;i<q->to;i++){
            item_t *k=&v[i];web_box_t *x=k->b;float before=k->before,after=k->after;const css_style_t *c=x->style;
            if(autos&&free>0){if(k->auto_start)before+=free/(float)autos;if(k->auto_end)after+=free/(float)autos;}
            int stretch=k->align==CSS_A_STRETCH&&!k->auto_cross_start&&!k->auto_cross_end&&(column?c->width.t:c->height.t)==CSS_AUTO;
            float room=q->cross-k->cross_before-k->cross_after;
            float want=stretch?max_f(column?web_clamp_w(t,x,room,cw):web_clamp_h(t,x,room,ch),column?box_hpad(x):box_vpad(x)):k->cross;
            web_space_t z=column?space(cw,main,want,k->main,1,0):space(cw,stretch?want:ch,k->main,want,1,0);
            /* An automatic height stays automatic: percentages inside do not count against it. */
            if(!column&&!stretch){z.force_h=-1;z.avail_h=ch;}
            web_layout_box(t,x,z);k->cross=column?x->w:x->h;
            x->margin[column?0:3]=before;x->margin[column?2:1]=after;
            float off=k->cross_before,rest=q->cross-k->cross-k->cross_before-k->cross_after;int flip=wrap==2,a=k->align;
            if(k->auto_cross_start||k->auto_cross_end){if(rest>0)off+=k->auto_cross_start&&k->auto_cross_end?rest/2:k->auto_cross_start?rest:0;}
            else if(a==CSS_A_CENTER)off+=rest/2;
            else if(a==CSS_A_END||a==CSS_A_SELF_END||a==CSS_A_RIGHT||(a==CSS_A_FLEX_END)!=(flip&&(a==CSS_A_FLEX_END||a==CSS_A_FLEX_START||a==CSS_A_STRETCH)))off+=rest;
            else if(a==CSS_A_BASELINE&&!column)off+=q->ascent-k->ascent;
            if(column&&s->direction&&a!=CSS_A_CENTER)off=q->cross-k->cross-off;
            float lead_in=reverse?after:before,lead_out=reverse?before:after;at+=lead_in;float mpos=reverse?main-at-k->main:at,cpos=flip?cross_size-q->y-q->cross+off:q->y+off;
            x->x=ox+(column?cpos:mpos);x->y=oy+(column?mpos:cpos);at+=k->main+lead_out+main_gap+step;
            if(c->position==CSS_RELATIVE){
                if(c->inset[3].t!=CSS_AUTO)x->x+=css_len(&c->inset[3],cw);else if(c->inset[1].t!=CSS_AUTO)x->x-=css_len(&c->inset[1],cw);
                if(c->inset[0].t!=CSS_AUTO)x->y+=css_len(&c->inset[0],max_f(ch,0));else if(c->inset[2].t!=CSS_AUTO)x->y-=css_len(&c->inset[2],max_f(ch,0));
            }
            if(l==0&&(i==q->from||(k->align==CSS_A_BASELINE&&b->baseline<0)))b->baseline=x->y+(x->baseline>=0?x->baseline:x->h);
        }
    }
    b->last_baseline=b->baseline;
    b->h=(column?main:cross_size)+box_vpad(b);
}
