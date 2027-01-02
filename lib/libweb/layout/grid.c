/* Grid layout: tracks, placement, track sizing, alignment. Interface: box.h. */
#include "box.h"
#include <math.h>
#include <string.h>

enum { COLS, ROWS };
typedef struct {css_breadth_t min,max;float base,limit,pos,plan;uint8_t infinite,collapsed;} track_t;
typedef struct {web_box_t *b;int at[2],span[2];uint8_t fixed[2];int order;} cell_t;
typedef struct {track_t *v;unsigned n,capacity;int first;const css_tracks_t *given;unsigned repeats;float gap;} axis_t; /* first: number of implicit tracks in front */
typedef struct {web_tree_t *t;web_box_t *b;axis_t axis[2];cell_t *items;unsigned count;float cw,ch;unsigned char *taken;unsigned taken_rows,taken_cols;} grid_t;
#define MAX_TRACKS 1000

static float gap_of(const css_len_t *l,float base){return l->t==CSS_NORMAL?0:max_f(css_len(l,max_f(base,0)),0);}
static float breadth(const css_breadth_t *b,float base){return b->t==CSS_TRACK_LEN&&!(css_has_pct(&b->len)&&base<0)?max_f(css_len(&b->len,base),0):-1;}
static unsigned explicit_count(const axis_t *a){const css_tracks_t *g=a->given;return !g?0:g->auto_repeat?g->count+g->repeat_n*(a->repeats-1):g->count;}
static unsigned repeats(const css_tracks_t *g,float room,float min_room,float gap){ /* of auto-fill */
    if(!g||!g->auto_repeat)return 1;
    float fixed=0,turn=0;
    for(unsigned i=0;i<g->count;i++){
        float w=breadth(&g->tracks[i].max,room);if(w<0)w=breadth(&g->tracks[i].min,room);else w=max_f(w,breadth(&g->tracks[i].min,room));
        if(w<0)w=0;
        if(i>=g->repeat_at&&i<g->repeat_at+g->repeat_n)turn+=max_f(w,1)+gap;else fixed+=w+gap;
    }
    if(room<0){if(min_room<=0||turn<=0)return 1;float n=ceilf((min_room+gap-fixed)/turn-0.001f);return n<1?1:n>MAX_TRACKS/2?MAX_TRACKS/2:(unsigned)n;}
    float n=turn>0?floorf((room+gap-fixed)/turn+0.001f):1;return n<1?1:n>MAX_TRACKS/2?MAX_TRACKS/2:(unsigned)n;
}
static const css_track_t *explicit_track(const axis_t *a,unsigned i){
    const css_tracks_t *g=a->given;if(!g->auto_repeat)return &g->tracks[i];
    if(i<g->repeat_at)return &g->tracks[i];
    unsigned in=g->repeat_n*a->repeats;if(i<g->repeat_at+in)return &g->tracks[g->repeat_at+(i-g->repeat_at)%g->repeat_n];
    return &g->tracks[i-in+g->repeat_n];
}
/* ---- names of lines ---- */
static int name_is(const char *name,const char *want,const char *suffix){size_t n=strlen(want);return !strncmp(name,want,n)&&!strcmp(name+n,suffix);}
static int named_line(const grid_t *g,int axis,const char *name,const char *suffix,int nth){ /* 0-based, -1: none */
    const axis_t *a=&g->axis[axis];int seen=0,last=-1;
    for(const css_line_name_t *n=a->given?a->given->names:NULL;n;n=n->next){
        int whole=!*suffix?!strcmp(n->name,name):name_is(n->name,name,suffix);if(!whole)continue;
        const css_tracks_t *t=a->given;unsigned l=(unsigned)n->line,turns=1,step=0;
        if(t->auto_repeat){if(l>=t->repeat_at+t->repeat_n)l+=t->repeat_n*(a->repeats-1);else if(l>=t->repeat_at){turns=a->repeats;step=t->repeat_n;}}
        for(unsigned k=0;k<turns;k++){last=(int)(l+k*step);if(++seen==nth)return last;}
    }
    return nth<0?last:-1;
}
static int area(const grid_t *g,int axis,const char *name,int end){
    const css_areas_t *m=g->b->style->grid_areas;int lo=-1,hi=-1;
    for(unsigned r=0;m&&r<m->rows;r++)for(unsigned c=0;c<m->cols;c++)if(m->cells[r*m->cols+c]&&!strcmp(m->cells[r*m->cols+c],name)){int i=(int)(axis==COLS?c:r);if(lo<0||i<lo)lo=i;if(i+1>hi)hi=i+1;}
    return end?hi:lo;
}
static int find_line(const grid_t *g,int axis,const css_grid_line_t *l,int end){ /* -1000000: not given */
    int n=(int)explicit_count(&g->axis[axis]);const css_areas_t *m=g->b->style->grid_areas;if(m){int k=(int)(axis==COLS?m->cols:m->rows);if(k>n)n=k;}
    if(l->name&&!l->span){
        int k=area(g,axis,l->name,end);if(k>=0&&!l->line)return k;
        k=named_line(g,axis,l->name,l->line?"":end?"-end":"-start",l->line?l->line:1);if(k>=0)return k;
        k=named_line(g,axis,l->name,"",l->line?l->line:1);if(k>=0)return k;
        /* name-start and name-end of an area */
        size_t z=strlen(l->name);char b[128];if(z<sizeof(b)){strcpy(b,l->name);if(z>6&&!strcmp(b+z-6,"-start")){b[z-6]=0;k=area(g,axis,b,0);}else if(z>4&&!strcmp(b+z-4,"-end")){b[z-4]=0;k=area(g,axis,b,1);}if(k>=0)return k;}
        return n+(l->line?l->line:1)-0;
    }
    if(l->line>0)return l->line-1;
    if(l->line<0)return n+1+l->line;
    return -1000000;
}
static void resolve(grid_t *g,cell_t *c,int axis){
    const css_style_t *s=c->b->style;const css_grid_line_t *a=&s->grid_line[axis==COLS?2:0],*z=a+1;const int none=-1000000;
    int from=find_line(g,axis,a,0),to=find_line(g,axis,z,1),span=a->span?a->span:z->span?z->span:1;
    if(from!=none&&to!=none){if(to<from){int k=to;to=from;from=k;}if(to==from)to=from+1;}
    else if(from!=none){to=from+(z->span?z->span:1);if(z->span&&z->name){int k=named_line(g,axis,z->name,"",1);if(k>from)to=k;}}
    else if(to!=none)from=to-(a->span?a->span:1);
    else{c->fixed[axis]=0;c->at[axis]=0;c->span[axis]=span>MAX_TRACKS?MAX_TRACKS:span;return;}
    c->fixed[axis]=1;c->at[axis]=from;c->span[axis]=to-from>MAX_TRACKS?MAX_TRACKS:to-from;
}
/* ---- placement ---- */
static int room_for(grid_t *g,unsigned rows,unsigned cols){
    if(rows<=g->taken_rows&&cols<=g->taken_cols)return 1;
    unsigned r=rows>g->taken_rows?rows*2:g->taken_rows,c=cols>g->taken_cols?cols:g->taken_cols;if((size_t)r*c>4000000)return 0;
    unsigned char *k=web_arena_alloc(&g->t->arena,(size_t)r*c);if(!k)return 0;
    for(unsigned i=0;i<g->taken_rows;i++)memcpy(k+(size_t)i*c,g->taken+(size_t)i*g->taken_cols,g->taken_cols);
    g->taken=k;g->taken_rows=r;g->taken_cols=c;return 1;
}
static int is_free(const grid_t *g,int r,int c,int rs,int cs){
    for(int i=r;i<r+rs&&i<(int)g->taken_rows;i++)for(int j=c;j<c+cs&&j<(int)g->taken_cols;j++)if(g->taken[(size_t)i*g->taken_cols+(size_t)j])return 0;
    return 1;
}
static void take(grid_t *g,const cell_t *c){
    if(!room_for(g,(unsigned)(c->at[ROWS]+c->span[ROWS]),(unsigned)(c->at[COLS]+c->span[COLS])))return;
    for(int i=c->at[ROWS];i<c->at[ROWS]+c->span[ROWS];i++)memset(g->taken+(size_t)i*g->taken_cols+(size_t)c->at[COLS],1,(size_t)c->span[COLS]);
}
static void place(grid_t *g){
    int flow=g->b->style->grid_flow,column=flow&1,dense=flow&2,major=column?COLS:ROWS,minor=column?ROWS:COLS,low[2]={0,0},n[2];
    for(int a=0;a<2;a++){n[a]=(int)explicit_count(&g->axis[a]);const css_areas_t *m=g->b->style->grid_areas;if(m){int k=(int)(a==COLS?m->cols:m->rows);if(k>n[a])n[a]=k;}}
    for(unsigned i=0;i<g->count;i++)for(int a=0;a<2;a++){resolve(g,&g->items[i],a);if(g->items[i].fixed[a]&&g->items[i].at[a]<low[a])low[a]=g->items[i].at[a];}
    if(low[0]<-MAX_TRACKS)low[0]=-MAX_TRACKS;
    if(low[1]<-MAX_TRACKS)low[1]=-MAX_TRACKS;
    for(int a=0;a<2;a++){g->axis[a].first=-low[a];n[a]-=low[a];}
    for(unsigned i=0;i<g->count;i++)for(int a=0;a<2;a++){
        cell_t *c=&g->items[i];
        if(c->fixed[a]){c->at[a]-=low[a];if(c->at[a]<0){c->span[a]+=c->at[a];c->at[a]=0;if(c->span[a]<1)c->span[a]=1;}if(c->at[a]>MAX_TRACKS)c->at[a]=MAX_TRACKS;if(c->at[a]+c->span[a]>n[a])n[a]=c->at[a]+c->span[a];}
        else if(a==minor&&c->span[a]>n[a])n[a]=c->span[a];
    }
    if(n[minor]<1)n[minor]=1;
    for(unsigned i=0;i<g->count;i++)if(g->items[i].fixed[0]&&g->items[i].fixed[1])take(g,&g->items[i]);
#define FREE(M,m,c) (major==ROWS?is_free(g,M,m,(c)->span[ROWS],(c)->span[COLS]):is_free(g,m,M,(c)->span[ROWS],(c)->span[COLS]))
    for(unsigned i=0;i<g->count;i++){ /* locked to a row (or a column) */
        cell_t *c=&g->items[i];if(!c->fixed[major]||c->fixed[minor])continue;
        int k=0;while(!FREE(c->at[major],k,c)&&k<MAX_TRACKS)k++;
        c->at[minor]=k;if(k+c->span[minor]>n[minor])n[minor]=k+c->span[minor];
        take(g,c);
    }
    int M=0,m=0;
    for(unsigned i=0;i<g->count;i++){
        cell_t *c=&g->items[i];if(c->fixed[major])continue;
        if(dense)M=m=0;
        if(c->fixed[minor]){if(!dense&&c->at[minor]<m)M++;m=c->at[minor];while(!FREE(M,m,c)&&M<MAX_TRACKS*4)M++;}
        else for(;M<MAX_TRACKS*4;M++,m=0){while(m+c->span[minor]<=n[minor]&&!FREE(M,m,c))m++;if(m+c->span[minor]<=n[minor])break;}
        c->at[major]=M;c->at[minor]=m;take(g,c);
    }
#undef FREE
    for(unsigned i=0;i<g->count;i++)for(int a=0;a<2;a++)if(g->items[i].at[a]+g->items[i].span[a]>n[a])n[a]=g->items[i].at[a]+g->items[i].span[a];
    for(int a=0;a<2;a++){
        axis_t *x=&g->axis[a];const css_tracks_t *other=a==COLS?g->b->style->grid_auto_columns:g->b->style->grid_auto_rows;unsigned have=explicit_count(x);
        if(n[a]>MAX_TRACKS*8)n[a]=MAX_TRACKS*8;
        x->n=(unsigned)n[a];x->v=WEB_NEW_N(&g->t->arena,track_t,x->n+1);if(!x->v){g->t->failed=1;return;}
        for(unsigned i=0;i<x->n;i++){
            int e=(int)i-x->first;css_track_t t={.min={.t=CSS_TRACK_AUTO},.max={.t=CSS_TRACK_AUTO}};
            if(e>=0&&e<(int)have)t=*explicit_track(x,(unsigned)e);
            else if(other&&other->count){int k=e<0?(int)other->count-1-((-e-1)%(int)other->count):(e-(int)have)%(int)other->count;t=other->tracks[k];}
            x->v[i].min=t.min;x->v[i].max=t.max;
        }
        if(x->given&&x->given->auto_repeat==2){ /* auto-fit: empty turns fold */
            unsigned from=x->given->repeat_at+(unsigned)x->first,to=from+x->given->repeat_n*x->repeats;
            for(unsigned i=from;i<to&&i<x->n;i++){int used=0;for(unsigned k=0;k<g->count;k++)if(g->items[k].at[a]<=(int)i&&g->items[k].at[a]+g->items[k].span[a]>(int)i)used=1;x->v[i].collapsed=!used;}
        }
    }
}
/* ---- track sizes ---- */
static float gaps(const axis_t *a,int from,int span){int n=0;for(int i=from+1;i<from+span&&i<(int)a->n;i++)if(!a->v[i].collapsed)n++;return a->gap*(float)n;}
static float extent(const axis_t *a,int from,int span){float w=gaps(a,from,span);for(int i=from;i<from+span&&i<(int)a->n;i++)w+=a->v[i].base;return w;}
static web_space_t space(float w,float h,float fw,float fh,int measure){return (web_space_t){.avail_w=w,.avail_h=h,.force_w=fw,.force_h=fh,.shrink=1,.measure=(uint8_t)measure};}
static int self(const grid_t *g,const web_box_t *k,int axis){int a=axis==COLS?k->style->justify_self:k->style->align_self;if(a==CSS_A_AUTO)a=axis==COLS?g->b->style->justify_items:g->b->style->align_items;return a;}
static int stretched(const grid_t *g,const web_box_t *k,int axis){
    int a=self(g,k,axis);if(a!=CSS_A_STRETCH&&a!=CSS_A_NORMAL)return 0;
    if(k->inner==BOX_REPLACED&&a==CSS_A_NORMAL)return 0;
    if(a==CSS_A_NORMAL&&k->style->ratio>0&&axis==ROWS)return 0;
    const css_style_t *s=k->style;return axis==COLS?s->width.t==CSS_AUTO&&s->margin[1].t!=CSS_AUTO&&s->margin[3].t!=CSS_AUTO:s->height.t==CSS_AUTO&&s->margin[0].t!=CSS_AUTO&&s->margin[2].t!=CSS_AUTO;
}
static float item_width(const grid_t *g,web_box_t *k,float room){ /* border box in its columns; -1: its own rules */
    if(!stretched(g,k,COLS))return -1;
    return max_f(web_clamp_w(g->t,k,max_f(room-k->margin[1]-k->margin[3],0),room),box_hpad(k));
}
static void contribution(grid_t *g,const cell_t *c,int axis,float *min,float *lo,float *hi){ /* minimum, min-content and max-content, with margins */
    web_box_t *k=c->b;const css_style_t *s=k->style;
    if(axis==COLS){
        web_edges(k,0);web_intrinsic(g->t,k,lo,hi);float m=k->margin[1]+k->margin[3];*min=*lo;
        if(s->overflow_x!=CSS_OVERFLOW_VISIBLE&&s->overflow_x!=CSS_OVERFLOW_CLIP&&s->min_width.t==CSS_AUTO&&!css_is_len(&s->width))*min=box_hpad(k);
        else if(!css_is_len(&s->width)||css_has_pct(&s->width)){if(css_is_len(&s->min_width))*min=max_f(web_size(g->t,k,&s->min_width,-1,0),box_hpad(k));}
        *min+=m;*lo+=m;*hi+=m;
    }else{
        float w=extent(&g->axis[COLS],c->at[COLS],c->span[COLS]);web_edges(k,w);float fw=item_width(g,k,w);
        web_layout_box(g->t,k,space(w,-1,fw,-1,1));float h=k->h+k->margin[0]+k->margin[2];*lo=*hi=*min=h;
        if(s->overflow_y!=CSS_OVERFLOW_VISIBLE&&s->overflow_y!=CSS_OVERFLOW_CLIP&&s->min_height.t==CSS_AUTO&&!css_is_len(&s->height))*min=box_vpad(k)+k->margin[0]+k->margin[2];
        else if(!css_is_len(&s->height)&&css_is_len(&s->min_height)&&!css_has_pct(&s->min_height))*min=min_f(h,max_f(web_size(g->t,k,&s->min_height,-1,1),box_vpad(k))+k->margin[0]+k->margin[2]);
    }
}
static int intrinsic_min(const track_t *t){return t->min.t!=CSS_TRACK_LEN;}
/* Gives `extra` to the tracks that `in` names; those with `limited` stop at their limit first. */
static void spread(axis_t *a,int from,int span,float extra,int what){ /* what: 0 base of auto minimums, 1 min-content, 2 max-content, 3 limit */
    if(extra<=0)return;
    unsigned char in[64];int n=0,small=span>64?64:span;
    for(int i=0;i<small;i++){track_t *t=&a->v[from+i];in[i]=what==3?(t->max.t!=CSS_TRACK_LEN&&t->max.t!=CSS_TRACK_FR):what==0?intrinsic_min(t):what==1?(t->min.t==CSS_TRACK_MIN||t->min.t==CSS_TRACK_MAX):t->min.t==CSS_TRACK_MAX;t->plan=0;n+=in[i];}
    if(!n)return;
    float rest=extra;
    if(what!=3)for(int turn=0;turn<small&&rest>0.001f;turn++){ /* up to the limits */
        int open=0;for(int i=0;i<small;i++){track_t *t=&a->v[from+i];if(in[i]&&!t->infinite&&t->base+t->plan<t->limit-0.001f)open++;else if(in[i]&&t->infinite)open++;}
        if(!open)break;
        float share=rest/(float)open;int capped=0;
        for(int i=0;i<small;i++){track_t *t=&a->v[from+i];if(!in[i])continue;float add=t->infinite?share:min_f(share,t->limit-t->base-t->plan);if(add<=0)continue;t->plan+=add;rest-=add;if(add<share)capped=1;}
        if(!capped)break;
    }
    if(rest>0.001f)for(int i=0;i<small;i++)if(in[i])a->v[from+i].plan+=rest/(float)n;
    for(int i=0;i<small;i++)if(in[i]){if(what==3)a->v[from+i].limit+=a->v[from+i].plan;else a->v[from+i].base+=a->v[from+i].plan;}
}
static void size_tracks(grid_t *g,int axis,float room,int mode){ /* mode: 0 normal, 1 min-content, 2 max-content of the container */
    axis_t *a=&g->axis[axis];
    for(unsigned i=0;i<a->n;i++){
        track_t *t=&a->v[i];t->base=max_f(breadth(&t->min,room),0);float hi=t->max.t==CSS_TRACK_LEN?breadth(&t->max,room):-1;
        if(t->min.t==CSS_TRACK_LEN&&breadth(&t->min,room)<0)t->min.t=CSS_TRACK_AUTO;
        if(t->max.t==CSS_TRACK_LEN&&hi<0)t->max.t=CSS_TRACK_AUTO;
        t->infinite=hi<0;t->limit=hi<0?0:max_f(hi,t->base);if(t->collapsed){t->base=t->limit=0;t->infinite=0;t->min=t->max=(css_breadth_t){.t=CSS_TRACK_LEN};}
    }
    /* Items by span; those over flexible tracks last. */
    int most=1;for(unsigned i=0;i<g->count;i++)if(g->items[i].span[axis]>most)most=g->items[i].span[axis];
    for(int turn=0;turn<2;turn++)for(int span=1;span<=most;span++)for(unsigned i=0;i<g->count;i++){
        cell_t *c=&g->items[i];if(c->span[axis]!=span)continue;
        int flex=0,needs=0,sized=0;for(int k=c->at[axis];k<c->at[axis]+span;k++){track_t *t=&a->v[k];if(t->max.t==CSS_TRACK_FR)flex=1;if(intrinsic_min(t)||(t->max.t!=CSS_TRACK_LEN&&t->max.t!=CSS_TRACK_FR))needs=1;else sized=1;}
        (void)sized;if(flex!=turn||!needs)continue;
        float min,lo,hi;contribution(g,c,axis,&min,&lo,&hi);
        float between=gaps(a,c->at[axis],span);
        if(span==1){
            track_t *t=&a->v[c->at[axis]];
            if(t->min.t==CSS_TRACK_MIN)t->base=max_f(t->base,lo);
            else if(t->min.t==CSS_TRACK_MAX)t->base=max_f(t->base,hi);
            else if(t->min.t==CSS_TRACK_AUTO){
                float want=mode==1?lo:mode==2?hi:min;
                /* The automatic minimum is not above a fixed maximum. */
                if(mode!=2&&t->max.t==CSS_TRACK_LEN)want=min_f(want,max_f(t->limit,0));
                if(mode==2&&t->max.t==CSS_TRACK_FR)want=lo;
                t->base=max_f(t->base,want);
            }
            if(t->max.t==CSS_TRACK_MIN)t->limit=max_f(t->limit,lo);
            else if(t->max.t==CSS_TRACK_MAX||t->max.t==CSS_TRACK_AUTO)t->limit=max_f(t->limit,hi);
            else if(t->max.t==CSS_TRACK_FIT){float cap=css_len(&t->max.len,max_f(room,0));t->limit=max_f(t->limit,max_f(min_f(hi,cap),t->base));}
            if(t->infinite==1&&t->max.t!=CSS_TRACK_FR)t->infinite=2; /* known now */
            t->limit=max_f(t->limit,t->base);
        }else{
            float have=between;for(int k=c->at[axis];k<c->at[axis]+span;k++){have+=a->v[k].base;if(a->v[k].infinite==2)a->v[k].infinite=0;}
            if(flex){float fr=0;for(int k=c->at[axis];k<c->at[axis]+span;k++)if(a->v[k].max.t==CSS_TRACK_FR)fr+=a->v[k].max.fr;
                float extra=min-have;if(extra>0)for(int k=c->at[axis];k<c->at[axis]+span;k++)if(a->v[k].max.t==CSS_TRACK_FR&&intrinsic_min(&a->v[k]))a->v[k].base+=fr>0?extra*a->v[k].max.fr/fr:extra/(float)span;
                continue;}
            spread(a,c->at[axis],span,(mode==1?lo:mode==2?hi:min)-have,0);
            have=extent(a,c->at[axis],span);spread(a,c->at[axis],span,lo-have,1);
            have=extent(a,c->at[axis],span);spread(a,c->at[axis],span,hi-have,2);
            float limit=between;for(int k=c->at[axis];k<c->at[axis]+span;k++){track_t *t=&a->v[k];t->limit=max_f(t->limit,t->base);limit+=t->limit;}
            spread(a,c->at[axis],span,hi-limit,3);
            for(int k=c->at[axis];k<c->at[axis]+span;k++)if(a->v[k].infinite==1&&a->v[k].max.t!=CSS_TRACK_FR)a->v[k].infinite=2;
        }
    }
    for(unsigned i=0;i<a->n;i++){track_t *t=&a->v[i];if(t->infinite){if(t->infinite==1)t->limit=t->base;t->infinite=0;}t->limit=max_f(t->limit,t->base);}
    float used=gaps(a,0,(int)a->n),flex=0;for(unsigned i=0;i<a->n;i++){used+=a->v[i].base;if(a->v[i].max.t==CSS_TRACK_FR)flex+=a->v[i].max.fr;}
    /* Maximize. */
    float free=room>=0?room-used:mode==1?0:INFINITY;
    if(free>0)for(unsigned turn=0;turn<=a->n&&free>0.001f;turn++){
        unsigned open=0;for(unsigned i=0;i<a->n;i++)if(a->v[i].max.t!=CSS_TRACK_FR&&a->v[i].base<a->v[i].limit-0.001f)open++;
        if(!open)break;
        float share=free/(float)open;int capped=0;
        for(unsigned i=0;i<a->n;i++){track_t *t=&a->v[i];if(t->max.t==CSS_TRACK_FR||t->base>=t->limit-0.001f)continue;float add=min_f(share,t->limit-t->base);t->base+=add;if(free<INFINITY)free-=add;if(add<share)capped=1;}
        if(!capped)break;
    }
    if(flex>0){ /* fr */
        float unit=0;
        if(room>=0){
            unsigned char *rigid=web_arena_alloc(&g->t->arena,a->n+1);if(!rigid)return;
            for(unsigned turn=0;turn<=a->n;turn++){
                float rest=room-gaps(a,0,(int)a->n),sum=0;for(unsigned i=0;i<a->n;i++){if(a->v[i].max.t==CSS_TRACK_FR&&!rigid[i])sum+=a->v[i].max.fr;else rest-=a->v[i].base;}
                unit=max_f(rest,0)/max_f(sum,1);int again=0;
                for(unsigned i=0;i<a->n;i++)if(a->v[i].max.t==CSS_TRACK_FR&&!rigid[i]&&a->v[i].base>unit*a->v[i].max.fr+0.001f){rigid[i]=1;again=1;}
                if(!again)break;
            }
        }else{
            for(unsigned i=0;i<a->n;i++)if(a->v[i].max.t==CSS_TRACK_FR)unit=max_f(unit,a->v[i].base/max_f(a->v[i].max.fr,1));
            if(mode!=1)for(unsigned i=0;i<g->count;i++){cell_t *c=&g->items[i];float fr=0,rest=0;for(int k=c->at[axis];k<c->at[axis]+c->span[axis];k++){if(a->v[k].max.t==CSS_TRACK_FR)fr+=a->v[k].max.fr;else rest+=a->v[k].base;}if(fr>0){float min,lo,hi;contribution(g,c,axis,&min,&lo,&hi);unit=max_f(unit,(hi-rest-gaps(a,c->at[axis],c->span[axis]))/max_f(fr,1));}}
        }
        for(unsigned i=0;i<a->n;i++)if(a->v[i].max.t==CSS_TRACK_FR)a->v[i].base=max_f(a->v[i].base,unit*a->v[i].max.fr);
    }else if(room>=0&&!mode){ /* stretch the automatic ones */
        int how=axis==COLS?g->b->style->justify_content:g->b->style->align_content;
        if(how==CSS_A_NORMAL||how==CSS_A_STRETCH){
            used=gaps(a,0,(int)a->n);unsigned open=0;for(unsigned i=0;i<a->n;i++){used+=a->v[i].base;if(a->v[i].max.t==CSS_TRACK_AUTO)open++;}
            if(open&&room>used)for(unsigned i=0;i<a->n;i++)if(a->v[i].max.t==CSS_TRACK_AUTO)a->v[i].base+=(room-used)/(float)open;
        }
    }
}
static void subgrid(grid_t *g,int axis){ /* takes the tracks of the parent grid it spans */
    axis_t *a=&g->axis[axis];const web_box_t *p=g->b->parent;if(!a->given||!a->given->subgrid||!p||p->inner!=BOX_GRID)return;
    const float *from=axis==COLS?p->track_x:p->track_y;unsigned n=axis==COLS?p->track_cols:p->track_rows;
    int at=axis==COLS?g->b->col:g->b->row,span=axis==COLS?g->b->colspan:g->b->rowspan;if(!from||at+span>(int)n)return;
    css_tracks_t *own=WEB_NEW(&g->t->arena,css_tracks_t);css_track_t *t=WEB_NEW_N(&g->t->arena,css_track_t,span+1);if(!own||!t)return;
    for(int i=0;i<span;i++){float w=from[(at+i)*2+1];if(i==0)w-=axis==COLS?content_x(g->b)+g->b->margin[3]:content_y(g->b)+g->b->margin[0];if(i==span-1)w-=axis==COLS?g->b->padding[1]+g->b->border[1]+g->b->margin[1]:g->b->padding[2]+g->b->border[2]+g->b->margin[2];t[i].min=t[i].max=(css_breadth_t){.t=CSS_TRACK_LEN,.len={.px=max_f(w,0)}};}
    own->count=(unsigned)span;own->tracks=t;own->names=a->given->names;a->given=own;
    if(span>1)a->gap=from[(at+1)*2]-from[at*2]-from[at*2+1];
}
static int start(grid_t *g,web_tree_t *t,web_box_t *b,float cw,float ch){
    const css_style_t *s=b->style;*g=(grid_t){.t=t,.b=b,.cw=cw,.ch=ch};
    unsigned n=0;for(web_box_t *k=b->first;k;k=k->next)if(!k->out)n++;
    g->items=WEB_NEW_N(&t->arena,cell_t,n+1);if(!g->items){t->failed=1;return 0;}
    int sorted=1;for(web_box_t *k=b->first;k;k=k->next){if(k->out)continue;g->items[g->count].b=k;g->items[g->count].order=k->style->order;if(g->count&&k->style->order<g->items[g->count-1].order)sorted=0;g->count++;}
    if(!sorted)for(unsigned i=1;i<g->count;i++){cell_t x=g->items[i];unsigned j=i;while(j&&g->items[j-1].order>x.order){g->items[j]=g->items[j-1];j--;}g->items[j]=x;}
    g->axis[COLS]=(axis_t){.given=s->grid_columns,.gap=gap_of(&s->column_gap,cw)};g->axis[ROWS]=(axis_t){.given=s->grid_rows,.gap=gap_of(&s->row_gap,ch)};
    subgrid(g,COLS);subgrid(g,ROWS);
    float min_w=web_size(t,b,&s->min_width,-1,0),min_h=web_size(t,b,&s->min_height,-1,1),max_w=web_size(t,b,&s->max_width,-1,0);
    float room=cw;if(room<0&&max_w>=0)room=max_w-box_hpad(b);
    g->axis[COLS].repeats=repeats(g->axis[COLS].given,room,min_w-box_hpad(b),g->axis[COLS].gap);g->axis[ROWS].repeats=repeats(g->axis[ROWS].given,ch,min_h-box_vpad(b),g->axis[ROWS].gap);
    place(g);return !t->failed;
}
void web_intrinsic_grid(web_tree_t *t,web_box_t *b,float *min,float *max){
    for(int mode=1;mode<=2;mode++){
        grid_t g;if(!start(&g,t,b,-1,-1))return;
        size_tracks(&g,COLS,-1,mode);float w=extent(&g.axis[COLS],0,(int)g.axis[COLS].n);if(mode==1)*min=w;else *max=max_f(w,*min);
    }
}
static void justify(axis_t *a,int how,float room){
    float used=extent(a,0,(int)a->n),free=room>=0?room-used:0,at=0,step=0;unsigned n=0;for(unsigned i=0;i<a->n;i++)if(!a->v[i].collapsed)n++;
    switch(how){
    case CSS_A_CENTER:at=free/2;break;
    case CSS_A_END:case CSS_A_FLEX_END:case CSS_A_RIGHT:at=free;break;
    case CSS_A_BETWEEN:if(n>1&&free>0)step=free/(float)(n-1);break;
    case CSS_A_AROUND:if(free>0&&n){step=free/(float)n;at=step/2;}break;
    case CSS_A_EVENLY:if(free>0)at=step=free/(float)(n+1);break;
    default:break;
    }
    int first=1;for(unsigned i=0;i<a->n;i++){if(!a->v[i].collapsed){if(!first)at+=a->gap+step;first=0;}a->v[i].pos=at;at+=a->v[i].base;}
}
void web_layout_grid(web_tree_t *t,web_box_t *b,float cw,float ch,web_space_t sp){
    const css_style_t *s=b->style;grid_t g;if(!start(&g,t,b,cw,ch))return;
    float ox=content_x(b),oy=content_y(b);for(web_box_t *k=b->first;k;k=k->next)if(k->out)web_out_of_flow(t,k,ox,oy);
    size_tracks(&g,COLS,cw,0);justify(&g.axis[COLS],s->justify_content,cw);
    axis_t *x=&g.axis[COLS],*y=&g.axis[ROWS];
    b->track_x=WEB_NEW_N(&t->arena,float,x->n*2+2);if(!b->track_x){t->failed=1;return;}
    b->track_cols=(uint16_t)x->n;for(unsigned i=0;i<x->n;i++){b->track_x[i*2]=x->v[i].pos;b->track_x[i*2+1]=x->v[i].base;}
    b->track_y=NULL;b->track_rows=0;
    for(unsigned i=0;i<g.count;i++){cell_t *c=&g.items[i];c->b->col=(uint16_t)c->at[COLS];c->b->row=(uint16_t)c->at[ROWS];c->b->colspan=(uint16_t)c->span[COLS];c->b->rowspan=(uint16_t)c->span[ROWS];}
    size_tracks(&g,ROWS,ch,0);
    float total=extent(y,0,(int)y->n);
    if(ch<0){ /* the height found may change with min-height, then flexible rows grow */
        float h=web_clamp_h(t,b,total+box_vpad(b),sp.avail_h)-box_vpad(b);if(h>total+0.01f){size_tracks(&g,ROWS,h,0);ch=h;}
    }
    justify(y,s->align_content,ch>=0?ch:total);
    b->track_y=WEB_NEW_N(&t->arena,float,y->n*2+2);if(!b->track_y){t->failed=1;return;}
    b->track_rows=(uint16_t)y->n;for(unsigned i=0;i<y->n;i++){b->track_y[i*2]=y->v[i].pos;b->track_y[i*2+1]=y->v[i].base;}
    /* Baselines of the rows. */
    for(unsigned i=0;i<g.count;i++){
        cell_t *c=&g.items[i];web_box_t *k=c->b;const css_style_t *z=k->style;
        float w=extent(x,c->at[COLS],c->span[COLS]),h=extent(y,c->at[ROWS],c->span[ROWS]);
        /* With spread tracks the area reaches to the end of its last one. */
        int lx=c->at[COLS]+c->span[COLS]-1,ly=c->at[ROWS]+c->span[ROWS]-1;w=max_f(w,x->v[lx].pos+x->v[lx].base-x->v[c->at[COLS]].pos);h=max_f(h,y->v[ly].pos+y->v[ly].base-y->v[c->at[ROWS]].pos);
        web_edges(k,w);float fw=item_width(&g,k,w),fh=-1;
        if(stretched(&g,k,ROWS))fh=max_f(web_clamp_h(t,k,max_f(h-k->margin[0]-k->margin[2],0),h),box_vpad(k));
        if(fw<0&&k->inner!=BOX_REPLACED&&!css_is_len(&z->width)&&z->ratio<=0)fw=max_f(web_clamp_w(t,k,web_shrink_width(t,k,w),w),box_hpad(k));
        web_layout_box(t,k,space(w,h,fw,fh,0));
        float rx=w-k->w-k->margin[1]-k->margin[3],ry=h-k->h-k->margin[0]-k->margin[2],dx=k->margin[3],dy=k->margin[0];int ax=self(&g,k,COLS),ay=self(&g,k,ROWS);
        if(z->margin[3].t==CSS_AUTO||z->margin[1].t==CSS_AUTO)dx+=rx<=0?0:z->margin[3].t!=CSS_AUTO?0:z->margin[1].t==CSS_AUTO?rx/2:rx;
        else if(ax==CSS_A_CENTER)dx+=rx/2;
        else if(ax==CSS_A_END||ax==CSS_A_FLEX_END||ax==CSS_A_RIGHT||ax==CSS_A_SELF_END)dx+=rx;
        else if(s->direction&&ax!=CSS_A_LEFT)dx+=rx;
        if(z->margin[0].t==CSS_AUTO||z->margin[2].t==CSS_AUTO)dy+=ry<=0?0:z->margin[0].t!=CSS_AUTO?0:z->margin[2].t==CSS_AUTO?ry/2:ry;
        else if(ay==CSS_A_CENTER)dy+=ry/2;
        else if(ay==CSS_A_END||ay==CSS_A_FLEX_END||ay==CSS_A_SELF_END)dy+=ry;
        else if(ay==CSS_A_BASELINE&&k->baseline>=0){
            float up=0;for(unsigned q=0;q<g.count;q++)if(g.items[q].at[ROWS]==c->at[ROWS]&&self(&g,g.items[q].b,ROWS)==CSS_A_BASELINE&&g.items[q].b->baseline>=0)up=max_f(up,g.items[q].b->baseline+g.items[q].b->margin[0]);
            dy=up-k->baseline;
        }
        float px=x->v[c->at[COLS]].pos;if(s->direction)px=cw-px-w;
        k->x=ox+px+dx;k->y=oy+y->v[c->at[ROWS]].pos+dy;
        if(z->position==CSS_RELATIVE){
            if(z->inset[3].t!=CSS_AUTO)k->x+=css_len(&z->inset[3],w);else if(z->inset[1].t!=CSS_AUTO)k->x-=css_len(&z->inset[1],w);
            if(z->inset[0].t!=CSS_AUTO)k->y+=css_len(&z->inset[0],h);else if(z->inset[2].t!=CSS_AUTO)k->y-=css_len(&z->inset[2],h);
        }
        if(c->at[ROWS]==0&&b->baseline<0)b->baseline=k->y+(k->baseline>=0?k->baseline:k->h);
    }
    b->last_baseline=b->baseline;b->h=(ch>=0?ch:total)+box_vpad(b);
}
