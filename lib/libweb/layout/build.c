/* Boxes from the DOM: generated content, counters, white space, anonymous
 * boxes around stray text and table parts, blocks inside of inline boxes. */
#include "box.h"
#include "../paint/paint.h"
#include <lexbor/dom/interfaces/text.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wctype.h>

typedef struct {const char *name;int value;unsigned level;} counter_t;
typedef struct {web_tree_t *t;css_styler_t *s;counter_t *counters;size_t counter_count,counter_capacity;unsigned level,depth;int quotes;web_box_t **tops;size_t top_count,top_capacity;} build_t;

static int is_space(char c){return c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\f';}
static int keeps_space(const css_style_t *s){return s->white_space==CSS_WS_PRE||s->white_space==CSS_WS_PRE_WRAP||s->white_space==CSS_WS_BREAK_SPACES;}
static int blank(const web_box_t *b){ /* text that disappears between blocks */
    if(b->inner!=BOX_TEXT||keeps_space(b->style))return 0;
    for(uint32_t i=0;i<b->length;i++)if(!is_space(b->text[i])||(b->text[i]=='\n'&&b->style->white_space==CSS_WS_PRE_LINE))return 0;
    return 1;
}
static int white(const web_box_t *b){if(b->inner!=BOX_TEXT)return 0;for(uint32_t i=0;i<b->length;i++)if(!is_space(b->text[i]))return 0;return 1;} /* nothing but white space, kept or not */
web_box_t *web_box_new(web_tree_t *t,int inner,const css_style_t *s,const lxb_dom_node_t *n){
    web_box_t *b=WEB_NEW(&t->arena,web_box_t);if(!b){t->failed=1;return NULL;}
    b->inner=(uint8_t)inner;b->style=s;b->node=n;b->baseline=b->last_baseline=-1;b->colspan=b->rowspan=1;return b;
}
void web_box_append(web_box_t *p,web_box_t *b){b->parent=p;b->next=NULL;b->prev=p->last;if(p->last)p->last->next=b;else p->first=b;p->last=b;}
void web_box_remove(web_box_t *b){
    web_box_t *p=b->parent;if(!p)return;
    if(b->prev)b->prev->next=b->next;else p->first=b->next;
    if(b->next)b->next->prev=b->prev;else p->last=b->prev;
    b->parent=b->prev=b->next=NULL;
}
static void insert_before(web_box_t *b,web_box_t *at){
    b->parent=at->parent;b->prev=at->prev;b->next=at;if(at->prev)at->prev->next=b;else at->parent->first=b;at->prev=b;
}
static void passed_on(css_style_t *s,const css_style_t *up){css_style_inherit(s,up);for(int i=0;i<4;i++)s->border_color[i]=s->color;s->decoration_color=s->color;}
css_style_t *web_anonymous_style(web_tree_t *t,web_box_t *p,int display){
    if(p->anonymous_style&&p->anonymous_style->display==display)return p->anonymous_style;
    css_style_t *s=WEB_NEW(&t->arena,css_style_t);if(!s){t->failed=1;return NULL;}
    *s=*css_styler_initial(t->styler);s->display=(uint8_t)display;
    for(int i=0;i<4;i++)s->border_width[i]=0;
    s->outline_width=0;passed_on(s,p->style);p->anonymous_kinds=p->anonymous_style!=NULL;p->anonymous_style=s;return s;
}
static int anonymous_in(web_box_t *b,const css_style_t *s){ /* those with this style: some of them stand in inline boxes */
    for(web_box_t *k=b->first;k;k=k->next){
        if(k->anonymous&&!k->node&&k->last&&k->last->node&&k->last->node->local_name==LXB_TAG_RT)return 0; /* ruby() made more of it */
        if(k->style==s?!web_tree_restyled(k):k->inner==BOX_INLINE&&!anonymous_in(k,s))return 0;
    }
    return 1;
}
int web_tree_restyled(web_box_t *b){
    if(b->anonymous_kinds)return 0;
    if(b->anonymous_style)passed_on(b->anonymous_style,b->style);
    return anonymous_in(b,b->anonymous_style);
}
static web_box_t *anonymous(web_tree_t *t,web_box_t *p,int inner,int display){
    css_style_t *s=web_anonymous_style(t,p,display);web_box_t *b=s?web_box_new(t,inner,s,NULL):NULL;if(b)b->anonymous=1;return b;
}
static void remember(web_tree_t *t,const lxb_dom_node_t *n,web_box_t *b){
    web_box_t *k=web_map_get(&t->boxes,n);if(!k){if(web_map_set(&t->boxes,n,b))t->failed=1;return;}
    while(k->same)k=k->same;
    if(k!=b)k->same=b;
}
/* ---- counters and generated text ---- */
static counter_t *counter(build_t *b,const char *name){for(size_t i=b->counter_count;i--;)if(!strcmp(b->counters[i].name,name))return &b->counters[i];return NULL;}
static void counter_new(build_t *b,const char *name,int value){
    counter_t *c=counter(b,name);if(c&&c->level==b->level){c->value=value;return;}
    if(WEB_GROW(b->counters,b->counter_capacity,b->counter_count+1))return;
    b->counters[b->counter_count++]=(counter_t){name,value,b->level};
}
static void counter_add(build_t *b,const char *name,int by,int set){
    counter_t *c=counter(b,name);if(!c){counter_new(b,name,0);c=counter(b,name);if(!c)return;}
    if(set)c->value=by;else c->value+=by;
}
static size_t alphabetic(int n,char first,char *out){char r[16];size_t k=0;while(n>0&&k<15){n--;r[k++]=(char)(first+n%26);n/=26;}for(size_t i=0;i<k;i++)out[i]=r[k-1-i];out[k]=0;return k;}
static void number_text(int n,int style,char out[64]){
    switch(style){
    case CSS_LIST_NONE:*out=0;return;
    case CSS_LIST_DISC:strcpy(out,"\u2022");return;
    case CSS_LIST_CIRCLE:strcpy(out,"\u25e6");return;
    case CSS_LIST_SQUARE:strcpy(out,"\u25aa");return;
    case CSS_LIST_OPEN:strcpy(out,"\u25be");return;
    case CSS_LIST_CLOSED:strcpy(out,"\u25b8");return;
    case CSS_LIST_ZERO:snprintf(out,64,"%02d",n);return;
    case CSS_LIST_LOWER_ALPHA:case CSS_LIST_LOWER_LATIN:if(n>0){alphabetic(n,'a',out);return;}break;
    case CSS_LIST_UPPER_ALPHA:case CSS_LIST_UPPER_LATIN:if(n>0){alphabetic(n,'A',out);return;}break;
    case CSS_LIST_GREEK:if(n>0&&n<25){static const char g[]="αβγδεζηθικλμνξοπρστυφχψω";memcpy(out,g+(n-1)*2,2);out[2]=0;return;}break;
    case CSS_LIST_LOWER_ROMAN:case CSS_LIST_UPPER_ROMAN:
        if(n>0&&n<4000){
            static const struct {int v;const char *s;} r[]={{1000,"m"},{900,"cm"},{500,"d"},{400,"cd"},{100,"c"},{90,"xc"},{50,"l"},{40,"xl"},{10,"x"},{9,"ix"},{5,"v"},{4,"iv"},{1,"i"}};
            size_t k=0;for(int i=0;i<13;i++)while(n>=r[i].v){n-=r[i].v;for(const char *p=r[i].s;*p;p++)out[k++]=(char)(style==CSS_LIST_UPPER_ROMAN?*p-32:*p);}
            out[k]=0;return;
        }
        break;
    default:break;
    }
    snprintf(out,64,"%d",n);
}
typedef struct {char *s;size_t n,cap;} text_t;
static void put(text_t *b,const char *s,size_t n){if(WEB_GROW(b->s,b->cap,b->n+n+1))return;memcpy(b->s+b->n,s,n);b->n+=n;b->s[b->n]=0;}
static void count(build_t *b,const css_style_t *s,const lxb_dom_node_t *n){
    for(const css_counter_t *c=s->counter_reset;c;c=c->next)counter_new(b,c->name,c->value);
    if(n&&(n->local_name==LXB_TAG_OL||n->local_name==LXB_TAG_UL||n->local_name==LXB_TAG_MENU)){
        int start=0;size_t k;const char *v=n->local_name==LXB_TAG_OL?css_attr(n,"start",&k):NULL;if(v)start=atoi(v)-1;
        if(n->local_name==LXB_TAG_OL&&css_attr(n,"reversed",NULL)&&!v){for(const lxb_dom_node_t *c=n->first_child;c;c=c->next)if(c->local_name==LXB_TAG_LI)start++;start++;}
        counter_new(b,"list-item",start);
    }
    int given=0;
    for(const css_counter_t *c=s->counter_increment;c;c=c->next){counter_add(b,c->name,c->value,0);if(!strcmp(c->name,"list-item"))given=1;}
    if(s->display==CSS_D_LIST_ITEM&&!given){
        size_t k;const char *v=n&&n->local_name==LXB_TAG_LI?css_attr(n,"value",&k):NULL;
        if(v)counter_add(b,"list-item",atoi(v),1);
        else counter_add(b,"list-item",n&&n->parent&&n->parent->local_name==LXB_TAG_OL&&css_attr(n->parent,"reversed",NULL)?-1:1,0);
    }
    for(const css_counter_t *c=s->counter_set;c;c=c->next)counter_add(b,c->name,c->value,1);
}
static web_box_t *text_box(build_t *b,web_box_t *parent,const css_style_t *s,const lxb_dom_node_t *n,const char *text,size_t length){
    if(!length)return NULL;
    web_box_t *k=web_box_new(b->t,BOX_TEXT,s,n);if(!k)return NULL;
    k->text=text;k->length=(uint32_t)length;k->is_inline=1;web_box_append(parent,k);return k;
}
/* The content of ::before, ::after or ::marker. */
static void generated(build_t *b,web_box_t *parent,const css_style_t *s,const lxb_dom_node_t *n){
    css_style_t *plain=NULL;
    for(const css_content_t *c=s->content;c;c=c->next){
        char number[64];const char *text=c->text;size_t length=text?strlen(text):0;text_t all={0};
        if(c->type==CSS_CONTENT_ATTR){text=css_attr(n,c->text,&length);if(!text)continue;}
        else if(c->type==CSS_CONTENT_COUNTER){
            if(c->separator)for(size_t i=0;i<b->counter_count;i++){if(strcmp(b->counters[i].name,c->text))continue;number_text(b->counters[i].value,c->style,number);if(all.n)put(&all,c->separator,strlen(c->separator));put(&all,number,strlen(number));}
            if(!all.n){counter_t *k=counter(b,c->text);number_text(k?k->value:0,c->style,number);put(&all,number,strlen(number));}
            text=all.s;length=all.n;
        }else if(c->type==CSS_CONTENT_OPEN_QUOTE){text=b->quotes++%2?"\u2018":"\u201c";length=3;}
        else if(c->type==CSS_CONTENT_CLOSE_QUOTE){if(b->quotes)b->quotes--;text=b->quotes%2?"\u2019":"\u201d";length=3;}
        else if(c->type==CSS_CONTENT_URL){
            if(!plain){plain=WEB_NEW(&b->t->arena,css_style_t);if(!plain)break;*plain=*css_styler_initial(b->s);css_style_inherit(plain,s);for(int i=0;i<4;i++)plain->border_width[i]=0;}
            web_box_t *k=web_box_new(b->t,BOX_REPLACED,plain,NULL);if(!k)break;
            k->is_inline=1;k->text=c->text;
            if(b->t->host->natural&&b->t->host->natural(b->t->host->ctx,NULL,c->text,&k->nat_w,&k->nat_h)){k->has_natural=3;if(k->nat_h>0)k->ratio=k->nat_w/k->nat_h;}
            web_box_append(parent,k);continue;
        }
        if(text&&length){char *copy=web_arena_strndup(&b->t->arena,text,length);if(copy)text_box(b,parent,s,NULL,copy,length);}
        free(all.s);
    }
}
/* ---- elements ---- */
static int inner_of(const css_style_t *s){
    switch(s->display){
    case CSS_D_INLINE:return BOX_INLINE;
    case CSS_D_FLEX:case CSS_D_INLINE_FLEX:return BOX_FLEX;
    case CSS_D_GRID:case CSS_D_INLINE_GRID:return BOX_GRID;
    case CSS_D_TABLE:case CSS_D_INLINE_TABLE:return BOX_TABLE;
    case CSS_D_ROW:return BOX_ROW;
    case CSS_D_ROW_GROUP:case CSS_D_HEADER_GROUP:case CSS_D_FOOTER_GROUP:return BOX_GROUP;
    case CSS_D_CELL:return BOX_CELL;
    case CSS_D_COLUMN:return BOX_COLUMN;
    case CSS_D_COLUMN_GROUP:return BOX_COLUMN_GROUP;
    case CSS_D_CAPTION:return BOX_CAPTION;
    /* The old flex box only matters without -webkit-line-clamp, which is a block. */
    case CSS_D_WEBKIT_BOX:case CSS_D_WEBKIT_INLINE_BOX:return s->line_clamp?BOX_FLOW:BOX_FLEX;
    default:return BOX_FLOW;
    }
}
static int inline_outside(const css_style_t *s){
    switch(s->display){case CSS_D_INLINE:case CSS_D_INLINE_BLOCK:case CSS_D_INLINE_FLEX:case CSS_D_INLINE_GRID:case CSS_D_INLINE_TABLE:case CSS_D_WEBKIT_INLINE_BOX:return 1;default:return 0;}
}
static int makes_bfc(const web_box_t *b){
    const css_style_t *s=b->style;
    if(b->inner!=BOX_FLOW)return b->inner!=BOX_INLINE&&b->inner!=BOX_TEXT;
    return b->is_inline||b->out||s->float_||(b->parent&&b->parent->is_root)||s->display==CSS_D_FLOW_ROOT||b->control||s->column_count||css_is_len(&s->column_width)||(s->contain&3)||s->container_type||s->display==CSS_D_WEBKIT_BOX||s->column_span||
        (((s->overflow_x!=CSS_OVERFLOW_VISIBLE&&s->overflow_x!=CSS_OVERFLOW_CLIP)||(s->overflow_y!=CSS_OVERFLOW_VISIBLE&&s->overflow_y!=CSS_OVERFLOW_CLIP))&&!web_box_of_window(b));
}
static int type_is(const lxb_dom_node_t *n,const char *word){size_t k;const char *v=css_attr(n,"type",&k);return v&&css_word(v,k,word);}
int web_date_kind(const lxb_dom_node_t *n){
    static const char *const names[]={"date","month","week","time","datetime-local"};
    if(n->local_name==LXB_TAG_INPUT&&n->ns==LXB_NS_HTML)for(int i=0;i<5;i++)if(type_is(n,names[i]))return WEB_DATE_DATE+i;
    return WEB_DATE_NONE;
}
static int control_of(const lxb_dom_node_t *n){
    switch(n->local_name){
    case LXB_TAG_INPUT:
        if(type_is(n,"checkbox"))return CONTROL_CHECKBOX;
        if(type_is(n,"radio"))return CONTROL_RADIO;
        if(type_is(n,"range"))return CONTROL_RANGE;
        if(type_is(n,"color"))return CONTROL_COLOR;
        if(type_is(n,"file"))return CONTROL_FILE;
        if(type_is(n,"submit")||type_is(n,"button")||type_is(n,"reset"))return CONTROL_BUTTON;
        return type_is(n,"image")?CONTROL_NONE:web_date_kind(n)?CONTROL_DATE:CONTROL_TEXT;
    case LXB_TAG_TEXTAREA:return CONTROL_TEXTAREA;
    case LXB_TAG_BUTTON:return CONTROL_BUTTON;
    case LXB_TAG_SELECT:{size_t k;const char *v=css_attr(n,"size",&k);return css_attr(n,"multiple",NULL)||(v&&atoi(v)>1)?CONTROL_LIST:CONTROL_SELECT;}
    case LXB_TAG_PROGRESS:return CONTROL_PROGRESS;
    case LXB_TAG_METER:return CONTROL_METER;
    default:return CONTROL_NONE;
    }
}
static float attribute_number(const lxb_dom_node_t *n,const char *name){ /* -1: absent or a percentage */
    size_t k;const char *v=css_attr(n,name,&k);char *end;if(!v||!k)return -1;
    double d=strtod(v,&end);if(end==v||*end=='%'||d<0)return -1;
    css_len_t l;css_env_t e={.em=16,.rem=16,.vw=1024,.vh=768};if(*end&&css_parse_length(v,k,&e,&l)&&!css_has_pct(&l))return l.px;
    return (float)d;
}
/* Images and the like: 1 when the box has no children of its own. */
static int replaced(build_t *b,web_box_t *k,const lxb_dom_node_t *n){
    const web_host_t *h=b->t->host;float w=-1,ht=-1;
    switch(n->local_name){
    case LXB_TAG_IMG:case LXB_TAG_VIDEO:case LXB_TAG_CANVAS:case LXB_TAG_IFRAME:case LXB_TAG_EMBED:case LXB_TAG_AUDIO:break;
    case LXB_TAG_INPUT:if(control_of(n)!=CONTROL_NONE)return 0;break;
    case LXB_TAG_OBJECT:if(!css_attr(n,"data",NULL))return 0;break;
    case LXB_TAG_SVG:{
        size_t m;const char *v=css_attr(n,"viewbox",&m);if(!v)v=css_attr(n,"viewBox",&m);
        w=attribute_number(n,"width");ht=attribute_number(n,"height");
        double q[4]={0};int c=0;
        for(const char *p=v,*end=v?v+m:NULL;p&&p<end&&c<4;){while(p<end&&(is_space(*p)||*p==','))p++;char *e;if(p>=end)break;q[c]=strtod(p,&e);if(e==p)break;p=e;c++;}
        k->has_natural=(uint8_t)((w>=0?1:0)|(ht>=0?2:0));k->nat_w=w>=0?w:0;k->nat_h=ht>=0?ht:0;
        if(c==4&&q[2]>0&&q[3]>0)k->ratio=(float)(q[2]/q[3]);else if(w>0&&ht>0)k->ratio=w/ht;
        return 1;
    }
    default:return 0;
    }
    int is=h->natural?h->natural(h->ctx,n,NULL,&w,&ht):0;
    if(is&&(w>0||ht>0)){k->nat_w=w;k->nat_h=ht;k->has_natural=3;if(ht>0&&w>0&&is==1)k->ratio=w/ht;}
    else if(n->local_name==LXB_TAG_CANVAS){
        w=attribute_number(n,"width");ht=attribute_number(n,"height");k->nat_w=w<0?300:w;k->nat_h=ht<0?150:ht;k->has_natural=3;if(k->nat_h>0)k->ratio=k->nat_w/k->nat_h;
    }else if(n->local_name==LXB_TAG_VIDEO){k->nat_w=300;k->nat_h=150;k->has_natural=3;k->ratio=2;}
    else if(n->local_name==LXB_TAG_IMG||n->local_name==LXB_TAG_INPUT){
        /* No picture: the alternative text takes its place, unless the size is given. */
        size_t m=0;const char *alt=css_attr(n,n->local_name==LXB_TAG_IMG?"alt":"value",&m);
        if(alt&&m&&!css_is_len(&k->style->width)&&!css_is_len(&k->style->height)&&k->style->ratio<=0)return 2;
        k->has_natural=3;
    }
    return 1;
}
static css_style_t *style_of(build_t *b,const lxb_dom_node_t *n,int which,const css_style_t *up){
    web_tree_t *t=b->t;if(t->reuse)return css_reuse_style(t->reuse,b->s,n,which,up,t->host->keep,t->host->ctx);
    size_t k=0;const char *in=which?NULL:css_attr(n,"style",&k);return css_styler_style(b->s,n,which,up,in,k,&t->arena);
}
web_svg_t *web_tree_drawing(web_tree_t *t,const lxb_dom_node_t *n,const css_style_t *s){
    web_arena_t *a=&t->arena;void **at=t->reuse?css_reuse_drawing(t->reuse,n,&a):NULL;if(!at)a=&t->arena;
    if(at&&*at){
        if(t->host->keep)for(const lxb_dom_node_t *k=n;k;){ /* what moves in it goes on */
            t->host->keep(t->host->ctx,k,0);if(k->first_child){k=k->first_child;continue;}
            while(k!=n&&!k->next)k=k->parent;
            k=k==n?NULL:k->next;
        }
        return *at;
    }
    web_svg_t *g=web_svg_build(t->styler,n,s,a,t->host);if(at)*at=g;
    return g;
}
static web_box_t *children(build_t *,web_box_t *,const lxb_dom_node_t *,const css_style_t *);
static web_box_t *pseudo(build_t *b,web_box_t *parent,const lxb_dom_node_t *n,const css_style_t *s,int which){
    css_style_t *p=style_of(b,n,which,s);
    if(!p||p->display==CSS_D_NONE||p->content_kind!=2)return NULL;
    b->level++;count(b,p,NULL);
    web_box_t *k=web_box_new(b->t,inner_of(p),p,n);if(!k)return NULL;
    k->pseudo=(uint8_t)which;k->is_inline=(uint8_t)inline_outside(p);k->out=p->position==CSS_ABSOLUTE||p->position==CSS_FIXED;k->bfc=(uint8_t)makes_bfc(k);
    web_box_append(parent,k);generated(b,k,p,n);b->level--;return k;
}
static void first_letter(build_t *b,web_box_t *k,const lxb_dom_node_t *n){
    css_style_t *s=style_of(b,n,CSS_PE_FIRST_LETTER,k->style);if(!s)return;
    web_box_t *t=k->first;
    while(t&&(blank(t)||(t->first&&t->inner==BOX_INLINE)||(t->first&&t->inner==BOX_FLOW&&!t->is_inline&&!t->out))){if(t->first&&!blank(t))t=t->first;else t=t->next;}
    if(!t||t->inner!=BOX_TEXT)return;
    uint32_t i=0;while(i<t->length&&is_space(t->text[i]))i++;
    uint32_t from=i;
    for(int letters=0;i<t->length&&!letters;){
        unsigned char c=(unsigned char)t->text[i];if(is_space((char)c))break;
        letters=c>=0x80||(c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z');i++;while(i<t->length&&((unsigned char)t->text[i]&0xc0)==0x80)i++;
    }
    if(i==from)return;
    web_box_t *l=web_box_new(b->t,s->float_?BOX_FLOW:BOX_INLINE,s,n),*x=web_box_new(b->t,BOX_TEXT,s,t->node);if(!l||!x)return;
    l->is_inline=s->float_?0:1;l->pseudo=CSS_PE_FIRST_LETTER;l->bfc=s->float_!=0;x->is_inline=1;x->text=t->text+from;x->length=i-from;insert_before(l,t);web_box_append(l,x);t->text+=i;t->length-=i;
    if(!t->length)web_box_remove(t);
}
static char *control_label(build_t *b,const lxb_dom_node_t *n,int control,size_t *length){
    char *text=b->t->host->control_text?b->t->host->control_text(b->t->host->ctx,n):NULL;const char *v=NULL;*length=0;
    if(!text){
        size_t k=0;
        if(control==CONTROL_SELECT){
            const lxb_dom_node_t *best=NULL;
            for(const lxb_dom_node_t *o=n->first_child;o;){
                if(o->type==LXB_DOM_NODE_TYPE_ELEMENT&&o->local_name==LXB_TAG_OPTION){if(!best||css_attr(o,"selected",NULL))best=o;}
                if(o->first_child&&o->local_name==LXB_TAG_OPTGROUP){o=o->first_child;continue;}
                while(!o->next&&o->parent!=n)o=o->parent;
                o=o->next;
            }
            if(best){lxb_char_t *c=lxb_dom_node_text_content((lxb_dom_node_t *)(uintptr_t)best,&k);if(c){text=strndup((char *)c,k);lxb_dom_document_destroy_text(best->owner_document,c);}}
        }else if((v=css_attr(n,"value",&k)))text=strndup(v,k);
        else if(type_is(n,"submit"))text=strdup("Submit");
        else if(type_is(n,"reset"))text=strdup("Reset");
        else if(control==CONTROL_FILE)text=strdup(css_attr(n,"multiple",NULL)?"Choose Files":"Choose File");
    }
    if(!text)return NULL;
    char *copy=web_arena_strndup(&b->t->arena,text,strlen(text));*length=strlen(text);free(text);return copy;
}
static void element(build_t *b,web_box_t *parent,const lxb_dom_node_t *n,const css_style_t *up){
    css_style_t *s=style_of(b,n,0,up);if(!s){b->t->failed=1;return;}
    if(s->display==CSS_D_NONE)return;
    if(b->depth>=400)return;
    b->depth++;b->level++;count(b,s,n);css_styler_enter(b->s,n);
    if(s->display==CSS_D_CONTENTS){pseudo(b,parent,n,s,CSS_PE_BEFORE);children(b,parent,n,s);pseudo(b,parent,n,s,CSS_PE_AFTER);goto out;}
    if(n->local_name==LXB_TAG_BR){web_box_t *x=web_box_new(b->t,BOX_BREAK,s,n);if(x){x->is_inline=1;web_box_append(parent,x);remember(b->t,n,x);}goto out;}
    if(n->local_name==LXB_TAG_WBR){web_box_t *x=text_box(b,parent,s,NULL,"\xe2\x80\x8b",3);if(x)remember(b->t,n,x);goto out;}
    unsigned top=b->t->host->top?b->t->host->top(b->t->host->ctx,n):0;
    if(top){ /* it goes behind everything else, in the order of the layer */
        parent=web_box_new(b->t,BOX_FLOW,up,NULL);if(!parent||WEB_GROW(b->tops,b->top_capacity,b->top_count+1))goto out;
        parent->top=top;b->tops[b->top_count++]=parent;if(s->position!=CSS_ABSOLUTE)s->position=CSS_FIXED;s->float_=0;
        css_style_t *k=style_of(b,n,CSS_PE_BACKDROP,s);
        if(k&&k->display!=CSS_D_NONE){web_box_t *w=web_box_new(b->t,BOX_FLOW,k,n);if(w){w->pseudo=CSS_PE_BACKDROP;w->out=w->bfc=1;w->top=top;web_box_append(parent,w);}}
    }
    web_box_t *x=web_box_new(b->t,inner_of(s),s,n);if(!x)goto out;
    x->top=top;
    x->is_inline=(uint8_t)inline_outside(s);x->out=s->position==CSS_ABSOLUTE||s->position==CSS_FIXED;
    web_box_append(parent,x);remember(b->t,n,x);
    int kind=replaced(b,x,n);
    for(const css_filter_t *f=s->filter;f;f=f->next)if(f->fn==CSS_F_URL)x->svg_filter=web_svg_filter_find(n,f->url,&b->t->arena);
    if(s->clip_path&&s->clip_path->type==7)x->svg_clip=web_svg_clip_find(b->s,n,s->clip_path->text,s,&b->t->arena);
    if(kind==1){x->inner=BOX_REPLACED;x->bfc=1;if(n->local_name==LXB_TAG_SVG)x->svg=web_tree_drawing(b->t,n,s);if(n->local_name==LXB_TAG_VIDEO||n->local_name==LXB_TAG_AUDIO){const css_context_t *q=css_styler_context(b->s);if(q->shadow&&q->shadow(n))children(b,x,n,s);}goto out;} /* the buttons of a player */
    if(kind==2){size_t m;const char *alt=css_attr(n,n->local_name==LXB_TAG_IMG?"alt":"value",&m);if(x->is_inline&&s->display==CSS_D_INLINE)x->inner=BOX_INLINE;text_box(b,x,s,NULL,alt,m);x->bfc=(uint8_t)makes_bfc(x);goto out;}
    x->control=(uint8_t)control_of(n);
    if(x->control){
        if(x->inner==BOX_INLINE)x->inner=BOX_FLOW;
        if(x->control!=CONTROL_BUTTON&&x->control!=CONTROL_LIST){
            x->inner=BOX_REPLACED;x->bfc=1;
            if(x->control==CONTROL_SELECT||x->control==CONTROL_FILE||x->control==CONTROL_DATE){size_t m;x->text=control_label(b,n,x->control,&m);x->length=(uint32_t)m;}
            if(x->control==CONTROL_TEXT||x->control==CONTROL_TEXTAREA)x->extra_style=style_of(b,n,CSS_PE_PLACEHOLDER,s);
            goto out;
        }
        x->bfc=1;
        if(n->local_name==LXB_TAG_INPUT){size_t m;char *t=control_label(b,n,x->control,&m);if(t)text_box(b,x,s,NULL,t,m);goto out;}
    }
    if(n->local_name==LXB_TAG_TD||n->local_name==LXB_TAG_TH){
        float c=attribute_number(n,"colspan"),r=attribute_number(n,"rowspan");
        x->colspan=(uint16_t)(c<1?1:c>1000?1000:c);x->rowspan=(uint16_t)(r<0?1:r>1000?1000:r);if(!r)x->rowspan=1000;
    }else if(n->local_name==LXB_TAG_COL||n->local_name==LXB_TAG_COLGROUP){float c=attribute_number(n,"span");x->colspan=(uint16_t)(c<1?1:c>1000?1000:c);}
    x->bfc=(uint8_t)makes_bfc(x);
    if(s->content_visibility==2&&x->inner!=BOX_INLINE){x->bfc=1;goto out;}
    if(s->display==CSS_D_LIST_ITEM){
        css_style_t *m=style_of(b,n,CSS_PE_MARKER,s);char number[72]="";const char *text=NULL;
        x->list_item=1;
        if(m&&m->content_kind){
            if(m->content_kind==2){web_box_t *hold=web_box_new(b->t,BOX_INLINE,m,NULL);if(hold){generated(b,hold,m,n);if(hold->first)text=hold->first->text;if(text)text=web_arena_strndup(&b->t->arena,text,hold->first->length);}}
        }else if(s->list_type==CSS_LIST_STRING)text=s->list_string;
        else if(s->list_type!=CSS_LIST_NONE||s->list_image){
            counter_t *c=counter(b,"list-item");number_text(c?c->value:1,s->list_type,number);
            if(s->list_type>=CSS_LIST_DECIMAL&&s->list_type!=CSS_LIST_OPEN&&s->list_type!=CSS_LIST_CLOSED)strcat(number,". ");
            text=web_arena_strndup(&b->t->arena,number,strlen(number));
        }
        if(text&&*text){
            if(s->list_position==1){
                web_box_t *mark=web_box_new(b->t,BOX_INLINE,m?m:s,NULL);
                if(mark){size_t len=strlen(text);char *wide=web_arena_alloc(&b->t->arena,len+2);mark->is_inline=1;mark->pseudo=CSS_PE_MARKER;web_box_append(x,mark);if(wide){memcpy(wide,text,len);if(wide[len-1]!=' ')wide[len++]=' ';text_box(b,mark,m?m:s,NULL,wide,len);}}
            }else{x->marker=text;x->extra_style=m;}
        }
    }
    pseudo(b,x,n,s,CSS_PE_BEFORE);children(b,x,n,s);pseudo(b,x,n,s,CSS_PE_AFTER);
    if(x->inner==BOX_FLOW||x->inner==BOX_CELL)first_letter(b,x,n);
out:css_styler_leave(b->s,n);
    while(b->counter_count&&b->counters[b->counter_count-1].level>b->level)b->counter_count--;
    b->level--;b->depth--;
}
static void child(build_t *b,web_box_t *x,const lxb_dom_node_t *c,const css_style_t *s){
    if(c->type==LXB_DOM_NODE_TYPE_ELEMENT)element(b,x,c,s);
    else if(c->type==LXB_DOM_NODE_TYPE_TEXT){const lexbor_str_t *d=&lxb_dom_interface_text((lxb_dom_node_t *)(uintptr_t)c)->char_data.data;if(d->length){web_box_t *t=text_box(b,x,s,c,(const char *)d->data,d->length);if(t)remember(b->t,c,t);}}
}
/* Every annotation (rt) and what stands before it become a small block: the annotation above, both in the middle. */
static void ruby(build_t *b,web_box_t *x){
    web_box_t *from=x->first;x->first=x->last=NULL;web_arena_t *a=&b->t->arena;
    while(from){
        web_box_t *end=from;while(end&&!(end->node&&end->node->local_name==LXB_TAG_RT&&end->inner==BOX_INLINE))end=end->next;
        if(!end){for(web_box_t *k=from,*n;k;k=n){n=k->next;web_box_append(x,k);}return;}
        css_style_t *s=WEB_NEW(a,css_style_t),*r=WEB_NEW(a,css_style_t);web_box_t *k=s&&r?web_box_new(b->t,BOX_FLOW,s,NULL):NULL;if(!k){b->t->failed=1;return;}
        const css_style_t *up=x->style;*s=*css_styler_initial(b->t->styler);css_style_inherit(s,up);for(int i=0;i<4;i++)s->border_width[i]=0;s->outline_width=0;s->display=CSS_D_INLINE_BLOCK;s->text_align=CSS_TA_CENTER;s->text_indent=(css_len_t){.t=CSS_LEN};
        float line=css_line_height(up),p,q,own,small,xh;b->t->host->metrics(b->t->host->ctx,up,&p,&q,&own,&xh);float over=roundf(p*(1-up->font_size/max_f(p+q,1))),hang=-end->style->font_size/2;b->t->host->metrics(b->t->host->ctx,end->style,&p,&q,&small,&xh);
        float spare=(line>0?floorf((line-own)/2):0)+over; /* above the letters; the line does not become higher, as in Chromium */
        *r=*end->style;r->display=CSS_D_BLOCK;r->margin[0]=(css_len_t){.t=CSS_LEN,.px=spare-small};r->margin[2]=(css_len_t){.t=CSS_LEN,.px=-spare};if(!x->last)r->margin[3]=(css_len_t){.t=CSS_LEN,.px=hang};if(!end->next)r->margin[1]=(css_len_t){.t=CSS_LEN,.px=hang};r->white_space=CSS_WS_NOWRAP;
        k->anonymous=k->is_inline=k->bfc=1;web_box_t *next=end->next;end->inner=BOX_FLOW;end->is_inline=0;end->style=r;web_box_append(k,end);
        for(web_box_t *i=from,*n;i!=end;i=n){n=i->next;web_box_append(k,i);}
        web_box_append(x,k);from=next;
    }
}
static web_box_t *children(build_t *b,web_box_t *x,const lxb_dom_node_t *n,const css_style_t *s){
    const css_context_t *q=css_styler_context(b->s);const lxb_dom_node_t *in=q->shadow?q->shadow(n):NULL;int given=0;
    if(!in&&q->slot&&n->local_name==LXB_TAG_SLOT){ /* the children of the host that stand here, else its own */
        const lxb_dom_node_t *top=n;while(top->parent)top=top->parent;
        const lxb_dom_node_t *host=q->host(top);
        if(host)for(const lxb_dom_node_t *c=host->first_child;c&&!b->t->failed;c=c->next)if((c->type==LXB_DOM_NODE_TYPE_ELEMENT||c->type==LXB_DOM_NODE_TYPE_TEXT)&&q->slot(c)==n){given=1;child(b,x,c,s);}
    }
    if(!in&&n->local_name==LXB_TAG_DETAILS&&!css_attr(n,"open",NULL)){for(const lxb_dom_node_t *c=n->first_child;c;c=c->next)if(c->local_name==LXB_TAG_SUMMARY){child(b,x,c,s);break;}return x;} /* closed */
    if(!given)for(const lxb_dom_node_t *c=(in?in:n)->first_child;c&&!b->t->failed;c=c->next)child(b,x,c,s);
    if(n->local_name==LXB_TAG_RUBY&&x->inner==BOX_INLINE)ruby(b,x);
    return x;
}
/* ---- white space and case ---- */
typedef struct {int space;web_box_t *space_in;int word;} space_t;
static size_t put_utf8(unsigned cp,char *o){
    if(cp<0x80){o[0]=(char)cp;return 1;}
    if(cp<0x800){o[0]=(char)(0xc0|(cp>>6));o[1]=(char)(0x80|(cp&63));return 2;}
    if(cp<0x10000){o[0]=(char)(0xe0|(cp>>12));o[1]=(char)(0x80|((cp>>6)&63));o[2]=(char)(0x80|(cp&63));return 3;}
    o[0]=(char)(0xf0|(cp>>18));o[1]=(char)(0x80|((cp>>12)&63));o[2]=(char)(0x80|((cp>>6)&63));o[3]=(char)(0x80|(cp&63));return 4;
}
static unsigned get_utf8(const char *s,size_t n,size_t *used){
    unsigned char c=(unsigned char)s[0];unsigned cp=c;size_t k=c<0x80?1:c<0xe0?2:c<0xf0?3:4;if(k>n)k=1;
    if(k>1){cp=c&(0x7f>>k);for(size_t i=1;i<k;i++)cp=cp<<6|((unsigned char)s[i]&63);}
    *used=k;return cp;
}
static void collapse(build_t *b,web_box_t *t,space_t *st){
    const css_style_t *s=t->style;int keep=keeps_space(s),lines=s->white_space==CSS_WS_PRE_LINE;
    /* Nothing to do for most text. */
    int plain=s->text_transform==0;
    if(plain){
        int prev=st->space;uint32_t i=0;
        for(;i<t->length;i++){char c=t->text[i];if(c=='\r')break;if(keep)continue;if(c=='\n'||c=='\t'||c=='\f')break;if(c==' '){if(prev)break;prev=1;}else prev=0;}
        if(i==t->length){if(keep){st->space=0;}else st->space=prev;return;}
    }
    char *out=web_arena_alloc(&b->t->arena,(size_t)t->length*3+4);size_t n=0;if(!out){b->t->failed=1;return;}
    for(uint32_t i=0;i<t->length;){
        char c=t->text[i];
        if(c=='\r'){i++;if(i<t->length&&t->text[i]=='\n')continue;c='\n';if(!keep&&!lines)c=' ';if(keep||lines){out[n++]='\n';st->space=1;continue;}i--;}
        if(!keep&&is_space(c)){
            uint32_t at=i;int newline=0;while(i<t->length&&is_space(t->text[i])){if(t->text[i]=='\n')newline=1;i++;}
            (void)at;
            if(lines&&newline){while(n&&out[n-1]==' ')n--;for(uint32_t k=at;k<i;k++)if(t->text[k]=='\n')out[n++]='\n';st->space=1;}
            else if(!st->space){out[n++]=' ';st->space=1;}
            st->word=0;continue;
        }
        st->space=0;if(is_space(c))st->word=0;
        if(s->text_transform){
            size_t used;unsigned cp=get_utf8(t->text+i,t->length-i,&used);i+=(uint32_t)used;
            int letter=cp>=0x80||(cp>='a'&&cp<='z')||(cp>='A'&&cp<='Z')||(cp>='0'&&cp<='9');
            if(s->text_transform==1&&cp==0xdf){out[n++]='S';out[n++]='S';st->word=1;continue;}
            if(s->text_transform==1||(s->text_transform==3&&letter&&!st->word))cp=(unsigned)towupper((wint_t)cp);
            else if(s->text_transform==2)cp=(unsigned)towlower((wint_t)cp);
            if(letter)st->word=1;else if(cp!='\''&&cp!=0x2019)st->word=0;
            n+=put_utf8(cp,out+n);continue;
        }
        out[n++]=c;i++;
    }
    t->text=out;t->length=(uint32_t)n;
}
static void spaces(build_t *b,web_box_t *k,space_t *st){ /* one inline formatting context, in order */
    for(web_box_t *next;k;k=next){
        next=k->next;
        if(k->inner==BOX_TEXT)collapse(b,k,st);
        else if(k->inner==BOX_BREAK)st->space=1,st->word=0;
        else if(k->inner==BOX_INLINE)spaces(b,k->first,st);
        else if(!k->out&&!is_float(k)){st->space=0;st->word=0;}
    }
}
/* ---- anonymous boxes ---- */
static int table_part(const web_box_t *b){return b->inner>=BOX_GROUP&&b->inner<=BOX_COLUMN_GROUP;}
/* Wraps runs of children that `in` accepts into a new box. */
static void wrap(build_t *b,web_box_t *p,int (*in)(const web_box_t *),int inner,int display,int is_inline){
    for(web_box_t *k=p->first,*next;k;k=next){
        next=k->next;if(!in(k))continue;
        web_box_t *w=anonymous(b->t,p,inner,display);if(!w)return;
        w->bfc=1;w->is_inline=(uint8_t)is_inline;insert_before(w,k);
        for(;k;k=next){
            next=k->next;
            if(!in(k)){if(!white(k))break;web_box_t *z=next;while(z&&white(z))z=z->next;if(!z||!in(z))break;}
            web_box_remove(k);web_box_append(w,k);
        }
        next=w->next;
    }
}
static int not_row_child(const web_box_t *b){return b->inner!=BOX_CELL&&!b->out&&!blank(b);}
static int not_group_child(const web_box_t *b){return b->inner!=BOX_ROW&&!b->out&&!blank(b);}
static int not_table_child(const web_box_t *b){return b->inner!=BOX_ROW&&b->inner!=BOX_GROUP&&b->inner!=BOX_CAPTION&&b->inner!=BOX_COLUMN&&b->inner!=BOX_COLUMN_GROUP&&!b->out&&!blank(b);}
static int inline_child(const web_box_t *b){return b->is_inline&&!b->out&&!white(b);}
static void drop_blank(web_box_t *p){for(web_box_t *k=p->first,*next;k;k=next){next=k->next;if(blank(k))web_box_remove(k);}}
static void drop_white(web_box_t *p){for(web_box_t *k=p->first,*next;k;k=next){next=k->next;if(white(k))web_box_remove(k);}}
static int holds_block(const web_box_t *p){ /* a block in the flow below this inline box */
    for(const web_box_t *k=p->first;k;k=k->next){
        if(k->inner==BOX_INLINE){if(holds_block(k))return 1;}
        else if(!k->is_inline&&!k->out&&!is_float(k))return 1;
    }
    return 0;
}
typedef struct {build_t *b;web_box_t *block,*line;web_box_t *chain[64],*open[64];unsigned depth,opened;} split_t;
static web_box_t *line_end(split_t *s){ /* where inline content goes now */
    if(!s->line){s->line=anonymous(s->b->t,s->block,BOX_FLOW,CSS_D_BLOCK);if(!s->line)return NULL;web_box_append(s->block,s->line);s->opened=0;}
    web_box_t *at=s->opened?s->open[s->opened-1]:s->line;
    while(s->opened<s->depth){
        web_box_t *from=s->chain[s->opened],*c=web_box_new(s->b->t,BOX_INLINE,from->style,from->node);if(!c)return NULL;
        c->is_inline=1;c->pseudo=from->pseudo;c->no_start=from->no_start;c->no_end=1;from->no_start=1;from->hidden=1; /* `from` itself is not in the tree any more */
        if(from->node&&!from->pseudo)remember(s->b->t,from->node,c);
        web_box_append(at,c);s->open[s->opened++]=at=c;
    }
    return at;
}
static void split(split_t *s,web_box_t *k){
    for(web_box_t *next;k;k=next){
        next=k->next;k->parent=k->prev=k->next=NULL;
        if(k->inner==BOX_INLINE&&s->depth<64&&holds_block(k)){
            k->parent=s->depth?s->chain[s->depth-1]:NULL;k->holder=s->block;k->hidden=1;s->chain[s->depth++]=k;split(s,k->first);
            if(s->opened==s->depth){s->open[s->opened-1]->no_end=0;s->opened--;}
            s->depth--;continue;
        }
        if(!k->is_inline&&!k->out&&!is_float(k)){
            s->line=NULL;s->opened=0;if(s->depth)k->holder=s->chain[s->depth-1];
            web_box_append(s->block,k);continue;
        }
        if(blank(k)&&!s->line)continue;
        if((k->out||is_float(k))&&!s->line&&!s->depth){web_box_append(s->block,k);continue;}
        web_box_t *at=line_end(s);if(!at)return;
        web_box_append(at,k);
    }
}
static int has_ink(const web_box_t *k){for(;k;k=k->next)if(k->inner==BOX_INLINE?has_ink(k->first)||k->style->border_width[1]+k->style->border_width[3]>0||k->style->padding[3].px>0||k->style->padding[1].px>0:!blank(k))return 1;return 0;}
static void normalize(build_t *b,web_box_t *p){
    switch(p->inner){
    case BOX_REPLACED:if(p->first)break;return;
    case BOX_TEXT:case BOX_BREAK:return;
    case BOX_TABLE:wrap(b,p,not_table_child,BOX_ROW,CSS_D_ROW,0);drop_blank(p);break;
    case BOX_GROUP:wrap(b,p,not_group_child,BOX_ROW,CSS_D_ROW,0);drop_blank(p);break;
    case BOX_ROW:wrap(b,p,not_row_child,BOX_CELL,CSS_D_CELL,0);drop_blank(p);break;
    case BOX_COLUMN:p->first=p->last=NULL;return;
    case BOX_COLUMN_GROUP:for(web_box_t *k=p->first,*next;k;k=next){next=k->next;if(k->inner!=BOX_COLUMN)web_box_remove(k);}return;
    case BOX_FLEX:case BOX_GRID:
        wrap(b,p,table_part,BOX_TABLE,CSS_D_TABLE,0);wrap(b,p,inline_child,BOX_FLOW,CSS_D_BLOCK,0);drop_white(p);break;
    default:{
        wrap(b,p,table_part,BOX_TABLE,p->inner==BOX_INLINE?CSS_D_INLINE_TABLE:CSS_D_TABLE,p->inner==BOX_INLINE);
        if(p->inner==BOX_INLINE)break;
        int inlines=0,blocks=0;
        for(web_box_t *k=p->first;k;k=k->next){
            if(k->inner==BOX_INLINE&&holds_block(k))blocks=1;
            if(k->out||is_float(k))continue;
            if(k->is_inline){if(!blank(k))inlines=1;}else blocks=1;
        }
        if(blocks){
            split_t s={.b=b,.block=p};web_box_t *first=p->first;p->first=p->last=NULL;split(&s,first);
            for(web_box_t *k=p->first,*next;k;k=next){next=k->next;if(k->anonymous&&k->inner==BOX_FLOW&&!has_ink(k->first)){
                /* Only white space: what floats or is absolute stays, the rest goes. */
                for(web_box_t *i=k->first,*n;i;i=n){n=i->next;if(i->out||is_float(i)){web_box_remove(i);insert_before(i,k);}}
                if(!k->first||!has_ink(k->first))web_box_remove(k);}}
        }else if(!inlines){drop_blank(p);p->lines_only=p->first!=NULL&&p->first->inner==BOX_INLINE;int any=0;for(web_box_t *k=p->first;k;k=k->next)if(k->is_inline&&!k->out&&!is_float(k))any=1;p->lines_only=(uint8_t)any;}
        else p->lines_only=1;
    }}
    for(web_box_t *k=p->first;k;k=k->next){
        normalize(b,k);
        if(k->inner==BOX_FLOW&&!k->lines_only&&k->anonymous)k->lines_only=k->first!=NULL&&!holds_block(k);
    }
    if(p->lines_only&&p->inner!=BOX_INLINE){space_t st={.space=1};spaces(b,p->first,&st);}
}
web_tree_t *web_tree_build(css_styler_t *s,css_reuse_t *reuse,const lxb_dom_node_t *root,const web_host_t *host,float width,float height){
    web_tree_t *t=calloc(1,sizeof(*t));if(!t)return NULL;
    t->host=host;t->styler=s;t->reuse=reuse;t->old=root->owner_document->compat_mode==LXB_DOM_DOCUMENT_CMODE_QUIRKS?2:root->owner_document->compat_mode==LXB_DOM_DOCUMENT_CMODE_LIMITED_QUIRKS;t->above=css_styler_context(s)->state.above;t->width=width;t->height=height;t->arena.limit=512u<<20;
    build_t b={.t=t,.s=s};css_style_t *page=reuse?css_reuse_root(reuse):WEB_NEW(&t->arena,css_style_t);
    if(page){*page=*css_styler_initial(s);page->em_parent=0;page->display=CSS_D_BLOCK;for(int i=0;i<4;i++)page->border_width[i]=0;page->outline_width=0;t->root=web_box_new(t,BOX_FLOW,page,NULL);}
    if(!t->root){web_tree_free(t);return NULL;}
    t->root->bfc=1;t->root->is_root=1;if(root)element(&b,t->root,root,page);
    for(unsigned k=1;b.top_count&&k<100000;k++){int more=0;for(size_t i=0;i<b.top_count;i++){if(b.tops[i]->top==k)for(web_box_t *x=b.tops[i]->first,*next;x;x=next){next=x->next;web_box_append(t->root,x);}more|=b.tops[i]->top>k;}if(!more)break;}
    normalize(&b,t->root);free(b.counters);free(b.tops);return t;
}
web_box_t *web_tree_box(const web_tree_t *t,const lxb_dom_node_t *n){web_box_t *b=web_map_get(&t->boxes,n);while(b&&b->hidden&&b->same)b=b->same;return b;}
