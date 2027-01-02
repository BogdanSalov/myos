/* CSS transitions, @keyframes and the values that scripts animate
 * (Element.animate). The styler calls web_anims_style() for every style it
 * makes; in between web_anims_tick() changes what only is painted straight in
 * the layout, anything else asks for a new one. Interface: page/page.h. */
#include "../page/page.h"
#include "values.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int refs; web_arena_t arena; css_style_t s; } kept_t; /* a style from an earlier layout */
typedef struct move { struct move *next; int prop; double start,duration,delay; css_timing_t timing; kept_t *from,*to; uint8_t began; } move_t; /* a transition */
typedef struct play { struct play *next; char *name; double start,held; long turn; uint8_t began,ended,used; } play_t; /* held: the time at which it was paused, <0: it runs */
typedef struct given { struct given *next; int key; char *text; } given_t;
typedef struct one {
    struct one *next; web_node_t *node; uint8_t pseudo,slow,runs,repainted; uint32_t seen; kept_t *was; move_t *moves; play_t *plays; given_t *given;
    css_style_t *live,base; const css_style_t *parent,*initial; css_env_t env; double wake; web_clip_t where; int8_t seen_at; /* live: in the layout that is there now; slow: more than the picture changes; wake: when it has to be looked at again; where, seen_at: what it covers, see web_scene_covers() */
} one_t;
typedef struct { web_node_t *node; const char *type; char *name; double seconds; uint8_t pseudo; } note_t;
struct web_anim { web_map_t map; one_t *list; note_t *notes; size_t note_count,note_capacity; double now; uint32_t round; uint8_t pending; web_arena_t work[2]; int turn; };
#define WORDS ((CSS_LONGHANDS+31)/32)
#define HAS(m,p) ((m)[(p)>>5]>>((p)&31)&1)
#define SET(m,p) ((m)[(p)>>5]|=1u<<((p)&31))

static void drop(kept_t *k){if(k&&!--k->refs){web_arena_free(&k->arena);free(k);}}
static kept_t *keep(const css_style_t *s){kept_t *k=calloc(1,sizeof(*k));if(k){k->refs=1;css_keep(&k->s,s,&k->arena);}return k;}
static void move_free(move_t *m){drop(m->from);drop(m->to);free(m);}
static void one_free(one_t *o){for(move_t *m=o->moves,*n;m;m=n){n=m->next;move_free(m);}for(play_t *k=o->plays,*n;k;k=n){n=k->next;free(k->name);free(k);}for(given_t *g=o->given,*n;g;g=n){n=g->next;free(g->text);free(g);}drop(o->was);free(o);}
void web_anims_free(web_page_t *p){
    struct web_anim *w=p->animations;if(!w)return;
    for(one_t *o=w->list,*n;o;o=n){n=o->next;one_free(o);}
    for(size_t i=0;i<w->note_count;i++)free(w->notes[i].name);
    web_map_free(&w->map);free(w->notes);web_arena_free(&w->work[0]);web_arena_free(&w->work[1]);free(w);p->animations=NULL;
}
static const void *key_of(const web_node_t *n,int pseudo){return (const char *)n+pseudo;}
static one_t *find(web_page_t *p,const web_node_t *n,int pseudo,int make){
    struct web_anim *w=p->animations;if(!w){if(!make||!(w=p->animations=calloc(1,sizeof(*w))))return NULL;w->now=web_clock();}
    one_t *o=web_map_get(&w->map,key_of(n,pseudo));if(o||!make||pseudo>7)return o;
    if(!(o=calloc(1,sizeof(*o))))return NULL;
    o->node=(web_node_t *)(uintptr_t)n;o->pseudo=(uint8_t)pseudo;o->wake=INFINITY;if(web_map_set(&w->map,key_of(n,pseudo),o)){free(o);return NULL;}
    o->next=w->list;w->list=o;return o;
}
static void note(web_page_t *p,const one_t *o,const char *type,const char *name,double seconds){
    struct web_anim *w=p->animations;if(!p->script||WEB_GROW(w->notes,w->note_capacity,w->note_count+1))return;
    w->notes[w->note_count++]=(note_t){o->node,type,strdup(name?name:""),seconds<0?0:seconds,o->pseudo};
}
/* What is not inherited and does not move a box. */
static int only_paint(int p){
    switch(p){
    case CSS_P_OPACITY:case CSS_P_TRANSFORM:case CSS_P_TRANSLATE:case CSS_P_ROTATE:case CSS_P_SCALE:case CSS_P_ORIGIN:case CSS_P_FILTER:case CSS_P_BACKDROP:case CSS_P_BG_COLOR:case CSS_P_BG_POSITION:case CSS_P_BG_SIZE:case CSS_P_BG_IMAGE:case CSS_P_BG_REPEAT:case CSS_P_BG_ATTACHMENT:case CSS_P_BG_ORIGIN:case CSS_P_BG_CLIP:case CSS_P_BG_BLEND:case CSS_P_BOX_SHADOW:case CSS_P_CLIP_PATH:
    case CSS_P_BORDER_TOP_COLOR:case CSS_P_BORDER_RIGHT_COLOR:case CSS_P_BORDER_BOTTOM_COLOR:case CSS_P_BORDER_LEFT_COLOR:case CSS_P_OUTLINE_COLOR:case CSS_P_OUTLINE_OFFSET:case CSS_P_RADIUS_TL:case CSS_P_RADIUS_TR:case CSS_P_RADIUS_BR:case CSS_P_RADIUS_BL:case CSS_P_DECORATION_COLOR:return 1;
    default:return 0;
    }
}
/* ---- @keyframes ---- */
static void frames(web_page_t *p,one_t *o,css_style_t *s,const css_keyframes_t *k,const css_timing_t *timing,double at,web_arena_t *a){
    uint32_t any[WORDS]={0},(*has)[WORDS]=web_arena_alloc(a,sizeof(*has)*k->count);css_style_t *v=WEB_NEW_N(a,css_style_t,k->count);if(!has||!v||!k->count)return;
    for(unsigned i=0;i<k->count;i++){
        v[i]=*s;for(unsigned j=0;j<k->frames[i].count;j++)css_apply_decl(&v[i],&k->frames[i].decls[j],o->parent,o->initial,&o->env,a,has[i]);
        for(int j=0;j<WORDS;j++)any[j]|=has[i][j];
    }
    css_style_t base=*s;
    for(int q=0;q<CSS_LONGHANDS;q++){
        if(!HAS(any,q)||q==CSS_P_ANIMATION||q==CSS_P_TRANSITION)continue;
        int x=-1,y=-1;for(unsigned i=0;i<k->count;i++)if(HAS(has[i],q)){if(k->frames[i].at<=at)x=(int)i;else if(y<0)y=(int)i;}
        if(y<0&&x>=0&&k->frames[x].at>=1){css_mix(s,q,&v[x],&v[x],0,a);}
        else{
            double from=x<0?0:k->frames[x].at,to=y<0?1:k->frames[y].at,t=to>from?(at-from)/(to-from):1;const css_timing_t *z=x>=0&&k->frames[x].timed?&k->frames[x].timing:timing;
            if(x<0)for(unsigned i=0;i<k->count;i++)if(k->frames[i].at==0&&k->frames[i].timed)z=&k->frames[i].timing;
            css_mix(s,q,x<0?&base:&v[x],y<0?&base:&v[y],css_ease(z,t),a);
        }
        if(!only_paint(q)&&!css_same(&base,s,q))o->slow=1;
    }
    (void)p;
}
static int playing(web_page_t *p,one_t *o,css_style_t *s,web_arena_t *a){ /* 1: one of them runs */
    struct web_anim *w=p->animations;int runs=0;
    for(play_t *k=o->plays;k;k=k->next)k->used=0;
    for(const css_anim_t *d=s->animation;d;d=d->next){
        if(!d->name||!strcmp(d->name,"none"))continue;
        play_t *k=o->plays;while(k&&(k->used||strcmp(k->name,d->name)))k=k->next;
        if(!k){
            if(!css_styler_keyframes(p->styler,d->name)||!(k=calloc(1,sizeof(*k))))continue;
            k->name=strdup(d->name);k->start=w->now;k->held=-1;k->turn=-1;k->next=o->plays;o->plays=k;
        }
        k->used=1;const css_keyframes_t *f=css_styler_keyframes(p->styler,d->name);if(!f)continue;
        if(d->paused&&k->held<0)k->held=w->now-k->start;else if(!d->paused&&k->held>=0){k->start=w->now-k->held;k->held=-1;}
        double t=((k->held>=0?k->held:w->now-k->start)-(double)d->delay*1000),each=(double)d->duration*1000,count=d->count<0?INFINITY:d->count,all=each>0?each*count:0,turn,at;int over=0;
        if(t<0){if(k->held<0){if(w->now-t<o->wake)o->wake=w->now-t;}if(d->fill!=2&&d->fill!=3)continue;turn=0;at=0;}
        else{
            if(!k->began){k->began=1;note(p,o,"animationstart",d->name,d->delay<0?fmin(-(double)d->delay,all/1000):0);}
            if(t>=all){over=1;if(!k->ended){k->ended=1;note(p,o,"animationend",d->name,all/1000);}if(d->fill!=1&&d->fill!=3)continue;turn=ceil(count)-1;at=count-turn;if(turn<0)turn=at=0;}
            else{turn=floor(t/each);at=t/each-turn;if(k->held<0)runs=1;k->ended=0;}
            if(!over&&k->turn>=0&&turn>(double)k->turn)note(p,o,"animationiteration",d->name,turn*each/1000);
            k->turn=(long)turn;
        }
        int back=d->direction==1||(d->direction==2&&fmod(turn,2)==1)||(d->direction==3&&fmod(turn,2)==0);
        frames(p,o,s,f,&d->timing,back?1-at:at,a);
    }
    for(play_t **at=&o->plays,*k;(k=*at);){if(k->used){at=&k->next;continue;}if(k->began&&!k->ended)note(p,o,"animationcancel",k->name,0);*at=k->next;free(k->name);free(k);}
    return runs;
}
/* ---- transitions ---- */
static move_t *moving(one_t *o,int prop){move_t *m=o->moves;while(m&&m->prop!=prop)m=m->next;return m;}
static double how_far(const move_t *m,double now){double t=now-m->start-m->delay;return t<0?0:m->duration>0?fmin(t/m->duration,1):1;}
static void unlink_move(one_t *o,move_t *m){move_t **at=&o->moves;while(*at!=m)at=&(*at)->next;*at=m->next;move_free(m);}
static void consider(web_page_t *p,one_t *o,const css_style_t *s,const css_anim_t *d,int q,uint32_t *listed,kept_t **now,web_arena_t *a){
    if(!css_animatable(q)||HAS(listed,q))return;
    SET(listed,q);move_t *m=moving(o,q);if(css_same(m?&m->to->s:&o->was->s,s,q))return;
    if(css_property_inherited(q)){one_t *up=o->pseudo?NULL:find(p,o->node->parent,0,0);if(up&&moving(up,q)){if(m)unlink_move(o,m);return;}} /* the parent is on its way */
    struct web_anim *w=p->animations;double duration=fmax(d->duration,0)*1000,delay=(double)d->delay*1000;kept_t *from=NULL;
    if(m){css_style_t at=m->to->s;css_mix(&at,q,&m->from->s,&m->to->s,css_ease(&m->timing,how_far(m,w->now)),a);from=keep(&at);note(p,o,"transitioncancel",css_property_name(q),how_far(m,w->now)*m->duration/1000);unlink_move(o,m);}
    else{from=o->was;from->refs++;}
    css_style_t test=*s;if(!from||duration+delay<=0||css_same(&from->s,s,q)||!css_mix(&test,q,&from->s,s,0.5,a)){drop(from);return;}
    if(!*now&&!(*now=keep(s))){drop(from);return;}
    if(!(m=calloc(1,sizeof(*m)))){drop(from);return;}
    (*now)->refs++;*m=(move_t){.next=o->moves,.prop=q,.start=w->now,.duration=duration,.delay=delay,.timing=d->timing,.from=from,.to=*now};o->moves=m;note(p,o,"transitionrun",css_property_name(q),delay<0?fmin(-delay,duration)/1000:0);
}
static void changes(web_page_t *p,one_t *o,const css_style_t *s,web_arena_t *a){
    uint32_t listed[WORDS]={0};kept_t *now=NULL;const css_anim_t *list[32];int n=0;for(const css_anim_t *d=s->transition;d&&n<32;d=d->next)list[n++]=d;
    if(o->was&&o->was->s.display!=CSS_D_NONE&&s->display!=CSS_D_NONE)for(int i=n;i--;){ /* the last one that names a property counts */
        const css_anim_t *d=list[i];if(d->prop==-2)continue;
        if(d->prop==-1)for(int q=0;q<CSS_LONGHANDS;q++)consider(p,o,s,d,q,listed,&now,a);
        else if(d->prop<CSS_LONGHANDS)consider(p,o,s,d,d->prop,listed,&now,a);
        else{const short *l=css_shorthand_list(d->prop);for(;l&&*l>=0;l++)consider(p,o,s,d,*l,listed,&now,a);}
    }
    for(move_t *m=o->moves,*next;m;m=next){next=m->next;if(!HAS(listed,m->prop)&&!css_same(&m->to->s,s,m->prop)){note(p,o,"transitioncancel",css_property_name(m->prop),0);unlink_move(o,m);}}
    if(!now){now=o->was;if(now)for(int q=0;q<CSS_LONGHANDS&&now;q++)if(css_animatable(q)&&!css_same(&now->s,s,q))now=NULL;if(now&&now->s.display!=s->display)now=NULL;if(now)now->refs++;else now=keep(s);}
    drop(o->was);o->was=now;
}
static int advance(web_page_t *p,one_t *o,css_style_t *s,web_arena_t *a){
    struct web_anim *w=p->animations;int runs=0;
    for(move_t *m=o->moves,*next;m;m=next){
        next=m->next;double t=w->now-m->start-m->delay;
        if(t>=0&&!m->began){m->began=1;note(p,o,"transitionstart",css_property_name(m->prop),0);}
        if(t>=m->duration){note(p,o,"transitionend",css_property_name(m->prop),m->duration/1000);if(!only_paint(m->prop))o->slow=1;unlink_move(o,m);continue;}
        css_style_t to=*s;css_mix(s,m->prop,&m->from->s,&to,css_ease(&m->timing,t<0?0:t/m->duration),a);
        if(!only_paint(m->prop))o->slow=1;
        if(t<0){if(w->now-t<o->wake)o->wake=w->now-t;}else runs=1;
    }
    return runs;
}
/* ---- both, on one style ---- */
static void apply(web_page_t *p,one_t *o,css_style_t *s,web_arena_t *a){
    o->wake=INFINITY;o->slow=0;int runs=playing(p,o,s,a);
    if(o->given){
        css_decls_t d={.arena=a,.base=p->base};uint32_t set[WORDS]={0};
        for(given_t *g=o->given;g;g=g->next){d.count=0;css_parse_declarations(&d,g->text,strlen(g->text));for(size_t i=0;i<d.count;i++)css_apply_decl(s,&d.list[i],o->parent,o->initial,&o->env,a,set);}
        free(d.list);for(int q=0;q<CSS_LONGHANDS;q++)if(HAS(set,q)&&!only_paint(q))o->slow=1;
    }
    runs|=advance(p,o,s,a);o->runs=(uint8_t)runs;if(runs)o->wake=0;
}
void web_anims_style(void *page,const web_node_t *n,int pseudo,css_style_t *s,const css_style_t *parent,const css_style_t *initial,const css_env_t *e,web_arena_t *a){
    web_page_t *p=page;int timed=0;for(const css_anim_t *d=s->transition;d&&!timed;d=d->next)timed=d->duration+d->delay>0&&d->duration>=0;
    if(pseudo>7)return;
    if(!timed&&!s->animation&&!p->animations)return;
    one_t *o=find(p,n,pseudo,(timed||s->animation)&&p->updating);if(!o)return;
    struct web_anim *w=p->animations;
    if(!p->updating){ /* asked by a script for an element without a box */
        css_env_t env=o->env;const css_style_t *u=o->parent,*i=o->initial;o->env=*e;o->parent=parent;o->initial=initial;if(o->given||o->moves)apply(p,o,s,a);o->env=env;o->parent=u;o->initial=i;return;
    }
    o->env=*e;o->parent=parent;o->initial=initial;o->base=*s;o->seen=w->round;o->live=css_styler_context(p->styler)->place;if(!o->live)o->live=s;
    if(p->restarted&&o->was){ /* only a container got its size: that is no change to show */
        for(move_t *m=o->moves,*next;m;m=next){next=m->next;if(m->start==w->now&&!css_same(&m->to->s,s,m->prop))unlink_move(o,m);}
        drop(o->was);o->was=timed?keep(s):NULL;
    }else if(timed||o->moves)changes(p,o,s,a);else if(o->was){drop(o->was);o->was=NULL;}
    apply(p,o,s,a);
}
int web_anims_keep(void *page,const web_node_t *n,int pseudo){web_page_t *p=page;one_t *o=p->animations?find(p,n,pseudo,0):NULL;if(o)o->seen=p->animations->round;return 1;}
/* ---- time ---- */
void web_anims_begin(web_page_t *p){ /* before styles are made again */
    struct web_anim *w=p->animations;if(!w)return;
    w->now=web_clock();w->round++;
}
void web_anims_end(web_page_t *p){ /* after that: what has no style any more stops */
    struct web_anim *w=p->animations;if(!w)return;
    for(one_t **at=&w->list,*o;(o=*at);){
        if(o->seen==w->round&&(o->was||o->plays||o->moves||o->given)){at=&o->next;continue;}
        o->live=NULL;for(move_t *m=o->moves;m;m=m->next)note(p,o,"transitioncancel",css_property_name(m->prop),0);
        if(o->given&&o->node){for(move_t *m=o->moves,*n;m;m=n){n=m->next;move_free(m);}o->moves=NULL;drop(o->was);o->was=NULL;o->wake=INFINITY;at=&o->next;continue;}
        *at=o->next;web_map_set(&w->map,key_of(o->node,o->pseudo),NULL);one_free(o);
    }
}
static const web_box_t *box_of(const web_page_t *p,const one_t *o,int *many){ /* many: in several boxes */
    const web_box_t *b=web_tree_box(p->tree,o->node),*f=NULL;
    for(const web_node_t *n=o->node;!b&&n&&n->ns==LXB_NS_SVG;)if((n=n->parent))b=web_tree_box(p->tree,n); /* a part of a drawing */
    if(b&&b->same&&!o->pseudo)*many=1;
    if(!o->pseudo)return b;
    for(const web_box_t *k=b?b->first:NULL;k;k=k->next)if(k->node==o->node&&k->style==o->live){if(f)*many=1;f=k;}
    if(b&&!f)*many=1;
    return f;
}
static int on_page(const web_page_t *p,const web_clip_t *c){return c->x1>0&&c->y1>0&&(float)c->x0<p->width*p->scale&&(float)c->y0<p->height*p->scale;}
/* Only what is painted changes: the same layout gets the new values, and the picture is made again where they can be seen. */
static void repaint(web_page_t *p){
    struct web_anim *w=p->animations;w->pending=0;int i=w->turn^1,again=!p->scene,all=!p->scene;web_look_t v=web_page_look(p);
    web_arena_free(&w->work[i]);memset(&w->work[i],0,sizeof(w->work[i]));
    for(one_t *o=w->list;o;o=o->next)o->repainted=0;
    for(one_t *o=w->list;o;o=o->next)if(o->live&&(o->runs||o->given||o->plays||o->moves)){
        int many=0;const web_box_t *b=box_of(p,o,&many);o->seen_at=0;if(all)continue;
        if(many)all=1;else if(b)o->seen_at=(int8_t)web_scene_covers(p->scene,&v,b,&o->where);
    }
    for(one_t *o=w->list;o;o=o->next)if(o->live&&(o->runs||o->given||o->plays||o->moves)){
        o->repainted=1;css_style_t *s=o->live,old=*s;*s=o->base;apply(p,o,s,&w->work[i]);css_style_finish(s,o->parent);s->outer=old.outer;if(o->slow)web_page_mark(p,o->node);
        int many=0;const web_box_t *b=all?NULL:box_of(p,o,&many);if(b&&b->node==o->node&&!again&&!web_scene_restyled(p->scene,b,&old))again=1;
    }
    w->turn=i;if(again){web_scene_free(p->scene);p->scene=p->tree?web_scene_create(p->tree,&p->painter):NULL;if(!p->scene)all=1;}
    for(one_t *o=w->list;o&&!all;o=o->next)if(o->repainted){ /* one that has just ended too: this is its last picture */
        int many=0;const web_box_t *b=box_of(p,o,&many);web_clip_t c;int k=b?web_scene_covers(p->scene,&v,b,&c):0,seen=0;
        if(k<0||o->seen_at<0){all=1;break;}
        if(o->seen_at&&on_page(p,&o->where)){web_page_part(p,&o->where);seen=1;}
        if(k&&on_page(p,&c)){web_page_part(p,&c);seen=1;}
        /* What nobody sees is looked at now and then, unless it may be on its way here. */
        if(!seen&&o->runs&&!(b&&(b->style->transform||b->style->translate||b->style->rotate||b->style->scale)))o->wake=w->now+250;
    }
    if(all)web_page_dirty(p,WEB_DIRTY_PAINT);
}
void web_anims_flush(web_page_t *p){struct web_anim *w=p->animations;if(w&&w->pending&&p->tree&&!p->updating)repaint(p);}
static int due(const web_page_t *p,double now){for(const one_t *o=p->animations->list;o;o=o->next)if(o->wake<=now||(o->runs&&p->dirty&WEB_DIRTY_PAINT))return 1;return 0;}
void web_anims_tick(web_page_t *p,double now){
    struct web_anim *w=p->animations;
    if(w&&p->tree&&!p->updating&&due(p,now)){
        w->now=now;for(one_t *o=w->list;o;o=o->next)if(o->wake<=now&&(o->slow||!o->runs))web_page_mark(p,o->node);
        if(!(p->dirty&~WEB_DIRTY_PICTURE))repaint(p);
    }
    for(web_page_t *f=p->frames;f;f=f->next_frame)web_anims_tick(f,now);
}
double web_anims_next(const web_page_t *p){
    double t=INFINITY;if(p->animations)for(const one_t *o=p->animations->list;o;o=o->next)if(o->wake<t)t=o->wake;
    for(const web_page_t *f=p->frames;f;f=f->next_frame){double k=web_anims_next(f);if(k<t)t=k;}
    return t;
}
void web_anims_tell(web_page_t *p){ /* the events; outside of an update */
    struct web_anim *w=p->animations;static const char *const names[]={"","::before","::after","::marker","::placeholder","::selection","::backdrop","::first-letter"};
    while(w&&w->note_count){
        note_t k=w->notes[0];memmove(w->notes,w->notes+1,--w->note_count*sizeof(*w->notes));
        char t[32];snprintf(t,sizeof(t),"%.6g",k.seconds);web_event_named(p,k.node,k.type,k.name,t,names[k.pseudo&7]);free(k.name);if(!web_page_alive(p))return;
        w=p->animations;
    }
    for(web_page_t *f=p->frames,*n;f;f=n){n=f->next_frame;web_anims_tell(f);if(!web_page_alive(p)||(n&&!web_page_alive(n)))return;}
}
void web_anims_override(web_page_t *p,web_node_t *n,int key,const char *text){
    one_t *o=find(p,n,0,text!=NULL);if(!o)return;
    given_t **at=&o->given;while(*at&&(*at)->key<key)at=&(*at)->next;
    given_t *g=*at&&(*at)->key==key?*at:NULL;int quick=0;
    if(!text){if(!g)return;*at=g->next;free(g->text);free(g);}
    else{
        if(g&&!strcmp(g->text,text))return;
        if(g){free(g->text);g->text=strdup(text);quick=o->live&&!o->slow&&!(p->dirty&~WEB_DIRTY_PICTURE);}
        else{if(!(g=calloc(1,sizeof(*g))))return;g->key=key;g->text=strdup(text);g->next=*at;*at=g;}
    }
    if(quick){p->animations->pending=1;web_page_dirty(p,WEB_DIRTY_PAINT);}else web_page_mark(p,n);
}
