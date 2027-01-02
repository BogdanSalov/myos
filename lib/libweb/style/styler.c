/* The cascade: which declarations an element gets and its computed style.
 * Interface: css.h. */
#include "values.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Groups of the cascade from weak to strong. */
/* Deep: of the shadow tree in the element or the one it stands in (:host, ::slotted). Part: from outside (::part). */
enum { G_UA=1, G_HINT, G_DEEP, G_AUTHOR, G_INLINE, G_PART, G_PART_IMPORTANT, G_AUTHOR_IMPORTANT, G_INLINE_IMPORTANT, G_DEEP_IMPORTANT, G_UA_IMPORTANT };
/* above: names some ancestor must have, for the filter. */
typedef struct entry {const struct entry *next;const css_rule_t *rule;const struct source *source;uint32_t order,above[3];uint64_t need;uint16_t layer;uint8_t ua,conds,pseudo;} entry_t; /* need: NAME_BITS() of what its last compound names */
#define NAME_BITS(hash) (1ull<<((hash)&63)|1ull<<((hash)>>6&63))
typedef struct layer {char *name;unsigned parent,rank;} layer_t;
typedef struct source {const css_sheet_t *sheet;const css_cond_t *cond;unsigned *layers;signed char *conds;uint8_t ua;} source_t;
#define BUCKETS 1024u
typedef struct {entry_t *head[BUCKETS];} buckets_t;
struct css_styler {
    css_context_t ctx;web_arena_t arena;css_style_t initial;
    source_t *sources;size_t source_count,source_capacity;
    layer_t *layers;size_t layer_count,layer_capacity;
    buckets_t ids,classes,tags;entry_t *any,*hosts,*slotted,*parts;unsigned states;int containers;
    const css_registered_t *registered;int resets; /* some registered name is not inherited */
    /* Names of the ancestors of the elements being styled: css_styler_enter(). */
    const css_watch_t *watch[512],*own[512];int inside_asked;unsigned round,joined;web_arena_t others; /* css_styler_watch(), css_styler_asks_inside(); own: without those of scoped ones, which are in others */
    uint16_t filter[4096];const lxb_dom_node_t *inside;
    struct {const css_vars_t *parent,*result;uint64_t key;unsigned arena;} known[8];unsigned known_next;
    struct replaced {const css_decl_t *from;const css_vars_t *vars;const css_decl_t *list;unsigned count,arena;} replaced[512]; /* declarations with var() that were parsed: many elements have the same */
    struct match *matches;size_t match_capacity;css_decls_t pending,hints,inline_;
};
typedef struct match {uint64_t key;const css_decl_t *decls;unsigned count;uint8_t important,ua;} match_t;

static css_sheet_t *ua_sheet(int quirks){
    static css_sheet_t *sheets[2];css_sheet_t **shared=&sheets[quirks],*s=__atomic_load_n(shared,__ATOMIC_ACQUIRE);if(s)return s;
    css_sheet_t *mine=css_sheet_parse(quirks?css_ua_quirks:css_ua_sheet,strlen(quirks?css_ua_quirks:css_ua_sheet),NULL,0),*none=NULL;
    if(mine&&!__atomic_compare_exchange_n(shared,&none,mine,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){css_sheet_free(mine);return none;}
    return mine;
}
css_styler_t *css_styler_scoped(const css_context_t *ctx){css_styler_t *s=calloc(1,sizeof(*s));if(s)s->ctx=*ctx;return s;}
css_styler_t *css_styler_create(const css_context_t *ctx){
    css_styler_t *s=css_styler_scoped(ctx);if(!s)return NULL;
    css_style_initial(&s->initial);css_sheet_t *ua=ua_sheet(0);
    if(!ua||!css_styler_add(s,ua,NULL,NULL)){css_styler_destroy(s);return NULL;}
    s->sources[0].ua=1;if(ctx->quirks&&(ua=ua_sheet(1))&&css_styler_add(s,ua,NULL,NULL))s->sources[1].ua=1;
    return s;
}
void css_styler_destroy(css_styler_t *s){
    if(!s)return;
    for(size_t i=0;i<s->source_count;i++){free(s->sources[i].layers);free(s->sources[i].conds);}
    for(size_t i=0;i<s->layer_count;i++)free(s->layers[i].name);
    free(s->sources);free(s->layers);free(s->matches);free(s->pending.list);free(s->hints.list);free(s->inline_.list);web_arena_free(&s->others);web_arena_free(&s->arena);free(s);
}
css_context_t *css_styler_context(css_styler_t *s){return &s->ctx;}
const css_style_t *css_styler_initial(css_styler_t *s){return &s->initial;}
/* ---- what changes when ---- */
static unsigned watch_at(int kind,uint32_t hash){return (hash*31u+(unsigned)kind*97u)&511u;}
static void watch(css_styler_t *s,int kind,uint32_t hash,const css_simple_t *c,int where){
    const css_watch_t **at=&s->watch[watch_at(kind,hash)];if(*at&&(*at)->compound==c&&(*at)->kind==kind&&(*at)->hash==hash&&(*at)->where==where)return;
    css_watch_t *w=WEB_NEW(&s->arena,css_watch_t);if(w){*w=(css_watch_t){*at,c,hash,(uint8_t)kind,(uint8_t)where};*at=w;}
}
static void watch_complex(css_styler_t *,const css_simple_t *last,int where);
static void watch_list(css_styler_t *s,const css_selector_t *l,int where){for(const css_complex_t *c=l?l->first:NULL;c;c=c->next){watch_complex(s,c->last,where);if(c->behind)watch_complex(s,c->behind,where);}}
static void watch_compound(css_styler_t *s,const css_simple_t *c,int where){
    for(const css_simple_t *k=c;k;k=k->next)switch(k->type){
    case CSS_S_CLASS:watch(s,CSS_WATCH_CLASS,web_hash_lower(k->name,k->length),c,where);break;
    case CSS_S_ID:watch(s,CSS_WATCH_ID,web_hash_lower(k->name,k->length),c,where);break;
    case CSS_S_ATTR:watch(s,CSS_WATCH_ATTR,web_hash_lower(k->name,k->length),c,where);break;
    case CSS_S_NTH:case CSS_S_NTH_TYPE:watch(s,CSS_WATCH_NTH,0,c,where);if(k->list)watch_list(s,k->list,CSS_ANY);break;
    case CSS_S_NTH_LAST:case CSS_S_NTH_LAST_TYPE:watch(s,CSS_WATCH_NTH_LAST,0,c,where);if(k->list)watch_list(s,k->list,CSS_ANY);break;
    case CSS_S_NOT:case CSS_S_IS:case CSS_S_WHERE:case CSS_S_HOST:watch_list(s,k->list,where);break;
    case CSS_S_HOST_CONTEXT:watch_list(s,k->list,CSS_ANY);break;
    case CSS_S_HAS:{
        int beside=0;for(const css_complex_t *x=k->list?k->list->first:NULL;x;x=x->next)for(const css_simple_t *i=x->last;i;i=i->left)if(i->combinator=='+'||i->combinator=='~')beside=1;
        s->inside_asked|=beside?3:1;watch(s,CSS_WATCH_HAS,0,c,where);watch_list(s,k->list,CSS_AROUND);break;
    }
    case CSS_S_PSEUDO:switch(k->pseudo){
        case PC_FIRST:watch(s,CSS_WATCH_FIRST,0,c,where);break;
        case PC_LAST:watch(s,CSS_WATCH_LAST,0,c,where);break;
        case PC_ONLY:watch(s,CSS_WATCH_FIRST,0,c,where);watch(s,CSS_WATCH_LAST,0,c,where);break;
        case PC_FIRST_TYPE:watch(s,CSS_WATCH_NTH,0,c,where);break;
        case PC_LAST_TYPE:watch(s,CSS_WATCH_NTH_LAST,0,c,where);break;
        case PC_ONLY_TYPE:watch(s,CSS_WATCH_NTH,0,c,where);watch(s,CSS_WATCH_NTH_LAST,0,c,where);break;
        case PC_EMPTY:watch(s,CSS_WATCH_EMPTY,0,c,where);break;
        case PC_ROOT:case PC_SCOPE:case PC_ANCHOR:case PC_LTR:case PC_RTL:break;
        case PC_HOVER:case PC_ACTIVE:case PC_FOCUS:case PC_FOCUS_VISIBLE:case PC_FOCUS_WITHIN:case PC_TARGET:case PC_TARGET_WITHIN:watch(s,CSS_WATCH_STATE,(uint32_t)k->pseudo,c,where);break;
        default:watch(s,CSS_WATCH_STATE,PC_CHECKED,c,where);break; /* of fields and the like: all together */
        }break;
    default:break;
    }
}
static void watch_complex(css_styler_t *s,const css_simple_t *last,int where){
    for(const css_simple_t *c=last;c;c=c->left){
        watch_compound(s,c,where);if(!c->left)break;
        if(c->combinator=='+')watch(s,CSS_WATCH_NEXT,0,c,where);else if(c->combinator=='~')watch(s,CSS_WATCH_FOLLOWING,0,c,where);
        if(where<CSS_AROUND)where=c->combinator=='+'||c->combinator=='~'?(where&(CSS_SELF|CSS_AFTER)?CSS_AFTER:0)|(where&(CSS_INSIDE|CSS_INSIDE_AFTER)?CSS_INSIDE_AFTER:0):CSS_INSIDE;
    }
}
const css_watch_t *css_styler_watch(const css_styler_t *s,int kind,uint32_t hash){return s->watch[watch_at(kind,hash)];}
int css_styler_asks_inside(const css_styler_t *s){return s->inside_asked;}
void css_styler_join(css_styler_t *s,css_styler_t *k){
    if(k->joined==s->round)return;
    k->joined=s->round;
    s->states|=k->states;s->containers|=k->containers;s->inside_asked|=k->inside_asked;
    for(int i=0;i<512;i++)for(const css_watch_t *w=k->watch[i];w;w=w->next){
        css_watch_t *c=WEB_NEW(&s->others,css_watch_t);if(c){*c=*w;c->next=s->watch[i];s->watch[i]=c;}
    }
}
void css_styler_part(css_styler_t *s){
    static __thread unsigned round;if(s->round)memcpy(s->watch,s->own,sizeof(s->own));else memcpy(s->own,s->watch,sizeof(s->own));
    web_arena_free(&s->others);memset(&s->others,0,sizeof(s->others));s->round=++round;
}
unsigned css_styler_states(const css_styler_t *s){return s->states;}
int css_styler_containers(const css_styler_t *s){return s->containers;}

static unsigned global_layer(css_styler_t *s,const char *name){ /* index + 1, its parents come before */
    unsigned parent=0;const char *dot=strrchr(name,'.');
    for(size_t i=0;i<s->layer_count;i++)if(!strcmp(s->layers[i].name,name))return (unsigned)i+1;
    if(dot){char *up=strndup(name,(size_t)(dot-name));if(up){parent=global_layer(s,up);free(up);}}
    if(s->layer_count>=4000||WEB_GROW(s->layers,s->layer_capacity,s->layer_count+1))return 0;
    char *copy=strdup(name);if(!copy)return 0;
    s->layers[s->layer_count]=(layer_t){.name=copy,.parent=parent};return (unsigned)++s->layer_count;
}
int css_styler_add(css_styler_t *s,const css_sheet_t *sheet,const css_cond_t *cond,const char *layer){
    if(WEB_GROW(s->sources,s->source_capacity,s->source_count+1))return 0;
    source_t *x=&s->sources[s->source_count];*x=(source_t){.sheet=sheet,.cond=cond};
    x->layers=calloc(sheet->layer_count+1,sizeof(*x->layers));x->conds=malloc(sheet->cond_count+1);
    if(!x->layers||!x->conds){free(x->layers);free(x->conds);return 0;}
    /* Anonymous layers of two sheets are two layers. */
    char full[300];unsigned id=(unsigned)s->source_count;s->source_count++;
    x->layers[0]=layer?global_layer(s,layer):0;
    for(size_t i=0;i<sheet->layer_count;i++){
        const char *n=sheet->layers[i];const char *own=strchr(n,'\1')?"\2":"";char number[16]="";if(*own)snprintf(number,sizeof(number),"%u.",id);
        snprintf(full,sizeof(full),"%s%s%s%s%s",layer?layer:"",layer?".":"",own,number,n);x->layers[i+1]=global_layer(s,full);
    }
    for(const css_registered_t *r=sheet->registered;r;r=r->next){css_registered_t *k=WEB_NEW(&s->arena,css_registered_t);if(!k)break;*k=*r;k->next=s->registered;s->registered=k;s->resets|=!k->inherits;}
    s->states|=x->ua?0:sheet->states;s->containers|=sheet->containers;return 1;
}
static void rank_layers(css_styler_t *s,unsigned parent,unsigned *next){ /* those inside come before the layer itself */
    for(size_t i=0;i<s->layer_count;i++)if(s->layers[i].parent==parent){rank_layers(s,(unsigned)i+1,next);s->layers[i].rank=(*next)++;}
}
static entry_t **bucket(css_styler_t *s,const css_complex_t *c){
    const css_simple_t *best=NULL,*part=c->last;
    for(unsigned turn=0;turn<4&&part;turn++){
        const css_simple_t *inner=NULL;
        for(const css_simple_t *k=part;k;k=k->next){
            if(k->type==CSS_S_ID||(k->type==CSS_S_CLASS&&(!best||best->type!=CSS_S_ID))||(k->type==CSS_S_TAG&&!best))best=k;
            if((k->type==CSS_S_IS||k->type==CSS_S_WHERE)&&k->list->first&&!k->list->first->next)inner=k->list->first->last;
        }
        part=best?NULL:inner;
    }
    if(!best)return &s->any;
    return &(best->type==CSS_S_ID?&s->ids:best->type==CSS_S_CLASS?&s->classes:&s->tags)->head[best->hash&(BUCKETS-1)];
}
static void above(entry_t *e,const css_complex_t *c){
    unsigned n=0;int up=0;
    if(!c->tree)for(const css_simple_t *i=c->last;i;i=i->next){
        if(i->type==CSS_S_ID||i->type==CSS_S_CLASS||i->type==CSS_S_TAG)e->need|=NAME_BITS(i->hash);
        if(i->type==CSS_S_ATTR)e->need|=NAME_BITS(web_hash_lower(i->name,i->length));
    }
    for(const css_simple_t *k=c->last;k&&n<3;k=k->left){
        if(up)for(const css_simple_t *i=k;i&&n<3;i=i->next)if(i->type==CSS_S_ID||i->type==CSS_S_CLASS||i->type==CSS_S_TAG)e->above[n++]=i->hash|1;
        /* A sibling of an ancestor is no ancestor. */
        up=k->combinator==' '||k->combinator=='>';
        if(!up&&k->left)for(;k->left&&k->combinator!=' '&&k->combinator!='>';)k=k->left;
        up=k->combinator==' '||k->combinator=='>';
    }
}
static void filter(css_styler_t *s,const lxb_dom_node_t *n,int step){
    const lxb_dom_element_t *el=(const lxb_dom_element_t *)n;size_t k;const char *v;
#define COUNT(hash) s->filter[((hash)|1)&4095]=(uint16_t)(s->filter[((hash)|1)&4095]+step)
    v=(const char *)lxb_dom_element_local_name((lxb_dom_element_t *)(uintptr_t)n,&k);COUNT(web_hash_lower(v,k));
    if(el->attr_id&&(v=(const char *)lxb_dom_attr_value(el->attr_id,&k)))COUNT(web_hash_lower(v,k));
    if(el->attr_class&&(v=(const char *)lxb_dom_attr_value(el->attr_class,&k)))for(size_t i=0;i<k;){
        while(i<k&&(unsigned char)v[i]<=' ')i++;
        size_t at=i;while(i<k&&(unsigned char)v[i]>' ')i++;
        if(i>at)COUNT(web_hash_lower(v+at,i-at));
    }
#undef COUNT
}
static css_styler_t *styler_of(css_styler_t *s,const lxb_dom_node_t *n,const lxb_dom_node_t **host){ /* whose rules are about the element */
    *host=NULL;if(!s->ctx.inner)return s;
    while(n->parent)n=n->parent;
    css_styler_t *k=s->ctx.inner(n);if(k)*host=s->ctx.host(n);
    return k?k:s;
}
void css_styler_enter(css_styler_t *s,const lxb_dom_node_t *n){const lxb_dom_node_t *h;s=styler_of(s,n,&h);if(s->inside!=(n->parent&&n->parent->type==LXB_DOM_NODE_TYPE_ELEMENT?n->parent:NULL))return;filter(s,n,1);s->inside=n;}
void css_styler_leave(css_styler_t *s,const lxb_dom_node_t *n){const lxb_dom_node_t *h;s=styler_of(s,n,&h);if(s->inside!=n)return;filter(s,n,-1);s->inside=n->parent&&n->parent->type==LXB_DOM_NODE_TYPE_ELEMENT?n->parent:NULL;}
int css_styler_finish(css_styler_t *s){
    unsigned rank=1;rank_layers(s,0,&rank);uint32_t order=0;
    for(size_t i=0;i<s->source_count;i++){
        source_t *x=&s->sources[i];
        for(size_t k=0;k<x->sheet->rule_count;k++){
            const css_rule_t *r=&x->sheet->rules[k];entry_t *e=WEB_NEW(&s->arena,entry_t);if(!e)return 0;
            unsigned l=x->layers[r->layer];
            *e=(entry_t){.rule=r,.order=order++,.ua=x->ua,.layer=(uint16_t)(l?s->layers[l-1].rank:4095),.conds=(uint8_t)(r->cond||x->cond),.source=x,.pseudo=r->selector->pseudo};above(e,r->selector);
            if(r->selector->tree){watch_complex(s,r->selector->last,CSS_ANY);watch_complex(s,r->selector->behind,CSS_SELF);}else watch_complex(s,r->selector->last,CSS_SELF);
            entry_t **b=r->selector->tree==CSS_TREE_PART?&s->parts:r->selector->tree?&s->slotted:css_about_host(r->selector)?&s->hosts:bucket(s,r->selector);e->next=*b;*b=e;
        }
        memset(x->conds,-1,x->sheet->cond_count+1);
    }
    return 1;
}
static int media_holds(css_styler_t *s,const css_cond_t *c){for(;c;c=c->up)if(c->kind==CSS_COND_MEDIA&&!css_media_match(c->text,c->length,&s->ctx.media))return 0;return 1;}
static int holds(css_styler_t *s,const entry_t *e,const lxb_dom_node_t *n,const css_vars_t *vars,float em){
    const source_t *x=e->source;
    if(x->cond){signed char *v=&x->conds[x->sheet->cond_count];if(*v<0)*v=(signed char)media_holds(s,x->cond);if(!*v)return 0;}
    for(const css_cond_t *c=e->rule->cond;c;c=c->up){
        if(c->kind==CSS_COND_MEDIA){signed char *v=&x->conds[c->index];if(*v<0)*v=(signed char)css_media_match(c->text,c->length,&s->ctx.media);if(!*v)return 0;continue;}
        float w=-1,h=-1;
        if(!c->length){if(!s->ctx.container||!s->ctx.container(s->ctx.container_ctx,n,c->name,1,&w,&h))return 0;continue;}
        /* style() asks about any ancestor, a size only about a container. */
        int found=s->ctx.container&&s->ctx.container(s->ctx.container_ctx,n,c->name,memmem(c->text,c->length,"height",6)||memmem(c->text,c->length,"block",5)?2:1,&w,&h);
        if(!found&&!memmem(c->text,c->length,"style(",6))return 0;
        if(!css_container_match(c->text,c->length,w,h,em,vars))return 0;
    }
    return 1;
}
typedef struct {css_styler_t *s,*from;const lxb_dom_node_t *n,*origin;int pseudo;unsigned pseudos;uint64_t names;size_t count;const css_vars_t *vars;float em;uint8_t normal,important;} collect_t; /* from: whose rules; pseudos: there are rules for these of the element; names: NAME_BITS() of all that it has; origin: the slot or the host of ::slotted and ::part */
static void add(collect_t *c,int group,unsigned layer,uint32_t specificity,uint32_t order,const css_decl_t *d,unsigned count,int important){
    css_styler_t *s=c->s;if(WEB_GROW(s->matches,s->match_capacity,c->count+1))return;
    uint32_t spec=specificity>>16>255?0xffffff:specificity&0xffffff;
    s->matches[c->count++]=(match_t){.key=(uint64_t)group<<60|(uint64_t)layer<<48|(uint64_t)spec<<24|(order&0xffffff),.decls=d,.count=count,.important=(uint8_t)important,.ua=group==G_UA||group==G_UA_IMPORTANT};
}
static void walk(collect_t *c,const entry_t *e){
    const uint16_t *filter=!c->origin&&c->from->inside&&c->from->inside==c->n->parent?c->from->filter:NULL;
    for(;e;e=e->next){
        const css_rule_t *r=e->rule;if((e->pseudo!=c->pseudo&&(c->pseudo||c->pseudos>>e->pseudo&1))||(!c->normal&&!e->ua)||(e->need&c->names)!=e->need)continue;
        if(filter&&((e->above[0]&&!filter[e->above[0]&4095])||(e->above[1]&&!filter[e->above[1]&4095])||(e->above[2]&&!filter[e->above[2]&4095])))continue;
        if(e->pseudo!=c->pseudo){c->pseudos|=1u<<e->pseudo;continue;}
        if(c->origin?!css_match_tree(r->selector,c->n,c->origin,&c->s->ctx.state):!css_match(r->selector,c->n,&c->s->ctx.state))continue;
        if(e->conds&&!holds(c->from,e,c->n,c->vars,c->em))continue;
        if(r->normal)add(c,e->ua?G_UA:c->normal,e->layer,r->selector->specificity,e->order,r->decls,r->count,0);
        if(r->important)add(c,e->ua?G_UA_IMPORTANT:c->important,4095u-e->layer,r->selector->specificity,e->order,r->decls,r->count,1);
    }
}
static int by_key(const void *a,const void *b){uint64_t x=((const match_t *)a)->key,y=((const match_t *)b)->key;return x<y?-1:x>y;}
static int mirrored(int p){ /* left and right of right-to-left text */
    switch(p){
#define PAIR(a,b) case CSS_P_##a:return CSS_P_##b;case CSS_P_##b:return CSS_P_##a;
    PAIR(MARGIN_LEFT,MARGIN_RIGHT) PAIR(PADDING_LEFT,PADDING_RIGHT) PAIR(LEFT,RIGHT) PAIR(BORDER_LEFT_WIDTH,BORDER_RIGHT_WIDTH) PAIR(BORDER_LEFT_STYLE,BORDER_RIGHT_STYLE) PAIR(BORDER_LEFT_COLOR,BORDER_RIGHT_COLOR) PAIR(RADIUS_TL,RADIUS_TR) PAIR(RADIUS_BL,RADIUS_BR)
#undef PAIR
    default:return p;
    }
}
static void index_vars(css_vars_t *v,unsigned count,web_arena_t *a){
    if(count<12)return;
    uint32_t n=32;while(n<count*2)n*=2;
    const css_var_t **t=WEB_NEW_N(a,const css_var_t *,n);if(!t)return;
    for(const css_var_t *x=v->list;x;x=x->next){uint32_t i=x->hash&(n-1);while(t[i]&&!(t[i]->hash==x->hash&&t[i]->length==x->length&&!memcmp(t[i]->name,x->name,x->length)))i=(i+1)&(n-1);if(!t[i])t[i]=x;}
    v->mask=n-1;v->table=t;
}
#define REMEMBER(r) do{if(own){s->known[s->known_next]=(__typeof__(s->known[0])){parent,r,key,a->serial};s->known_next=(s->known_next+1)&7;}}while(0)
/* The custom properties of the element. Their own var() is resolved here, so that children inherit results. */
static const css_vars_t *custom(css_styler_t *s,size_t count,const css_vars_t *parent,web_arena_t *a){
    const css_var_t *list=NULL;unsigned n=0;int refer=0;
    /* `*{--a:...}` gives every element the same list: the last few results are kept. */
    uint64_t key=1469598103934665603ull;unsigned own=0;
    for(size_t i=0;i<count;i++)for(unsigned k=0;k<s->matches[i].count;k++)if(s->matches[i].decls[k].prop==CSS_CUSTOM){key=(key^(uint64_t)(uintptr_t)s->matches[i].decls)*1099511628211ull+s->matches[i].important;own++;break;}
    for(size_t i=0;i<count;i++)if(s->matches[i].decls==s->inline_.list)own=0; /* that buffer is used again */
    if(own)for(unsigned i=0;i<8;i++)if(s->known[i].key==key&&s->known[i].parent==parent&&s->known[i].arena==a->serial&&s->known[i].result)return s->known[i].result;
    for(size_t i=0;i<count;i++){ /* from weak to strong: a later one goes in front and hides the earlier */
        const match_t *m=&s->matches[i];
        for(unsigned k=0;k<m->count;k++){
            const css_decl_t *d=&m->decls[k];if(d->prop!=CSS_CUSTOM||d->important!=m->important)continue;
            css_var_t *v=WEB_NEW(a,css_var_t);if(!v)return parent;
            *v=*(const css_var_t *)d->v.p;
            if(d->v.t==CSS_V_INHERIT){const css_var_t *up=css_var_find(parent,v->name,v->length);v->value=up?up->value:NULL;}
            else if(v->value&&(strstr(v->value,"var(")||strstr(v->value,"env(")||strstr(v->value,"VAR(")))refer=1;
            v->next=list;list=v;n++;
        }
    }
    if(!list&&parent&&!s->resets)return parent;
    if(!list&&!s->registered)return parent;
    css_vars_t *v=WEB_NEW(a,css_vars_t);if(!v)return parent;
    *v=(css_vars_t){.parent=parent,.list=list,.registered=s->registered};index_vars(v,n,a);
    if(!refer){REMEMBER(v);return v;}
    css_vars_t *out=WEB_NEW(a,css_vars_t);if(!out)return v;
    *out=*v;out->table=NULL;out->list=NULL;const css_var_t **tail=&out->list;unsigned kept=0;
    for(const css_var_t *x=list;x;x=x->next){
        if(css_var_find(v,x->name,x->length)!=x&&x->value)continue; /* hidden by a stronger one */
        css_var_t *y=WEB_NEW(a,css_var_t);if(!y)return v;
        *y=*x;y->next=NULL;
        if(x->value&&(strstr(x->value,"ar(")||strstr(x->value,"nv(")||strstr(x->value,"AR("))){
            /* A name that refers to itself has no value. */
            size_t len;char self[300];char *r=css_resolve_vars(v,x->value,strlen(x->value),a,&len);
            snprintf(self,sizeof(self),"var(%s)",x->name);if(r&&strstr(x->value,self))r=NULL;
            y->value=r;
        }
        *tail=y;tail=&y->next;kept++;
    }
    index_vars(out,kept,a);REMEMBER(out);return out;
}
static void resolve(css_decls_t *out,const css_decl_t *d,const css_vars_t *vars,web_arena_t *a){
    size_t len=0;out->count=0;out->arena=a;out->base=d->v.base;
    char *text=css_resolve_vars(vars,d->v.p,d->v.len,a,&len);
    if(text)css_parse_pending(out,d,text,len);
}
static const struct replaced *replaced(css_styler_t *s,const css_decl_t *d,const css_vars_t *vars,web_arena_t *a){
    struct replaced *r=&s->replaced[((uintptr_t)d>>4^(uintptr_t)vars>>5)*0x9e3779b1u>>7&511];if(r->from==d&&r->vars==vars&&r->arena==a->serial&&a->chunks)return r;
    resolve(&s->pending,d,vars,a);css_decl_t *list=WEB_NEW_N(a,css_decl_t,s->pending.count+1);*r=(struct replaced){.from=d,.vars=vars,.list=list,.count=list?(unsigned)s->pending.count:0,.arena=a->serial};
    if(list&&s->pending.count)memcpy(list,s->pending.list,s->pending.count*sizeof(*list));
    return r;
}
void css_apply_decl(css_style_t *s,const css_decl_t *d,const css_style_t *up,const css_style_t *initial,const css_env_t *e,web_arena_t *a,uint32_t *set){
    if(d->prop<CSS_LONGHANDS&&d->v.t!=CSS_V_VAR){css_apply(s,d->prop,&d->v,up,initial,e);if(set)set[d->prop>>5]|=1u<<(d->prop&31);return;}
    if(d->prop==CSS_CUSTOM||d->v.t!=CSS_V_VAR)return;
    css_decls_t out={0};resolve(&out,d,e->vars,a);
    for(size_t i=0;i<out.count;i++){int p=out.list[i].prop;if(p<CSS_LONGHANDS&&out.list[i].v.t!=CSS_V_VAR&&(d->prop>=CSS_LONGHANDS||p==d->prop)){css_apply(s,p,&out.list[i].v,up,initial,e);if(set)set[p>>5]|=1u<<(p&31);}}
    free(out.list);
}
void css_style_finish(css_style_t *s,const css_style_t *parent){
    css_color_t c=s->color;
    for(int i=0;i<4;i++){if(s->border_color[i]==CSS_CURRENT)s->border_color[i]=c;if(s->border_style[i]<=CSS_LINE_HIDDEN)s->border_width[i]=0;}
    if(s->outline_color==CSS_CURRENT)s->outline_color=c;
    if(s->text_stroke==CSS_CURRENT&&s->text_stroke_width>0)s->text_stroke=c;
    if(s->column_rule_color==CSS_CURRENT)s->column_rule_color=c;
    if(s->decoration_color==CSS_CURRENT)s->decoration_color=s->text_fill_set?s->text_fill:c;
    if(s->text_align==CSS_TA_MATCH||s->text_align==CSS_TA_HEADER)s->text_align=s->text_align==CSS_TA_HEADER&&parent->text_align==CSS_TA_START?CSS_TA_CENTER:parent->text_align;
    /* visible on one axis only is auto */
    if((s->overflow_x==CSS_OVERFLOW_VISIBLE||s->overflow_x==CSS_OVERFLOW_CLIP)!=(s->overflow_y==CSS_OVERFLOW_VISIBLE||s->overflow_y==CSS_OVERFLOW_CLIP)){
        if(s->overflow_x==CSS_OVERFLOW_VISIBLE)s->overflow_x=CSS_OVERFLOW_AUTO;
        else if(s->overflow_x==CSS_OVERFLOW_CLIP)s->overflow_x=CSS_OVERFLOW_HIDDEN;
        if(s->overflow_y==CSS_OVERFLOW_VISIBLE)s->overflow_y=CSS_OVERFLOW_AUTO;
        else if(s->overflow_y==CSS_OVERFLOW_CLIP)s->overflow_y=CSS_OVERFLOW_HIDDEN;
    }
    if(s->float_>=3)s->float_=(uint8_t)((s->float_==3)==(parent->direction==0)?1:2);
    if(s->clear>=4)s->clear=(uint8_t)((s->clear==4)==(parent->direction==0)?1:2);
    if(s->position==CSS_ABSOLUTE||s->position==CSS_FIXED)s->float_=0;
    int up=parent->display==CSS_D_CONTENTS?parent->outer:parent->display,item=up==CSS_D_FLEX||up==CSS_D_INLINE_FLEX||up==CSS_D_GRID||up==CSS_D_INLINE_GRID||((up==CSS_D_WEBKIT_BOX||up==CSS_D_WEBKIT_INLINE_BOX)&&!parent->line_clamp);s->outer=(uint8_t)up;
    s->was_inline=s->display==CSS_D_INLINE||s->display==CSS_D_INLINE_BLOCK||s->display==CSS_D_INLINE_FLEX||s->display==CSS_D_INLINE_GRID||s->display==CSS_D_INLINE_TABLE;
    if(s->float_||s->position==CSS_ABSOLUTE||s->position==CSS_FIXED||item)switch(s->display){ /* blockified */
    case CSS_D_INLINE:case CSS_D_INLINE_BLOCK:case CSS_D_ROW:case CSS_D_ROW_GROUP:case CSS_D_HEADER_GROUP:case CSS_D_FOOTER_GROUP:case CSS_D_CELL:case CSS_D_COLUMN:case CSS_D_COLUMN_GROUP:case CSS_D_CAPTION:s->display=CSS_D_BLOCK;break;
    case CSS_D_INLINE_FLEX:s->display=CSS_D_FLEX;break;
    case CSS_D_INLINE_GRID:s->display=CSS_D_GRID;break;
    case CSS_D_INLINE_TABLE:s->display=CSS_D_TABLE;break;
    case CSS_D_WEBKIT_INLINE_BOX:s->display=CSS_D_WEBKIT_BOX;break;
    default:break;
    }
}
static void walk_all(collect_t *c){
    const lxb_dom_element_t *el=(const lxb_dom_element_t *)c->n;size_t k;const char *v;uint32_t tag,id=0,seen[256],h;unsigned count=0;
    v=(const char *)lxb_dom_element_local_name((lxb_dom_element_t *)(uintptr_t)c->n,&k);tag=web_hash_lower(v,k);c->names=NAME_BITS(tag);
    for(lxb_dom_attr_t *a=el->first_attr;a;a=a->next){v=(const char *)lxb_dom_attr_local_name(a,&k);h=web_hash_lower(v,k);c->names|=NAME_BITS(h);if(a->qualified_name){v=(const char *)lxb_dom_attr_qualified_name(a,&k);h=web_hash_lower(v,k);c->names|=NAME_BITS(h);}}
    if(el->attr_id&&(v=(const char *)lxb_dom_attr_value(el->attr_id,&k))){id=web_hash_lower(v,k);c->names|=NAME_BITS(id);}else v=NULL;
    const entry_t *ids=v?c->from->ids.head[id&(BUCKETS-1)]:NULL;
    if(el->attr_class&&(v=(const char *)lxb_dom_attr_value(el->attr_class,&k)))for(size_t i=0;i<k;){
        while(i<k&&(unsigned char)v[i]<=' ')i++;
        size_t at=i;while(i<k&&(unsigned char)v[i]>' ')i++;
        if(i==at)break;
        h=web_hash_lower(v+at,i-at);c->names|=NAME_BITS(h);h&=BUCKETS-1;unsigned j=0;while(j<count&&seen[j]!=h)j++;
        if(j<count)continue; /* each bucket is walked once */
        if(count<256)seen[count++]=h;else{uint64_t names=c->names;c->names=~0ull;walk(c,c->from->classes.head[h]);c->names=names;}
    }
    walk(c,c->from->tags.head[tag&(BUCKETS-1)]);walk(c,ids);for(unsigned i=0;i<count;i++)walk(c,c->from->classes.head[seen[i]]);
    walk(c,c->from->any);
}
/* The rules of other trees: of the one in the element, of those with the slots it stands in, of those outside for its part= names. */
static void around(collect_t *c,css_styler_t *own,const lxb_dom_node_t *host){
    css_styler_t *s=c->s;const lxb_dom_node_t *n=c->n,*root=s->ctx.shadow(n),*up;css_state_t *st=&s->ctx.state;css_styler_t *in;
    c->normal=G_DEEP;c->important=G_DEEP_IMPORTANT;
    if(root&&(in=s->ctx.inner(root))&&in->hosts){st->host=n;c->from=in;walk(c,in->hosts);}
    for(const lxb_dom_node_t *slot=s->ctx.slot(n);slot;slot=s->ctx.slot(slot)){
        in=styler_of(s,slot,&up);if(in==s||!in->slotted)continue;
        st->host=up;c->from=in;c->origin=slot;walk(c,in->slotted);
    }
    c->normal=G_PART;c->important=G_PART_IMPORTANT;
    if(own!=s&&css_attr(n,"part",NULL))for(const lxb_dom_node_t *at=host;at;at=up){
        in=styler_of(s,at,&up);st->host=up;c->from=in;c->origin=at;if(in->parts)walk(c,in->parts);
        if(!css_attr(at,"exportparts",NULL))break;
    }
    st->host=NULL;c->origin=NULL;
}
/* All declarations for the element, the strongest last. NULL from css_styler_style() when a pseudo-element has none. */
static void gather(collect_t *c,const char *inline_style,size_t inline_length,web_arena_t *a){
    css_styler_t *s=c->s;const lxb_dom_node_t *n=c->n;s->hints.count=0;s->inline_.count=0;s->ctx.state.budget=20000;
    if(!c->pseudo){
        s->hints.arena=a;css_hints(&s->hints,n);
        if(inline_style){s->inline_.arena=a;s->inline_.base=s->ctx.base;s->inline_.quirks=s->ctx.quirks;css_parse_declarations(&s->inline_,inline_style,inline_length);}
    }
    css_state_t *st=&s->ctx.state;const lxb_dom_node_t *host;css_styler_t *own=styler_of(s,n,&host);
    c->from=s;c->normal=own==s?G_AUTHOR:0;c->important=G_AUTHOR_IMPORTANT;walk_all(c); /* in a shadow tree only the sheet of the browser comes from here */
    if(own!=s){st->host=host;c->from=own;c->normal=G_AUTHOR;walk_all(c);st->host=NULL;}
    if(s->ctx.inner)around(c,own,host);
    if(c->pseudo&&!c->count)return;
    if(s->hints.count)add(c,G_HINT,0,0,0,s->hints.list,(unsigned)s->hints.count,0);
    if(s->inline_.count){add(c,G_INLINE,0,0,0,s->inline_.list,(unsigned)s->inline_.count,0);add(c,G_INLINE_IMPORTANT,0,0,0,s->inline_.list,(unsigned)s->inline_.count,1);}
    qsort(s->matches,c->count,sizeof(match_t),by_key);
}
char *css_styler_kept(css_styler_t *s,const lxb_dom_node_t *n,int pseudo,int kept,const char *inline_style,size_t inline_length){
    collect_t c={.s=s,.n=n,.pseudo=pseudo};web_arena_t a={0};char *r=NULL;gather(&c,inline_style,inline_length,&a);
    for(size_t i=0;i<c.count;i++){
        const match_t *m=&s->matches[i];
        for(unsigned j=0;j<m->count;j++){
            const css_decl_t *d=&m->decls[j];if(d->prop!=CSS_KEPT||d->important!=m->important)continue;
            const css_var_t *v=d->v.p;char *o=css_kept_part(kept,v->name,v->value);if(o){free(r);r=o;}
        }
    }
    web_arena_free(&a);return r;
}
css_style_t *css_styler_style(css_styler_t *s,const lxb_dom_node_t *n,int pseudo,const css_style_t *parent,const char *inline_style,size_t inline_length,web_arena_t *a){
    collect_t c={.s=s,.n=n,.pseudo=pseudo};const css_style_t *up=parent?parent:&s->initial;
    if(pseudo&&parent&&parent->styled&&!(parent->pseudos>>pseudo&1))return NULL;
    c.vars=up->vars;c.em=up->font_size;gather(&c,inline_style,inline_length,a);
    if(pseudo&&!c.count)return NULL;
    css_style_t *out=WEB_NEW(a,css_style_t);if(!out)return NULL;
    *out=s->initial;css_style_inherit(out,up);out->pseudo=(uint8_t)pseudo;out->inherits=0;out->styled=!pseudo;out->pseudos=(uint16_t)c.pseudos;
    const css_decl_t *win[CSS_LONGHANDS],*ua[CSS_LONGHANDS],*parts[32];unsigned part_count;int direction=up->direction,again=0;
restart:
    memset(win,0,sizeof(win));memset(ua,0,sizeof(ua));part_count=0;int author=0;
    for(size_t i=0;i<c.count;i++){
        const match_t *m=&s->matches[i];
        if(!author&&!m->ua){author=1;memcpy(ua,win,sizeof(ua));}
        for(unsigned j=0;j<m->count;j++){
            const css_decl_t *d=&m->decls[j];int p=d->prop;if(d->important!=m->important||p>=CSS_KEPT)continue;
            if(p<CSS_LONGHANDS){if(d->logical&&direction)p=mirrored(p);win[p]=d->v.t==CSS_V_REVERT?ua[p]:d;if(p==CSS_P_TRANSITION||p==CSS_P_ANIMATION){unsigned keep=0;for(unsigned q=0;q<part_count;q++)if(css_shorthand_list(parts[q]->prop)[0]!=p)parts[keep++]=parts[q];part_count=keep;}continue;}
            const short *l=css_shorthand_list(p);if(!l)continue;
            if(l[0]==CSS_P_TRANSITION||l[0]==CSS_P_ANIMATION){if(part_count<32)parts[part_count++]=d;continue;}
            for(;*l>=0;l++){int q=*l;if(d->logical&&direction)q=mirrored(q);win[q]=d;}
        }
    }
    if(!author)memcpy(ua,win,sizeof(ua));
    if(!again&&win[CSS_P_DIRECTION]&&win[CSS_P_DIRECTION]->v.t==CSS_V_KW&&win[CSS_P_DIRECTION]->v.kw!=direction){direction=win[CSS_P_DIRECTION]->v.kw;again=1;goto restart;}
    if((pseudo==CSS_PE_BEFORE||pseudo==CSS_PE_AFTER)&&!win[CSS_P_CONTENT])return NULL;
    out->vars=custom(s,c.count,up->vars,a);
    css_env_t e={.em=up->font_size,.rem=s->initial.font_size,.vw=s->ctx.media.width,.vh=s->ctx.media.height,.line_height=css_line_height(up),.dark=s->ctx.media.dark,.current=up->color,.vars=out->vars,.arena=a};
    if(s->ctx.container){float w=-1,h=-1;if(s->containers&&s->ctx.container(s->ctx.container_ctx,n,NULL,1,&w,&h)&&w>0)e.cqw=w;if(s->containers&&s->ctx.container(s->ctx.container_ctx,n,NULL,2,&w,&h)&&h>0)e.cqh=h;}
    if(!parent||n->parent==NULL||n->parent->type==LXB_DOM_NODE_TYPE_DOCUMENT)e.root=1;
    /* rem is the font size of the root, which css_styler_style() saw first. */
    if(!e.root&&s->ctx.media.width>=0)e.rem=s->initial.em_parent>0?s->initial.em_parent:16;
    static const short first[]={CSS_P_FONT_FAMILY,CSS_P_FONT_SIZE,CSS_P_LINE_HEIGHT,CSS_P_COLOR,CSS_P_DIRECTION};
    for(unsigned i=0;i<CSS_LONGHANDS+5u;i++){
        int p=i<5?first[i]:(int)i-5;const css_decl_t *d=win[p];
        if(i>=5&&(p==CSS_P_FONT_FAMILY||p==CSS_P_FONT_SIZE||p==CSS_P_LINE_HEIGHT||p==CSS_P_COLOR||p==CSS_P_DIRECTION))continue;
        if(d){
            if(d->v.t==CSS_V_INHERIT&&!css_property_inherited(p))out->inherits=1;
            if(d->v.t!=CSS_V_VAR)css_apply(out,p,&d->v,up,&s->initial,&e);
            else{
                const struct replaced *r=replaced(s,d,out->vars,a);const css_decl_t *found=NULL;
                for(unsigned j=0;j<r->count;j++){int q=r->list[j].prop;if(r->list[j].logical&&direction)q=mirrored(q);if(q==p)found=&r->list[j];}
                if(found&&found->v.t==CSS_V_INHERIT)out->inherits=1;
                css_value_t unset={.t=CSS_V_UNSET};css_apply(out,p,found&&found->v.t!=CSS_V_REVERT?&found->v:&unset,up,&s->initial,&e);
            }
        }
        if(i==1){
            /* The default size of monospace text is 13px; sizes that depend on the default one follow it. */
            int mono=out->font_family&&!strcasecmp(out->font_family,"monospace");
            if(mono!=out->font_mono){if(!out->font_fixed)out->font_size*=mono?0.8125f:1/0.8125f;out->font_mono=(uint8_t)mono;}
            e.em=out->font_size;if(e.root){s->initial.em_parent=out->font_size;e.rem=out->font_size;}}
        else if(i==2)e.line_height=css_line_height(out);
        else if(i==3)e.current=out->color;
    }
    for(unsigned i=0;i<part_count;i++){
        if(parts[i]->v.t==CSS_V_TEXT){css_apply_anim_part(out,parts[i],a);continue;}
        resolve(&s->pending,parts[i],out->vars,a);if(s->pending.count)css_apply_anim_part(out,&s->pending.list[0],a);
    }
    out->em_parent=up->font_size;
    out->native=win[CSS_P_BG_COLOR]==ua[CSS_P_BG_COLOR]&&win[CSS_P_BG_IMAGE]==ua[CSS_P_BG_IMAGE]&&win[CSS_P_BORDER_TOP_STYLE]==ua[CSS_P_BORDER_TOP_STYLE]&&win[CSS_P_BORDER_TOP_WIDTH]==ua[CSS_P_BORDER_TOP_WIDTH];
    if(!out->native&&win[CSS_P_BG_COLOR]==ua[CSS_P_BG_COLOR]&&!pseudo&&n->local_name==LXB_TAG_SELECT&&!css_attr(n,"multiple",NULL)&&!css_attr(n,"size",NULL))out->bg_color=0xffefefefu;
    if(s->ctx.animate)s->ctx.animate(s->ctx.animate_ctx,n,pseudo,out,up,&s->initial,&e,a);
    css_style_finish(out,up);
    return a->failed?NULL:out;
}
const css_keyframes_t *css_styler_keyframes(css_styler_t *s,const char *name){
    const css_keyframes_t *last=NULL;
    for(size_t i=0;i<s->source_count;i++)for(const css_keyframes_t *k=s->sources[i].sheet->keyframes;k;k=k->next)if(!strcmp(k->name,name)&&media_holds(s,k->cond))last=k;
    return last;
}
const css_font_face_t *css_styler_font(css_styler_t *s,const css_font_face_t *after){
    int found=after==NULL;
    for(size_t i=0;i<s->source_count;i++)for(const css_font_face_t *f=s->sources[i].sheet->fonts;f;f=f->next){if(found&&media_holds(s,f->cond))return f;if(f==after)found=1;}
    return NULL;
}
