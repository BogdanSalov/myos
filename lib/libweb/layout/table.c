/* Tables: columns from the contents, rows, spans, collapsed borders.
 * Interface: box.h. */
#include "box.h"
#include <math.h>
#include <string.h>

typedef struct {float min,max,own,fixed,pct,w,x;} column_t;
typedef struct {web_box_t *b;float y,h;} row_t;
typedef struct {web_tree_t *t;web_box_t *b;web_box_t **cells;unsigned count,cols,rows;column_t *col;row_t *row;float gap_x,gap_y;int fixed;} table_t;
static web_space_t space(float w,float h,float fw,float fh,int measure){return (web_space_t){.avail_w=w,.avail_h=h,.force_w=fw,.force_h=fh,.shrink=1,.measure=(uint8_t)measure};}
static web_box_t *next_row(const web_box_t *table,web_box_t *r){ /* in the order header, body, footer */
    static const uint8_t order[]={CSS_D_HEADER_GROUP,0,CSS_D_FOOTER_GROUP};int turn=0;web_box_t *k;
    if(r){
        if(r->parent!=table){if(r->next)return r->next;k=r->parent;}else k=r;
        turn=k->inner==BOX_GROUP&&k->style->display==CSS_D_HEADER_GROUP?0:k->inner==BOX_GROUP&&k->style->display==CSS_D_FOOTER_GROUP?2:1;k=k->next;
    }else k=table->first;
    for(;turn<3;turn++,k=table->first)for(;k;k=k->next){
        int display=k->inner==BOX_GROUP?k->style->display:0;int kind=display==CSS_D_HEADER_GROUP?0:display==CSS_D_FOOTER_GROUP?2:1;(void)order;
        if(kind!=turn)continue;
        if(k->inner==BOX_ROW)return k;
        if(k->inner==BOX_GROUP&&k->first)return k->first;
    }
    return NULL;
}
static void borders(table_t *g){ /* collapsed: each edge has the wider one, half of it lies in each cell */
    unsigned n=g->cols,m=g->rows;web_box_t **at=WEB_NEW_N(&g->t->arena,web_box_t *,(size_t)n*m+1);if(!at)return;
    for(unsigned i=0;i<g->count;i++){web_box_t *c=g->cells[i];for(unsigned r=c->row;r<c->row+c->rowspan&&r<m;r++)for(unsigned k=c->col;k<c->col+c->colspan&&k<n;k++)at[r*n+k]=c;}
    web_box_t *tb=g->b;float edge[4]={0};
#define STYLE(box,e) ((box)->style->border_style[e]>CSS_LINE_HIDDEN?(box)->style->border_width[e]:0)
    for(unsigned i=0;i<g->count;i++){
        web_box_t *c=g->cells[i];unsigned r=c->row,k=c->col,re=r+c->rowspan-1,ke=k+c->colspan-1;if(re>=m)re=m-1;
        if(ke>=n)ke=n-1;
        float w[4];for(int e=0;e<4;e++){
            web_box_t *o=e==0?(r?at[(r-1)*n+k]:NULL):e==1?(ke+1<n?at[r*n+ke+1]:NULL):e==2?(re+1<m?at[(re+1)*n+k]:NULL):(k?at[r*n+k-1]:NULL);
            float a=STYLE(c,e),z=o?STYLE(o,(e+2)%4):STYLE(tb,e),y=e==0?STYLE(c->parent,0):e==2?STYLE(c->parent,2):0;
            if(e==0&&r&&g->row[r-1].b)y=max_f(y,STYLE(g->row[r-1].b,2));
            if(e==2&&re+1<m&&g->row[re+1].b)y=max_f(y,STYLE(g->row[re+1].b,0));
            web_box_t *group=c->parent?c->parent->parent:NULL;if(group&&group->inner==BOX_GROUP){if(e==0&&c->parent->prev==NULL)y=max_f(y,STYLE(group,0));if(e==2&&c->parent->next==NULL)y=max_f(y,STYLE(group,2));}
            w[e]=max_f(max_f(a,z),y);if(!o)edge[e]=max_f(edge[e],w[e]/2);
        }
        for(int e=0;e<4;e++)c->border[e]=w[e]/2;
        c->collapsed_borders=1;
    }
#undef STYLE
    for(int e=0;e<4;e++)tb->border[e]=edge[e];
    tb->collapsed_borders=1;
}
static int start(table_t *g,web_tree_t *t,web_box_t *b){
    const css_style_t *s=b->style;*g=(table_t){.t=t,.b=b};if(!s->border_collapse){g->gap_x=css_len(&s->border_spacing_x,0);g->gap_y=css_len(&s->border_spacing_y,0);}
    unsigned cells=0;for(web_box_t *r=next_row(b,NULL);r;r=next_row(b,r)){g->rows++;for(web_box_t *c=r->first;c;c=c->next)if(!c->out)cells++;}
    g->cells=WEB_NEW_N(&t->arena,web_box_t *,cells+1);g->row=WEB_NEW_N(&t->arena,row_t,g->rows+1);
    unsigned cap=64;for(web_box_t *k=b->first;k;k=k->next){if(k->inner==BOX_COLUMN)cap+=k->colspan;else if(k->inner==BOX_COLUMN_GROUP){if(!k->first)cap+=k->colspan;for(web_box_t *c=k->first;c;c=c->next)cap+=c->colspan;}}
    for(web_box_t *r=next_row(b,NULL);r;r=next_row(b,r)){unsigned n=0;for(web_box_t *c=r->first;c;c=c->next)if(!c->out)n+=c->colspan;if(n>cap)cap=n;}
    cap=cap*2+64;if(cap>4000)cap=4000;
    unsigned *busy=WEB_NEW_N(&t->arena,unsigned,cap+1);if(!g->cells||!g->row||!busy){t->failed=1;return 0;} /* rows a column is still taken by a span */
    unsigned r=0;const web_box_t *group=NULL;
    for(web_box_t *k=next_row(b,NULL);k;k=next_row(b,k),r++){
        g->row[r].b=k;unsigned c=0;
        if(k->parent!=group){group=k->parent;if(r)memset(busy,0,cap*sizeof(*busy));}
        for(web_box_t *x=k->first;x;x=x->next){
            if(x->out){web_out_of_flow(t,x,0,0);continue;}
            while(c<cap&&busy[c])c++;
            unsigned span=x->colspan;if(c>=cap)break;
            if(c+span>cap)span=cap-c;
            x->col=(uint16_t)c;x->row=(uint16_t)r;x->colspan=(uint16_t)span;if(x->rowspan>g->rows-r)x->rowspan=(uint16_t)(g->rows-r);
            for(unsigned i=0;i<span;i++)busy[c+i]=x->rowspan;
            c+=span;if(c>g->cols)g->cols=c;
            g->cells[g->count++]=x;
        }
        for(unsigned i=0;i<cap;i++)if(busy[i])busy[i]--;
    }
    unsigned given=0;for(web_box_t *k=b->first;k;k=k->next){if(k->inner==BOX_COLUMN)given+=k->colspan;else if(k->inner==BOX_COLUMN_GROUP){if(!k->first)given+=k->colspan;for(web_box_t *c=k->first;c;c=c->next)given+=c->colspan;}}
    if(given>4000)given=4000;
    if(given>g->cols)g->cols=given;
    g->col=WEB_NEW_N(&t->arena,column_t,g->cols+1);if(!g->col){t->failed=1;return 0;}
    for(unsigned i=0;i<g->cols;i++)g->col[i].fixed=g->col[i].pct=-1;
    for(unsigned i=0;i<g->count;i++)web_edges(g->cells[i],0);
    if(s->border_collapse)borders(g);
    return 1;
}
static float all_gaps(const table_t *g){return g->cols?g->gap_x*(float)(g->cols+1):0;}
static void col_width(table_t *g,unsigned at,unsigned span,const css_len_t *w){
    for(unsigned i=at;i<at+span&&i<g->cols;i++){if(!css_is_len(w))continue;if(css_has_pct(w))g->col[i].pct=max_f(g->col[i].pct,css_len(w,100)/(float)1);else g->col[i].fixed=max_f(g->col[i].fixed,css_len(w,0));}
}
static void columns(table_t *g){ /* minimum and maximum of each */
    unsigned at=0;
    for(web_box_t *k=g->b->first;k;k=k->next){
        if(k->inner==BOX_COLUMN){col_width(g,at,k->colspan,&k->style->width);at+=k->colspan;}
        else if(k->inner==BOX_COLUMN_GROUP){if(!k->first){col_width(g,at,k->colspan,&k->style->width);at+=k->colspan;}for(web_box_t *c=k->first;c;c=c->next){col_width(g,at,c->colspan,css_is_len(&c->style->width)?&c->style->width:&k->style->width);at+=c->colspan;}}
    }
    if(g->fixed){
        for(unsigned i=0;i<g->count;i++){web_box_t *c=g->cells[i];if(c->row)continue;const css_len_t *w=&c->style->width;if(!css_is_len(w))continue;
            unsigned open=0;for(unsigned k=c->col;k<(unsigned)c->col+c->colspan;k++)if(g->col[k].fixed<0&&g->col[k].pct<0)open++;if(!open)continue;
            for(unsigned k=c->col;k<(unsigned)c->col+c->colspan;k++)if(g->col[k].fixed<0&&g->col[k].pct<0){if(css_has_pct(w))g->col[k].pct=css_len(w,100)/(float)open;else g->col[k].fixed=(web_size(g->t,c,w,0,0)-g->gap_x*(float)(c->colspan-1))/(float)open;}}
        return;
    }
    for(unsigned span=1,more=1;more;){
        more=0;unsigned next=100000;
        for(unsigned i=0;i<g->count;i++){
            web_box_t *c=g->cells[i];if(c->colspan>span){more=1;if(c->colspan<next)next=c->colspan;}if(c->colspan!=span)continue;
            float lo,hi;const css_len_t *w=&c->style->width;web_intrinsic(g->t,c,&lo,&hi);lo=c->min_w;
            if(css_is_len(&c->style->min_width)&&!css_has_pct(&c->style->min_width)){lo=max_f(lo,web_size(g->t,c,&c->style->min_width,0,0));hi=max_f(hi,lo);}
            float given=css_is_len(w)&&!css_has_pct(w)?web_size(g->t,c,w,0,0):-1;
            hi=given>=0?max_f(given,lo):max_f(hi,lo);
            if(span==1){
                column_t *k=&g->col[c->col];k->min=max_f(k->min,lo);k->max=max_f(k->max,hi);k->own=k->max;
                if(given>=0)k->fixed=max_f(k->fixed,max_f(given,lo));else if(css_is_len(w)&&css_has_pct(w))k->pct=max_f(k->pct,css_len(w,100));
                continue;
            }
            float have_lo=g->gap_x*(float)(span-1),have_hi=have_lo,weight=0,have_pct=0;unsigned open=0;float slack=0;
            for(unsigned k=c->col;k<c->col+span;k++){have_lo+=g->col[k].min;have_hi+=g->col[k].max;if(g->col[k].fixed<0){weight+=g->col[k].max;slack+=max_f(g->col[k].max-g->col[k].min,0);open++;}if(g->col[k].pct>0)have_pct+=g->col[k].pct;}
            if(css_is_len(w)&&css_has_pct(w)){float rest=css_len(w,100)-have_pct;unsigned n=0;for(unsigned k=c->col;k<c->col+span;k++)if(g->col[k].pct<0)n++;if(rest>0&&n)for(unsigned k=c->col;k<c->col+span;k++)if(g->col[k].pct<0)g->col[k].pct=rest/(float)n;}
            for(unsigned k=c->col;k<c->col+span;k++){
                float part=open&&g->col[k].fixed>=0?0:weight>0?g->col[k].max/weight:1.0f/(float)(open?open:span);
                if(lo>have_lo&&slack>0&&g->col[k].fixed<0){ /* first what the columns would like anyway */
                    float more_lo=lo-have_lo,room=max_f(g->col[k].max-g->col[k].min,0);g->col[k].min+=more_lo<=slack?more_lo*room/slack:room+(more_lo-slack)*part;
                }else if(lo>have_lo)g->col[k].min+=(lo-have_lo)*part;
                if(hi>have_hi)g->col[k].max+=(hi-have_hi)*part;
            }
        }
        if(more)span=next;
    }
    for(unsigned i=0;i<g->cols;i++){column_t *k=&g->col[i];if(k->fixed>=0){k->fixed=max_f(k->fixed,k->min);k->max=k->fixed;}k->max=max_f(k->max,k->min);}
}
void web_intrinsic_table(web_tree_t *t,web_box_t *b,float *min,float *max){
    table_t g;web_edges(b,0);if(!start(&g,t,b))return;
    g.fixed=b->style->table_layout&&css_is_len(&b->style->width);g.fixed=0;columns(&g);float lo=all_gaps(&g),hi=lo,pct=0,rest=0;
    for(unsigned i=0;i<g.cols;i++){lo+=g.col[i].min;hi+=g.col[i].max;if(g.col[i].pct>0){pct+=g.col[i].pct;hi=max_f(hi,min_f(g.col[i].own*100/max_f(g.col[i].pct,1),20000));}else rest+=g.col[i].own;}
    if(pct>0&&pct<100)hi=max_f(hi,min_f(rest*100/(100-pct),20000)+all_gaps(&g));
    for(web_box_t *k=b->first;k;k=k->next)if(k->inner==BOX_CAPTION){float a,c;web_edges(k,0);web_intrinsic(t,k,&a,&c);lo=max_f(lo,a+k->margin[1]+k->margin[3]-box_hpad(b));hi=max_f(hi,lo);}
    *min=lo;*max=hi;
}
static void share(table_t *g,float room){ /* room: for the columns alone */
    unsigned n=g->cols;if(!n)return;
    if(g->fixed){
        float rest=room;unsigned open=0;for(unsigned i=0;i<n;i++){column_t *k=&g->col[i];k->w=k->fixed>=0?k->fixed:k->pct>=0?room*k->pct/100:-1;if(k->w<0)open++;else rest-=k->w;}
        float used=room-rest;for(unsigned i=0;i<n;i++){column_t *k=&g->col[i];if(k->w<0)k->w=max_f(rest,0)/(float)open;else if(!open&&rest>0&&used>0)k->w+=rest*k->w/used;}
        return;
    }
    /* Each at its minimum, then what percentages, fixed widths and contents ask, in this order. */
    float used=0;for(unsigned i=0;i<n;i++){g->col[i].w=g->col[i].min;used+=g->col[i].w;}
    float free=room-used;
    for(int step=0;step<3&&free>0.001f;step++){
        float want=0;
        for(unsigned i=0;i<n;i++){column_t *k=&g->col[i];float goal=k->pct>=0?(step==0?room*k->pct/100:0):k->fixed>=0?(step==1?k->fixed:0):step==2?k->max:0;k->x=max_f(goal-k->w,0);want+=k->x;}
        if(want<=0)continue;
        float part=min_f(1,free/want);for(unsigned i=0;i<n;i++)g->col[i].w+=g->col[i].x*part;
        free-=want*part;
    }
    if(free>0.001f){ /* more than all want */
        float sum=0;unsigned open=0;for(unsigned i=0;i<n;i++)if(g->col[i].fixed<0&&g->col[i].pct<0){sum+=g->col[i].max;open++;}
        if(open){for(unsigned i=0;i<n;i++)if(g->col[i].fixed<0&&g->col[i].pct<0)g->col[i].w+=sum>0?free*g->col[i].max/sum:free/(float)open;return;}
        for(unsigned i=0;i<n;i++)if(g->col[i].pct<0){sum+=g->col[i].fixed;open++;}
        if(open&&sum>0){for(unsigned i=0;i<n;i++)if(g->col[i].pct<0)g->col[i].w+=free*g->col[i].fixed/sum;return;}
        for(unsigned i=0;i<n;i++)sum+=max_f(g->col[i].pct,0);
        for(unsigned i=0;i<n;i++)g->col[i].w+=sum>0?free*max_f(g->col[i].pct,0)/sum:free/(float)n;
    }
}
static int cell_align(const web_box_t *c){int v=c->style->vertical_align;return v==CSS_VA_TOP||v==CSS_VA_TEXT_TOP?0:v==CSS_VA_MIDDLE?1:v==CSS_VA_BOTTOM||v==CSS_VA_TEXT_BOTTOM?2:3;}
static void shift_cell(web_box_t *c,float dy){ /* moves the content down */
    if(dy<=0)return;
    for(web_box_t *k=c->first;k;){if(k->inner==BOX_INLINE&&k->first){k=k->first;continue;}if(k->inner!=BOX_TEXT&&k->inner!=BOX_INLINE)k->y+=dy;if(k->out)k->static_y+=dy;while(!k->next&&k->parent!=c)k=k->parent;k=k->next;}
    for(uint32_t i=0;i<c->frag_count;i++)c->frags[i].y+=dy;
    for(uint32_t i=0;i<c->line_count;i++)c->lines[i].y+=dy;
    if(c->baseline>=0)c->baseline+=dy;
    c->current=0;
}
void web_layout_table(web_tree_t *t,web_box_t *b,web_space_t sp){
    const css_style_t *s=b->style;table_t g;if(!start(&g,t,b))return;
    float w=sp.force_w>=0?sp.force_w:web_size(t,b,&s->width,sp.avail_w,0);
    if(w<0){float lo,hi;web_intrinsic(t,b,&lo,&hi);w=max_f(b->min_w,min_f(b->max_w,sp.avail_w-b->margin[1]-b->margin[3]));}else g.fixed=s->table_layout==1;
    w=web_clamp_w(t,b,w,sp.avail_w);if(!g.fixed){float lo,hi;web_intrinsic(t,b,&lo,&hi);w=max_f(w,b->min_w);}
    columns(&g);b->w=w;share(&g,max_f(w-box_hpad(b)-all_gaps(&g),0));
    if(g.fixed){float sum=0;for(unsigned i=0;i<g.cols;i++)sum+=g.col[i].w;b->w=w=max_f(w,sum+box_hpad(b)+all_gaps(&g));}
    float x=b->border[3]+b->padding[3]+g.gap_x;for(unsigned i=0;i<g.cols;i++){g.col[i].x=x;x+=g.col[i].w+g.gap_x;}
    /* Captions above. */
    float y=0;web_box_t *k;b->baseline=-1;
    for(k=b->first;k;k=k->next)if(k->inner==BOX_CAPTION&&!k->style->caption_side){web_edges(k,w);web_layout_box(t,k,space(w,-1,css_is_len(&k->style->width)?-1:max_f(w-k->margin[1]-k->margin[3],0),-1,0));k->x=k->margin[3];k->y=y+k->margin[0];y=k->y+k->h+k->margin[2];}
    float top=y;b->grid_y=top; /* the grid box begins here */
    y+=b->border[0]+b->padding[0]+(g.rows?g.gap_y:0);
    float want=sp.force_h>=0?sp.force_h:web_size(t,b,&s->height,sp.avail_h,1);{float min=web_size(t,b,&s->min_height,sp.avail_h,1);want=max_f(want,min);}
    for(unsigned r=0;r<g.rows;r++){float h=css_is_len(&g.row[r].b->style->height)&&!css_has_pct(&g.row[r].b->style->height)?css_len(&g.row[r].b->style->height,0):0;g.row[r].h=h;}
#define CELL_W(c) ({float q=g.gap_x*(float)((c)->colspan-1);for(unsigned z=(c)->col;z<(unsigned)(c)->col+(c)->colspan&&z<g.cols;z++)q+=g.col[z].w;q;})
    for(unsigned r=0;r<g.rows;r++){
        float up=0,down=0;
        for(unsigned i=0;i<g.count;i++){web_box_t *c=g.cells[i];if(c->row!=r)continue;
            web_layout_box(t,c,space(CELL_W(c),-1,CELL_W(c),-1,0));
            float h=c->h;if(c->rowspan==1){if(cell_align(c)==3){float a=c->baseline>=0?c->baseline:content_y(c);up=max_f(up,a);down=max_f(down,h-a);}else g.row[r].h=max_f(g.row[r].h,h);}}
        g.row[r].h=max_f(g.row[r].h,up+down);g.row[r].y=up; /* for a moment: the baseline */
    }
    for(unsigned i=0;i<g.count;i++){ /* spans over rows make the last ones taller */
        web_box_t *c=g.cells[i];if(c->rowspan==1)continue;
        float have=g.gap_y*(float)(c->rowspan-1);for(unsigned r=c->row;r<(unsigned)c->row+c->rowspan;r++)have+=g.row[r].h;
        if(c->h>have)for(unsigned r=c->row;r<(unsigned)c->row+c->rowspan;r++)g.row[r].h+=have>0?(c->h-have)*g.row[r].h/max_f(have-g.gap_y*(float)(c->rowspan-1),1):(c->h-have)/(float)c->rowspan;
    }
    float sum=g.rows?g.gap_y*(float)(g.rows+1):0;for(unsigned r=0;r<g.rows;r++)sum+=g.row[r].h;
    float room=want>=0?want-box_vpad(b):0;
    if(room>sum+0.01f&&g.rows){ /* percent rows, then rows without a height */
        float extra=room-sum;
        for(unsigned r=0;r<g.rows&&extra>0;r++){const css_len_t *h=&g.row[r].b->style->height;if(css_is_len(h)&&css_has_pct(h)){float add=min_f(extra,max_f(css_len(h,room)-g.row[r].h,0));g.row[r].h+=add;extra-=add;}}
        float base=0;unsigned open=0;for(unsigned r=0;r<g.rows;r++)if(!css_is_len(&g.row[r].b->style->height)){base+=g.row[r].h;open++;}
        for(unsigned r=0;r<g.rows;r++)if(!open)g.row[r].h+=extra/(float)g.rows;else if(!css_is_len(&g.row[r].b->style->height))g.row[r].h+=base>0?extra*g.row[r].h/base:extra/(float)open;
        sum=room;
    }
    float in=y;for(unsigned r=0;r<g.rows;r++){float base=g.row[r].y;g.row[r].b->baseline=base;g.row[r].y=in;in+=g.row[r].h+g.gap_y;}
    /* Rows and groups. */
    float left=b->border[3]+b->padding[3]+g.gap_x,inner=max_f(w-box_hpad(b)-2*g.gap_x,0);
    for(k=b->first;k;k=k->next){
        if(k->out){web_out_of_flow(t,k,left,y);continue;}
        if(k->inner!=BOX_GROUP)continue;
        web_edges(k,0);k->x=left;k->w=inner;k->h=0;k->y=y;int first=1;
        for(unsigned r=0;r<g.rows;r++)if(g.row[r].b->parent==k){if(first){k->y=g.row[r].y;first=0;}k->h=g.row[r].y+g.row[r].h-k->y;}
    }
    for(unsigned r=0;r<g.rows;r++){web_box_t *q=g.row[r].b;web_edges(q,0);q->w=inner;q->h=g.row[r].h;q->x=q->parent==b?left:0;q->y=g.row[r].y-(q->parent==b?0:q->parent->y);}
    for(unsigned i=0;i<g.count;i++){
        web_box_t *c=g.cells[i];web_box_t *q=c->parent;unsigned last=c->row+c->rowspan-1u;float h=g.row[last].y+g.row[last].h-g.row[c->row].y,cw=CELL_W(c),natural=c->h;
        float base=c->baseline;int pct=0;for(const web_box_t *z=c->first;z;z=z->next)if(css_has_pct(&z->style->height)&&css_is_len(&z->style->height))pct=1;
        if(pct){web_layout_box(t,c,space(cw,-1,cw,h,0));natural=h;c->h=h;}
        else c->h=h;
        int a=cell_align(c);if(!pct)shift_cell(c,a==1?(h-natural)/2:a==2?h-natural:a==3?max_f(g.row[c->row].b->baseline-(base>=0?base:content_y(c)),0):0);
        c->x=(s->direction?w-g.col[c->col].x-cw:g.col[c->col].x)-left;c->y=0;c->current=0;
        if(c->row==0&&b->baseline<0&&c->baseline>=0)b->baseline=g.row[0].y+c->baseline;
        if(c->style->position==CSS_RELATIVE){c->x+=css_len(&c->style->inset[3],cw);c->y+=css_len(&c->style->inset[0],h);}
        (void)q;
    }
#undef CELL_W
    float bottom=top+box_vpad(b)+max_f(sum,want>=0?want-box_vpad(b):0);
    b->grid_h=bottom-top;
    for(k=b->first;k;k=k->next)if(k->inner==BOX_CAPTION&&k->style->caption_side){web_edges(k,w);web_layout_box(t,k,space(w,-1,max_f(w-k->margin[1]-k->margin[3],0),-1,0));k->x=k->margin[3];k->y=bottom+k->margin[0];bottom=k->y+k->h+k->margin[2];}
    b->h=bottom;b->last_baseline=b->baseline;
    b->track_y=NULL;
}
