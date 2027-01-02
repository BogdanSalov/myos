/* Lines: measured pieces of text, where they may break, vertical alignment,
 * and the fragments the painter draws. Interface: box.h. */
#include "box.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- measuring ---- */
struct web_width_cache {struct {uint64_t key;float w;} slot[16384];};
static uint64_t font_key(const css_style_t *s){
    uint64_t h=(uint64_t)(uintptr_t)s->font_family*0x9e3779b97f4a7c15ull;uint32_t size;memcpy(&size,&s->font_size,4);
    return (h^size^((uint64_t)(uint16_t)s->font_weight<<32)^((uint64_t)s->font_style<<50)^((uint64_t)s->font_caps<<53))*0xff51afd7ed558ccdull;
}
static float measure(web_tree_t *t,const css_style_t *s,uint64_t font,const char *text,size_t n){
    if(!n)return 0;
    uint64_t h=font;for(size_t i=0;i<n;i++)h=(h^(unsigned char)text[i])*1099511628211ull;
    h^=h>>29;h+=n;if(!h)h=1;
    if(!t->widths)t->widths=calloc(1,sizeof(*t->widths));
    if(t->widths){size_t at=(size_t)(h>>17)&16383;if(t->widths->slot[at].key==h)return t->widths->slot[at].w;float w=t->host->width(t->host->ctx,s,text,n);t->widths->slot[at].key=h;t->widths->slot[at].w=w;return w;}
    return t->host->width(t->host->ctx,s,text,n);
}
static unsigned letters(const char *s,size_t n){unsigned k=0;for(size_t i=0;i<n;i++)if(((unsigned char)s[i]&0xc0)!=0x80)k++;return k;}
float web_text_width(web_tree_t *t,const css_style_t *s,const char *text,size_t n){
    float w=measure(t,s,font_key(s),text,n);if(s->letter_spacing!=0)w+=s->letter_spacing*(float)letters(text,n);
    return w;
}
/* ---- pieces ---- */
enum { SEG_WORD, SEG_SPACE, SEG_TAB, SEG_NEWLINE, SEG_OPEN, SEG_CLOSE, SEG_ATOM, SEG_FLOAT, SEG_OUT };
/* brk: a line may end before this piece; hang: white space that does not count at the end of a line. */
typedef struct {web_box_t *box;uint32_t start,length;float w,soft;uint8_t type,brk,hang,rtl,split;} seg_t; /* soft: of the hyphen it shows when the line ends here */
struct web_segments {seg_t *list;size_t count,capacity;int rtl;};
typedef struct {web_tree_t *t;struct web_segments *s;unsigned prev,before;int prev_space,wrap_here;} cut_t;
static unsigned get(const char *s,size_t n,size_t *used){
    unsigned char c=(unsigned char)s[0];unsigned cp=c;size_t k=c<0x80?1:c<0xe0?2:c<0xf0?3:4;if(k>n)k=1;
    if(k>1){cp=c&(0x7fu>>k);for(size_t i=1;i<k;i++)cp=cp<<6|((unsigned char)s[i]&63);}
    *used=k;return cp;
}
static int ideograph(unsigned c){return (c>=0x2e80&&c<0xa4d0&&c!=0x3000)||(c>=0xac00&&c<0xd7a4)||(c>=0xf900&&c<0xfb00)||(c>=0xff01&&c<0xff61)||(c>=0x1f300&&c<0x1faff)||(c>=0x20000&&c<0x30000);}
static int digit(unsigned c){return c>='0'&&c<='9';}
static int letter(unsigned c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c>=0xc0;}
static int closes(unsigned c){return c==')'||c==']'||c=='}'||c=='!'||c=='?'||c==','||c=='.'||c==':'||c==';'||c=='/'||c=='%'||c==0x2019||c==0x201d||c==0xbb||(c>=0x3001&&c<=0x3002)||c==0xff0c||c==0xff01||c==0xff1f||c==0x300d||c==0xff09||c==0x3011||c==0x30fc;}
static int opens(unsigned c){return c=='('||c=='['||c=='{'||c==0x2018||c==0x201c||c==0xab||c==0x300c||c==0xff08||c==0x3010;}
static int rtl_char(unsigned c){return (c>=0x590&&c<0x900)||(c>=0xfb1d&&c<0xfdff)||(c>=0xfe70&&c<0xfeff);}
static int may_break(unsigned before,unsigned a,unsigned b,const css_style_t *s){ /* between two characters that are no spaces */
    if(!a||a==0xa0||b==0xa0||a==0x2060||b==0x2060||a==0x202f||b==0x202f||b==0x200d||a==0x200d)return 0;
    if(a==0x200b)return 1;if(a==0xad)return s->hyphens!=1;
    if(b==0x200b)return 0;
    if(s->word_break==1)return !closes(b)||1;
    if(a<0x80&&b<0x80){ /* what browsers do with ASCII: after a hyphen and a question mark, and before brackets */
        if(a=='-')return digit(b)?before<0x80&&(digit(before)||letter(before)):!closes(b); /* not in -5 */
        if(a=='?')return !closes(b)&&b!='"'&&b!='\'';
        return (b=='('||b=='<'||b=='['||b=='{')&&!letter(a)&&!digit(a)&&!opens(a)&&a!='<'&&a!='/'&&a!='$'&&a!='\''&&a!='@'&&a!='^'&&a!='_'&&a!='`';
    }
    if(a==0x2010||a==0x2012||a==0x2013||a==0x2026)return !closes(b);
    if(a==0x2014||b==0x2014)return !closes(b)&&!opens(a);
    if(s->word_break==2)return 0;
    if(ideograph(a)||ideograph(b)){if(closes(b)||opens(a))return 0;return 1;}
    return 0;
}
static seg_t *add(cut_t *c,web_box_t *b,int type,uint32_t start,uint32_t length){
    struct web_segments *s=c->s;
    if(s->count==s->capacity){size_t n=s->capacity?s->capacity*2:16;seg_t *k=WEB_NEW_N(&c->t->arena,seg_t,n);if(!k){c->t->failed=1;return NULL;}if(s->count)memcpy(k,s->list,s->count*sizeof(*k));s->list=k;s->capacity=n;}
    seg_t *g=&s->list[s->count++];*g=(seg_t){.box=b,.type=(uint8_t)type,.start=start,.length=length};return g;
}
static int wraps(const css_style_t *s){return s->white_space!=CSS_WS_NOWRAP&&s->white_space!=CSS_WS_PRE&&s->text_wrap!=1;}
static void cut_text(cut_t *c,web_box_t *b){
    const css_style_t *s=b->style;const char *text=b->text;uint32_t n=b->length,i=0;int wrap=wraps(s),keep=s->white_space==CSS_WS_PRE||s->white_space==CSS_WS_PRE_WRAP||s->white_space==CSS_WS_BREAK_SPACES;
    uint64_t font=font_key(s);float space=-1;size_t from=c->s->count;
    while(i<n){
        char ch=text[i];
        if(ch=='\n'){add(c,b,SEG_NEWLINE,i,1);i++;c->prev=0;c->prev_space=0;c->wrap_here=0;continue;}
        if(ch==' '||ch=='\t'){
            uint32_t at=i;if(ch=='\t'){seg_t *g=add(c,b,SEG_TAB,i,1);if(!g)return;g->hang=(uint8_t)keep;i++;c->prev=0;c->prev_space=1;c->wrap_here=wrap;continue;}
            while(i<n&&text[i]==' ')i++;
            if(space<0)space=measure(c->t,s,font," ",1)+s->letter_spacing+s->word_spacing;
            seg_t *g=add(c,b,SEG_SPACE,at,i-at);if(!g)return;
            g->w=space*(float)(i-at);g->hang=s->white_space!=CSS_WS_BREAK_SPACES;c->prev=' ';c->prev_space=1;c->wrap_here=wrap;continue;
        }
        uint32_t at=i;unsigned cp=0;int brk=0;size_t used;
        cp=get(text+i,n-i,&used);
        if(c->prev_space)brk=c->wrap_here;
        else if(c->prev)brk=wrap&&may_break(c->before,c->prev,cp,s);
        int rtl=rtl_char(cp);i+=(uint32_t)used;
        for(unsigned prev=cp,before=c->prev;i<n;){
            if(text[i]==' '||text[i]=='\n'||text[i]=='\t')break;
            cp=get(text+i,n-i,&used);
            if(rtl_char(cp)!=rtl&&(letter(cp)||digit(cp)||rtl_char(cp)))break;
            if(wrap&&may_break(before,prev,cp,s))break;
            before=prev;prev=cp;i+=(uint32_t)used;
        }
        uint32_t end=i;{uint32_t k=end-1;while(k>at&&((unsigned char)text[k]&0xc0)==0x80)k--;c->before=k>at?(unsigned char)text[k-1]:c->prev;c->prev=get(text+k,end-k,&used);}
        seg_t *g=add(c,b,SEG_WORD,at,end-at);if(!g)return;
        g->brk=(uint8_t)brk;g->rtl=(uint8_t)rtl;if(rtl)c->s->rtl=1;
        g->split=wrap&&(s->overflow_wrap||s->word_break==3||s->word_break==1);
        g->w=measure(c->t,s,font,text+at,end-at);if(s->letter_spacing!=0)g->w+=s->letter_spacing*(float)letters(text+at,end-at);
        if(c->prev==0xad&&wrap&&s->hyphens!=1)g->soft=measure(c->t,s,font,"\u2010",3);
        c->prev_space=0;
    }
    /* Browsers count in 1/64 of a pixel and give a text the next whole one: scripts compare such widths. */
    double w=0;seg_t *last=NULL;for(size_t k=c->s->count;k-->from;){seg_t *g=&c->s->list[k];if(g->type!=SEG_WORD&&g->type!=SEG_SPACE)break;w+=g->w;if(!last)last=g;}
    if(last&&w>0)last->w+=(float)(ceil(w*64-0.01)/64-w);
}
static void cut(cut_t *c,web_box_t *k,const css_style_t *parent){
    for(;k&&!c->t->failed;k=k->next){
        if(k->out){add(c,k,SEG_OUT,0,0);continue;}
        if(is_float(k)&&k->inner!=BOX_INLINE){add(c,k,SEG_FLOAT,0,0);continue;}
        switch(k->inner){
        case BOX_TEXT:cut_text(c,k);break;
        case BOX_BREAK:add(c,k,SEG_NEWLINE,0,0);c->prev=0;c->prev_space=0;break;
        case BOX_INLINE:add(c,k,SEG_OPEN,0,0);cut(c,k->first,k->style);add(c,k,SEG_CLOSE,0,0);break;
        default:{
            seg_t *g=add(c,k,SEG_ATOM,0,0);if(!g)return;
            g->brk=(uint8_t)(c->prev_space?c->wrap_here:c->prev&&c->prev!=0xa0&&wraps(parent));c->prev=wraps(parent)?0x200b:0xa0;c->prev_space=0;break;
        }}
    }
}
static struct web_segments *segments(web_tree_t *t,web_box_t *b){
    if(b->segments)return b->segments;
    struct web_segments *s=WEB_NEW(&t->arena,struct web_segments);if(!s){t->failed=1;return NULL;}
    cut_t c={.t=t,.s=s};cut(&c,b->first,b->style);if(b->style->direction)s->rtl=1;
    b->segments=s;return s;
}
void web_intrinsic_lines(web_tree_t *t,web_box_t *b,float *min,float *max){
    struct web_segments *s=segments(t,b);if(!s)return;
    float line=css_len(&b->style->text_indent,0),word=line,hang=0,word_hang=0,floats=0,lo=0,hi=0;int ink=0;
#define WORD_END() do{lo=max_f(lo,word);word=word_hang=0;}while(0)
    for(size_t i=0;i<s->count;i++){
        seg_t *g=&s->list[i];float a,c;
        switch(g->type){
        case SEG_WORD:
            if(g->brk)WORD_END();
            line+=hang;hang=0;word+=word_hang;word_hang=0;ink=1;
            if(g->split&&(g->box->style->overflow_wrap==2||g->box->style->word_break)){ /* anywhere: one letter is enough */
                const char *p=g->box->text+g->start;float one=g->w/max_f((float)letters(p,g->length),1);word=max_f(word,one);
            }else word+=g->w;
            if(g->soft>0)lo=max_f(lo,word+g->soft);
            line+=g->w;break;
        case SEG_SPACE:{
            int soft=g->box->style->white_space<=CSS_WS_NOWRAP||g->box->style->white_space==CSS_WS_PRE_LINE; /* goes away at the ends of a line */
            if(soft&&!ink){if(wraps(g->box->style))WORD_END();break;}
            if(soft)hang+=g->w;else line+=g->w;
            if(wraps(g->box->style))WORD_END();else if(soft)word_hang+=g->w;else word+=g->w;
            break;
        }
        case SEG_TAB:a=g->box->style->font_size*0.6f*max_f(g->box->style->tab_size,1);line+=hang+a;hang=0;if(wraps(g->box->style))WORD_END();else word+=a;ink=1;break;
        case SEG_NEWLINE:WORD_END();hi=max_f(hi,line+floats);line=hang=0;ink=0;if(g->box->style->clear)floats=0;break;
        case SEG_OPEN:web_edges(g->box,0);a=g->box->margin[3]+g->box->padding[3]+g->box->border[3];word+=a;line+=a;break;
        case SEG_CLOSE:a=g->box->margin[1]+g->box->padding[1]+g->box->border[1];word+=a;line+=a;break;
        case SEG_ATOM:
            web_edges(g->box,0);web_intrinsic(t,g->box,&a,&c);if(g->brk)WORD_END();
            word+=word_hang+a+g->box->margin[1]+g->box->margin[3];word_hang=0;ink=1;line+=hang+c+g->box->margin[1]+g->box->margin[3];hang=0;break;
        case SEG_FLOAT:web_edges(g->box,0);web_intrinsic(t,g->box,&a,&c);a+=g->box->margin[1]+g->box->margin[3];c+=g->box->margin[1]+g->box->margin[3];lo=max_f(lo,a);floats+=c;break;
        default:break;
        }
    }
#undef WORD_END
    lo=max_f(lo,word);hi=max_f(hi,line+floats);*min=lo;*max=ceilf(hi*64)/64;
}
/* ---- vertical metrics ---- */
typedef struct {float a,d,line,x;} metrics_t;
static metrics_t metrics(web_tree_t *t,const css_style_t *s){
    metrics_t m;float line;t->host->metrics(t->host->ctx,s,&m.a,&m.d,&line,&m.x);
    float lh=css_line_height(s);m.line=s->line_height.t==CSS_NORMAL?line:s->line_height.pct!=0?web_grid(lh):roundf(lh*64)/64;return m;
}
static float lead(const metrics_t *m){return floorf((m->line-m->a-m->d)/2);} /* half of the leading, above the letters; whole pixels, as browsers do */
/* One inline box that is open on the line; level 0 is the container itself. */
typedef struct {web_box_t *box;metrics_t m;float shift,x0,x1;uint32_t frag;int up;uint8_t align,first,used;float top,bottom;} level_t;
typedef struct {
    web_tree_t *t;web_box_t *b;struct web_segments *s;web_floats_t *floats;float cw,ch,fx,fy,y;
    level_t stack[128];unsigned depth;size_t lines_cap,frags_cap;float min_line;int clamp;
} ifc_t;
static web_frag_t *frag(ifc_t *f,int type,web_box_t *b){
    web_box_t *c=f->b;
    if(c->frag_count==f->frags_cap){size_t n=f->frags_cap?f->frags_cap*2:16;web_frag_t *k=WEB_NEW_N(&f->t->arena,web_frag_t,n);if(!k){f->t->failed=1;return NULL;}if(c->frag_count)memcpy(k,c->frags,c->frag_count*sizeof(*k));c->frags=k;f->frags_cap=n;}
    web_frag_t *g=&c->frags[c->frag_count++];*g=(web_frag_t){.type=(uint8_t)type,.box=b,.depth=(uint16_t)f->depth};return g;
}
static float shift_of(const level_t *parent,const level_t *me,float line){ /* of the baseline, down */
    const css_style_t *s=me->box->style;
    switch(me->align){
    case CSS_VA_SUB:return parent->shift+parent->box->style->font_size*0.2f+1;
    case CSS_VA_SUPER:return parent->shift-parent->box->style->font_size/3-1;
    case CSS_VA_MIDDLE:return parent->shift-parent->m.x/2-(me->m.line/2-(me->m.a+lead(&me->m)));
    case CSS_VA_TEXT_TOP:return parent->shift-parent->m.a+me->m.a+lead(&me->m);
    case CSS_VA_TEXT_BOTTOM:return parent->shift+parent->m.d-me->m.d-lead(&me->m);
    case CSS_VA_LEN:return parent->shift-css_len(&s->vertical_offset,line);
    default:return parent->shift;
    }
}
static void open_level(ifc_t *f,web_box_t *b){
    if(f->depth+1>=128)return;
    level_t *p=&f->stack[f->depth],*l=&f->stack[++f->depth];*l=(level_t){.box=b,.first=1};
    l->m=metrics(f->t,b->style);l->align=b->style->vertical_align;l->shift=shift_of(p,l,l->m.line);l->up=(int)f->depth-1;
}
typedef struct {float top,bottom;float tall_top,tall_bottom;} span_t; /* tall_*: boxes aligned to the line itself */
static void span(span_t *s,float top,float bottom){s->top=min_f(s->top,top);s->bottom=max_f(s->bottom,bottom);}
static void span_level(span_t *s,const level_t *l){
    float half=lead(&l->m);
    if(l->align==CSS_VA_TOP){s->tall_top=max_f(s->tall_top,l->m.line);return;}
    if(l->align==CSS_VA_BOTTOM){s->tall_bottom=max_f(s->tall_bottom,l->m.line);return;}
    span(s,l->shift-l->m.a-half,l->shift-l->m.a-half+l->m.line);
}
/* Pages of old doctypes: an inline box without own text does not make its line higher. */
static void text_level(ifc_t *f,span_t *s,level_t *l){if(f->t->old&&!l->used){l->used=1;span_level(s,l);}}
static float atom_baseline(const web_box_t *k){ /* from the top of the border box */
    if(k->inner==BOX_REPLACED){
        if(k->control==CONTROL_TEXT||k->control==CONTROL_SELECT||k->control==CONTROL_FILE||k->control==CONTROL_DATE)return k->baseline>=0?k->baseline:k->h;
        return k->control==CONTROL_CHECKBOX||k->control==CONTROL_RADIO?k->h:k->h+k->margin[2];
    }
    if(k->inner==BOX_FLOW){
        if(k->style->overflow_y!=CSS_OVERFLOW_VISIBLE&&k->style->overflow_y!=CSS_OVERFLOW_CLIP&&!k->control)return k->h+k->margin[2];
        return k->last_baseline>=0?k->last_baseline:k->h+k->margin[2];
    }
    return k->baseline>=0?k->baseline:k->h+k->margin[2];
}
static void control_baseline(web_tree_t *t,web_box_t *k){
    if(k->control!=CONTROL_TEXT&&k->control!=CONTROL_SELECT&&k->control!=CONTROL_FILE&&k->control!=CONTROL_DATE)return;
    metrics_t m=metrics(t,k->style);float in=k->h-box_vpad(k);k->baseline=content_y(k)+floorf((in-m.a-m.d)/2)+m.a;
}
static size_t fits(ifc_t *f,const seg_t *g,uint32_t start,float room,float *w){ /* letters of a word that fit; one at least */
    const css_style_t *s=g->box->style;const char *p=g->box->text+start;size_t n=g->start+g->length-start,at=0,used;float last=0;
    while(at<n){
        get(p+at,n-at,&used);float now=web_text_width(f->t,s,p,at+used);
        if(at&&now>room+0.01f)break;
        at+=used;last=now;
    }
    *w=last;return at;
}
static void place_float(ifc_t *f,web_box_t *k,float top){
    web_space_t sp={.avail_w=f->cw,.avail_h=f->ch,.force_w=-1,.force_h=-1,.shrink=1};web_edges(k,f->cw);web_layout_box(f->t,k,sp);
    float x;top=f->fy+top;if(k->style->clear)top=web_floats_clear(f->floats,k->style->clear,top);
    top=web_floats_place(f->floats,k->style->float_==2,top,k->w+k->margin[1]+k->margin[3],k->h+k->margin[0]+k->margin[2],f->fx,f->fx+f->cw,&x);if(k->style->shape_outside)web_floats_shape(f->t,f->floats,k);
    k->x=content_x(f->b)+x-f->fx+k->margin[3];k->y=content_y(f->b)+top-f->fy+k->margin[0];web_relative(k,f->cw,f->ch);
}
static void reorder(web_frag_t *v,uint32_t n,int base){ /* visual order of text and atoms on one line */
    uint32_t idx[512],m=0;uint8_t level[512];
    for(uint32_t i=0;i<n&&m<512;i++)if(v[i].type!=FRAG_BOX){idx[m]=i;level[m++]=v[i].reversed?1:base?2:0;}
    if(m<2&&!base)return;
    /* Numbers and Latin inside of right-to-left text keep their own order. */
    for(int l=2;l>=1;l--)for(uint32_t i=0;i<m;){if(level[i]<l){i++;continue;}uint32_t j=i;while(j<m&&level[j]>=l)j++;for(uint32_t a=i,c=j-1;a<c;a++,c--){uint32_t t=idx[a];idx[a]=idx[c];idx[c]=t;uint8_t q=level[a];level[a]=level[c];level[c]=q;}i=j;}
    float gap[512],lo=INFINITY;for(uint32_t i=0;i<n;i++)if(v[i].type!=FRAG_BOX)lo=min_f(lo,v[i].x);
    float end=lo;for(uint32_t i=0,k=0;i<n;i++)if(v[i].type!=FRAG_BOX&&k<512){gap[k++]=max_f(v[i].x-end,0);end=v[i].x+v[i].w;}
    float x=lo;for(uint32_t i=0;i<m;i++){x+=gap[i];v[idx[i]].x=x;x+=v[idx[i]].w;}
    /* Boxes around: what they hold. */
    for(uint32_t i=0;i<n;i++)if(v[i].type==FRAG_BOX){
        float a=INFINITY,c=-INFINITY;
        for(uint32_t k=0;k<n;k++)if(v[k].type!=FRAG_BOX)for(const web_box_t *p=v[k].box->parent;p;p=p->parent)if(p==v[i].box){a=min_f(a,v[k].x);c=max_f(c,v[k].x+v[k].w);break;}
        if(a<c){v[i].x=a-v[i].box->padding[3]-v[i].box->border[3];v[i].w=c-a+box_hpad(v[i].box);}
    }
}
static float clone_edge(const web_box_t *b,int i){return b->style->box_break?b->padding[i]+b->border[i]:0;} /* what box-decoration-break: clone repeats on every line */
static float lines(web_tree_t *t,web_box_t *b,float cw,float ch,web_floats_t *floats,float fx,float fy,float limit){ /* limit: narrower lines, still aligned within cw */
    struct web_segments *s=segments(t,b);b->line_count=b->frag_count=0;b->lines=NULL;b->frags=NULL;b->ellipsed=0;if(!s||t->failed)return 0;
    ifc_t *f=WEB_NEW(&t->arena,ifc_t);if(!f){t->failed=1;return 0;}
    *f=(ifc_t){.t=t,.b=b,.s=s,.floats=floats,.cw=cw,.ch=ch,.fx=fx,.fy=fy};
    f->stack[0]=(level_t){.box=b,.m=metrics(t,b->style)};
    const css_style_t *bs=b->style;float ox=content_x(b),oy=content_y(b),y=0;int align=bs->text_align&15;
    f->clamp=bs->line_clamp&&(bs->display==CSS_D_WEBKIT_BOX||bs->display==CSS_D_WEBKIT_INLINE_BOX)?bs->line_clamp:0;
    const web_box_t *clip=b;while(clip->anonymous&&clip->parent&&clip->style->display==CSS_D_BLOCK&&clip->parent->inner==BOX_FLOW)clip=clip->parent;
    int dots=clip->style->text_overflow&&clip->style->overflow_x!=CSS_OVERFLOW_VISIBLE;
    size_t i=0;uint32_t word_at=0;int first_line=1;
    while(i<s->count){
        /* Which pieces are on this line. */
        float left=fx,right=fx+cw,est=f->stack[f->depth].m.line,x=0,hang=0,indent=first_line?css_len(&bs->text_indent,cw):0;
        web_floats_lines(floats,fy+y,est,&left,&right);x=indent;
        float ends=0,ends_now;for(unsigned d=1;d<=f->depth;d++){x+=clone_edge(f->stack[d].box,3);ends+=clone_edge(f->stack[d].box,1);}
        ends_now=ends;
        size_t end=i,last=0;float last_x=0,last_hang=0,cut_w=0,soft=0,last_soft=0;uint32_t cut_at=0;int content=0,forced=0,have_last=0,any=0;size_t run=i;float run_x=0,run_hang=0;size_t pending[32];unsigned pending_n=0;float hyphen=0;
        /* Leading white space is gone after a soft break. */
        for(;end<s->count;end++){
            seg_t *g=&s->list[end];float w=g->w,room=min_f(right-left,limit)-ends_now;
            if(g->type==SEG_OPEN&&(end==i||s->list[end-1].type!=SEG_OPEN)){run=end;run_x=x;run_hang=hang;}
            if(end>i&&g->brk&&content){ /* an inline box that only opens goes to the next line too */
                int opened=s->list[end-1].type==SEG_OPEN;if(!have_last||soft==0||x+soft<=room+0.02f){last=opened?run:end;last_x=opened?run_x:x;last_hang=opened?run_hang:hang;last_soft=soft;have_last=1;}
            }
            if(g->type==SEG_WORD||g->type==SEG_ATOM||g->type==SEG_SPACE)soft=g->soft;
            if(g->type==SEG_WORD&&end==i&&word_at>g->start)w=web_text_width(t,g->box->style,g->box->text+word_at,g->start+g->length-word_at);
            if(g->type==SEG_ATOM){
                web_space_t sp={.avail_w=cw,.avail_h=ch,.force_w=-1,.force_h=-1,.shrink=1};web_edges(g->box,cw);web_layout_box(t,g->box,sp);control_baseline(t,g->box);
                g->w=w=g->box->w+g->box->margin[1]+g->box->margin[3];
            }else if(g->type==SEG_OPEN){web_edges(g->box,cw);w=g->w=g->box->margin[3]+g->box->padding[3]+g->box->border[3];if(w!=0)any=1;ends_now+=clone_edge(g->box,1);}
            else if(g->type==SEG_CLOSE){w=g->w=g->box->margin[1]+g->box->padding[1]+g->box->border[1];if(w!=0)any=1;room+=clone_edge(g->box,1);ends_now-=clone_edge(g->box,1);}
            else if(g->type==SEG_TAB){
                float tab=g->box->style->tab_size<0?-g->box->style->tab_size:max_f(g->box->style->tab_size,1)*web_text_width(t,g->box->style," ",1);float at=x+hang-indent;
                w=g->w=tab>0?(floorf(at/tab+0.001f)+1)*tab-at:0;x+=hang+w;hang=0;content=1;continue;
            }
            if(g->type==SEG_OUT)continue;
            if(g->type==SEG_FLOAT){
                float fw;web_space_t sp={.avail_w=cw,.avail_h=ch,.force_w=-1,.force_h=-1,.shrink=1};web_edges(g->box,cw);web_layout_box(t,g->box,sp);fw=g->box->w+g->box->margin[1]+g->box->margin[3];
                if((!content&&!any)||x+hang+fw<=room+0.01f){place_float(f,g->box,y);left=fx;right=fx+cw;web_floats_lines(floats,fy+y,est,&left,&right);}
                else if(pending_n<32)pending[pending_n++]=end;
                continue;
            }
            if(g->type==SEG_NEWLINE){forced=1;end++;break;}
            if(g->type==SEG_SPACE){
                if(!content&&g->hang&&g->box->style->white_space<=CSS_WS_NOWRAP){g->w=0;continue;} /* collapses at the start */
                if(!content&&g->hang&&g->box->style->white_space==CSS_WS_PRE_LINE){g->w=0;continue;}
                if(g->hang)hang+=w;else x+=w;
                if(g->box->style->white_space>=CSS_WS_PRE&&g->box->style->white_space!=CSS_WS_PRE_LINE)content=1;
                continue;
            }
            if(x+hang+w>room+0.02f&&w>0&&g->type!=SEG_OPEN&&(g->type!=SEG_CLOSE||hang==0)){
                if(!content&&right-left<cw-0.01f){ /* beside a float there is not enough room: go below it */
                    float next=web_floats_next_line(floats,fy+y)-fy;
                    if(next>y){y=next;left=fx;right=fx+cw;web_floats_lines(floats,fy+y,est,&left,&right);end--;continue;}
                }
                if(g->type==SEG_WORD&&g->split&&(!have_last||g->box->style->word_break==1)){
                    uint32_t from=end==i&&word_at>g->start?word_at:g->start;float part;size_t n=fits(f,g,from,room-x-hang,&part);
                    if(content&&part>room-x-hang+0.01f&&!have_last&&g->brk){break;}
                    if(!(content&&part>room-x-hang+0.01f)&&n<g->start+g->length-from){x+=hang+part;hang=0;cut_at=from+(uint32_t)n;cut_w=part;end++;content=1;break;}
                    if(content&&part>room-x-hang+0.01f&&have_last){end=last;x=last_x+last_soft;hang=last_hang;hyphen=last_soft;break;}
                }
                if(have_last){end=last;x=last_x+last_soft;hang=last_hang;hyphen=last_soft;break;}
            }
            x+=w;if(g->type==SEG_WORD||g->type==SEG_ATOM){x+=hang;hang=0;content=1;}
        }
        if(end==i&&!cut_at)end=i+1; /* always goes on */
        int visible=content||forced;if(!visible)for(size_t k=i;k<end;k++)if((s->list[k].type==SEG_OPEN||s->list[k].type==SEG_CLOSE)&&s->list[k].w!=0)visible=1;
        if(f->clamp&&b->line_count>=(uint32_t)f->clamp){b->ellipsed=1;break;}
        if(b->line_count==f->lines_cap){size_t n=f->lines_cap?f->lines_cap*2:8;web_line_box_t *k=WEB_NEW_N(&t->arena,web_line_box_t,n);if(!k){t->failed=1;return 0;}if(b->line_count)memcpy(k,b->lines,b->line_count*sizeof(*k));b->lines=k;f->lines_cap=n;}
        web_line_box_t *line=&b->lines[b->line_count];*line=(web_line_box_t){.y=oy+y,.frag=b->frag_count};
        /* Alignment. */
        for(size_t k=i;k<end;k++)if(s->list[k].type==SEG_OPEN)ends+=clone_edge(s->list[k].box,1);else if(s->list[k].type==SEG_CLOSE)ends-=clone_edge(s->list[k].box,1);
        float room=right-left,used=x+ends,free=room-used,gap=0;int a=align,final=forced||end>=s->count;
        if(bs->align_last){static const uint8_t to[]={0,CSS_TA_START,CSS_TA_END,CSS_TA_LEFT,CSS_TA_RIGHT,CSS_TA_CENTER,CSS_TA_JUSTIFY,CSS_TA_START};if(final){a=to[bs->align_last];final=0;}}
        if(a==CSS_TA_START)a=bs->direction?CSS_TA_RIGHT:CSS_TA_LEFT;else if(a==CSS_TA_END)a=bs->direction?CSS_TA_LEFT:CSS_TA_RIGHT;
        if(a==CSS_TA_JUSTIFY){
            unsigned spaces=0;
            if(!final&&free>0){size_t stop=end;while(stop>i&&s->list[stop-1].type!=SEG_WORD&&s->list[stop-1].type!=SEG_ATOM)stop--;int seen=0;for(size_t k=i;k<stop;k++){if(s->list[k].type==SEG_SPACE&&seen)spaces+=s->list[k].length;else if(s->list[k].type==SEG_WORD||s->list[k].type==SEG_ATOM)seen=1;}}
            if(spaces)gap=free/(float)spaces;
            a=bs->direction?CSS_TA_RIGHT:CSS_TA_LEFT;if(spaces)a=CSS_TA_LEFT;
        }
        float at=left-fx+indent+(free>0?(a==CSS_TA_CENTER?free/2:a==CSS_TA_RIGHT?free:0):a==CSS_TA_RIGHT&&bs->direction?free:0);
        /* Fragments. The boxes open at the start go on. */
        span_t sp={.top=INFINITY,.bottom=-INFINITY};for(unsigned d=0;d<=f->depth;d++)f->stack[d].used=0;if(!t->old)span_level(&sp,&f->stack[0]);
        for(unsigned d=1;d<=f->depth;d++){level_t *l=&f->stack[d];l->frag=b->frag_count;l->first=0;unsigned keep=f->depth;f->depth=d;web_frag_t *q=frag(f,FRAG_BOX,l->box);f->depth=keep;if(!q)return 0;q->x=at;if(l->box->style->box_break){q->first=1;at+=clone_edge(l->box,3);}span_level(&sp,l);}
        size_t stop=end,ink=end;while(ink>i&&s->list[ink-1].type!=SEG_WORD&&s->list[ink-1].type!=SEG_ATOM&&s->list[ink-1].type!=SEG_TAB)ink--;
        for(size_t k=i;k<stop&&!t->failed;k++){
            seg_t *g=&s->list[k];level_t *l=&f->stack[f->depth];web_frag_t *q;
            switch(g->type){
            case SEG_OPEN:
                open_level(f,g->box);l=&f->stack[f->depth];l->frag=b->frag_count;q=frag(f,FRAG_BOX,g->box);if(!q)return 0;
                at+=g->box->margin[3];q->x=at;q->first=!g->box->no_start;at+=g->box->padding[3]+g->box->border[3];if(!t->old||g->box->padding[0]+g->box->padding[1]+g->box->padding[2]+g->box->padding[3]+g->box->border[0]+g->box->border[1]+g->box->border[2]+g->box->border[3]+fabsf(g->box->margin[1])+fabsf(g->box->margin[3])>0){l->used=1;span_level(&sp,l);}break;
            case SEG_CLOSE:
                if(!f->depth)break;
                at+=g->box->padding[1]+g->box->border[1];q=&b->frags[l->frag];q->w=at-q->x;q->last=!g->box->no_end;q->baseline=l->shift;at+=g->box->margin[1];f->depth--;break;
            case SEG_NEWLINE:
                if(g->box->inner!=BOX_BREAK)break;
                q=frag(f,FRAG_TEXT,g->box);if(!q)return 0;
                text_level(f,&sp,l);q->x=at;q->baseline=l->shift;q->y=l->shift-l->m.a;q->h=l->m.a+l->m.d;q->last=(uint8_t)l->align;break;
            case SEG_OUT:{
                int block=!g->box->style->was_inline;web_out_of_flow(t,g->box,ox+(block?left-fx:at),oy+y);break;
            }
            case SEG_FLOAT:break;
            case SEG_ATOM:{
                web_box_t *c=g->box;q=frag(f,FRAG_ATOM,c);if(!q)return 0;
                q->x=at+c->margin[3];q->w=c->w;q->h=c->h;at+=g->w;int v=c->style->vertical_align;float h=c->h+c->margin[0]+c->margin[2];
                if(v==CSS_VA_TOP){sp.tall_top=max_f(sp.tall_top,h);q->start=1;break;}
                if(v==CSS_VA_BOTTOM){sp.tall_bottom=max_f(sp.tall_bottom,h);q->start=2;break;}
                float base=l->shift,up=atom_baseline(c)+c->margin[0]; /* of the margin box above the baseline */
                if(v==CSS_VA_MIDDLE)base=l->shift-l->m.x/2-h/2+up;
                else if(v==CSS_VA_SUB)base+=l->box->style->font_size*0.2f+1;
                else if(v==CSS_VA_SUPER)base-=l->box->style->font_size/3-1;
                else if(v==CSS_VA_TEXT_TOP)base=l->shift-l->m.a+up;
                else if(v==CSS_VA_TEXT_BOTTOM)base=l->shift+l->m.d-h+up;
                else if(v==CSS_VA_LEN)base-=css_len(&c->style->vertical_offset,metrics(t,c->style).line);
                q->y=base-up+c->margin[0];q->baseline=up-c->margin[0];span(&sp,base-up,base-up+h);break;
            }
            default:{
                uint32_t from=g->start,n=g->length;float w=g->w;
                if(g->type==SEG_WORD&&k==i&&word_at>g->start){n=g->start+g->length-word_at;from=word_at;w=web_text_width(t,g->box->style,g->box->text+from,n);}
                if(g->type==SEG_WORD&&cut_at&&k==stop-1){n=cut_at-from;w=cut_w;}
                if(g->type==SEG_SPACE&&(g->w==0||(k>=ink&&g->box->style->white_space<=CSS_WS_NOWRAP)))break;
                if(g->type==SEG_SPACE&&gap>0)w+=gap*(float)g->length;
                if(g->box->length-from<n)break;
                text_level(f,&sp,l);
                web_frag_t *prev=b->frag_count>line->frag?&b->frags[b->frag_count-1]:NULL;
                int word=g->type==SEG_WORD;
                if(prev&&prev->type==FRAG_TEXT&&prev->box==g->box&&prev->start+prev->length==from&&(!word||prev->reversed==g->rtl)){prev->length+=n;prev->w+=w;at+=w;break;}
                q=frag(f,FRAG_TEXT,g->box);if(!q)return 0;
                q->x=at;q->w=w;q->start=from;q->length=n;q->reversed=word&&g->rtl;q->space=gap;q->baseline=l->shift;q->y=l->shift-l->m.a;q->h=l->m.a+l->m.d;q->last=(uint8_t)l->align;at+=w;break;
            }}
        }
        if(hyphen>0)for(uint32_t k=b->frag_count;k-->line->frag;)if(b->frags[k].type==FRAG_TEXT){
            web_frag_t *q=&b->frags[k];q->ellipsis=3;q->w+=hyphen;at+=hyphen;
            while(++k<b->frag_count)if(b->frags[k].type==FRAG_BOX)b->frags[k].x+=hyphen;
            for(k=line->frag;k<b->frag_count;k++)if(b->frags[k].type==FRAG_BOX&&b->frags[k].last&&b->frags[k].x<=q->x)b->frags[k].w+=hyphen;
            break;
        }
        for(unsigned d=f->depth;d>0;d--){level_t *l=&f->stack[d];web_frag_t *q=&b->frags[l->frag];if(l->box->style->box_break){at+=clone_edge(l->box,1);q->last=1;}q->w=at-q->x;q->baseline=l->shift;}
        /* Heights. */
        if(sp.top>sp.bottom)sp.top=sp.bottom=0;
        float top=sp.top,bottom=sp.bottom;
        if(sp.tall_top>bottom-top)bottom=top+sp.tall_top;
        if(sp.tall_bottom>bottom-top)top=bottom-sp.tall_bottom;
        float h=visible?bottom-top:0,base=-top;
        for(uint32_t k=line->frag;k<b->frag_count;k++){
            web_frag_t *q=&b->frags[k];q->x+=ox;
            if(q->type==FRAG_ATOM){
                web_box_t *c=q->box;if(q->start==1)q->y=top+c->margin[0];else if(q->start==2)q->y=bottom-c->h-c->margin[2];
                q->y+=oy+y+base;c->x=q->x;c->y=q->y;q->start=0;
                web_relative(c,cw,ch);q->x=c->x;q->y=c->y;
            }else if(q->type==FRAG_BOX){
                metrics_t m=metrics(t,q->box->style);float shift=q->baseline;int v=q->box->style->vertical_align;
                if(v==CSS_VA_TOP)shift=top+lead(&m)+m.a;else if(v==CSS_VA_BOTTOM)shift=bottom-lead(&m)-m.d;
                q->y=oy+y+base+shift-m.a-q->box->padding[0]-q->box->border[0];q->h=m.a+m.d+q->box->padding[0]+q->box->border[0]+q->box->padding[2]+q->box->border[2];q->baseline=oy+y+base+shift-q->y;
                if(q->box->style->position==CSS_RELATIVE)q->ellipsis=2;
            }else{
                int v=q->last;q->last=0;
                if(v==CSS_VA_TOP||v==CSS_VA_BOTTOM){metrics_t m=metrics(t,q->box->style);q->baseline=v==CSS_VA_TOP?top+lead(&m)+m.a:bottom-lead(&m)-m.d;q->y=q->baseline-m.a;}
                float a0=q->baseline-q->y;q->y+=oy+y+base;q->baseline=a0;
            }
        }
        if(s->rtl)reorder(b->frags+line->frag,b->frag_count-line->frag,bs->direction);
        /* position:relative of inline boxes moves all they hold */
        for(uint32_t k=line->frag;k<b->frag_count;k++)if(b->frags[k].type==FRAG_BOX&&b->frags[k].ellipsis==2){
            web_frag_t *q=&b->frags[k];const css_style_t *z=q->box->style;q->ellipsis=0;
            float dx=z->inset[3].t!=CSS_AUTO?css_len(&z->inset[3],cw):z->inset[1].t!=CSS_AUTO?-css_len(&z->inset[1],cw):0,dy=z->inset[0].t!=CSS_AUTO?css_len(&z->inset[0],0):z->inset[2].t!=CSS_AUTO?-css_len(&z->inset[2],0):0;
            if(dx==0&&dy==0)continue;
            q->x+=dx;q->y+=dy;
            for(uint32_t m=k+1;m<b->frag_count&&b->frags[m].depth>=q->depth&&!(b->frags[m].type==FRAG_BOX&&b->frags[m].depth==q->depth);m++){b->frags[m].x+=dx;b->frags[m].y+=dy;if(b->frags[m].type==FRAG_ATOM){b->frags[m].box->x+=dx;b->frags[m].box->y+=dy;}}
        }
        if(h>0)for(size_t k=i,seen=0;k<end;k++){int type=s->list[k].type;if(type==SEG_WORD||type==SEG_ATOM)seen=1;else if(type==SEG_OUT&&seen&&!s->list[k].box->style->was_inline)s->list[k].box->static_y+=h;} /* a block comes below the line */
        line->h=h;line->baseline=base;line->count=b->frag_count-line->frag;line->hidden=!visible;
        int clamped=f->clamp&&b->line_count+1==(uint32_t)f->clamp&&end<s->count;
        if(visible&&((dots&&used>room+0.5f)||clamped)){ /* cut with an ellipsis */
            float limit=ox+left-fx+room;
            for(uint32_t k=b->frag_count;k-->line->frag;){
                web_frag_t *q=&b->frags[k];
                if(q->type==FRAG_BOX)continue;
                float dot=q->type==FRAG_TEXT?web_text_width(t,q->box->style,"\u2026",3):web_text_width(t,bs,"\u2026",3);
                if(q->x>=limit-dot&&k>line->frag&&!(q->type==FRAG_TEXT&&clamped&&q->x+q->w+dot<=limit)){q->ellipsis=2;continue;} /* places stay, only the painter leaves it out */
                if(q->type==FRAG_ATOM){if(q->x+q->w>limit-dot)continue;break;}
                float have=limit-q->x-dot;const char *p=q->box->text+q->start;size_t n=q->length;
                while(n&&web_text_width(t,q->box->style,p,n)>have+0.01f){n--;while(n&&((unsigned char)p[n]&0xc0)==0x80)n--;}
                while(clamped&&n&&p[n-1]==' ')n--;
                q->length=(uint32_t)n;q->ellipsis=1;break;
            }
        }
        if(visible){if(b->baseline<0)b->baseline=oy+y+base;b->last_baseline=oy+y+base;}
        b->line_count++;y+=h;first_line=first_line&&!visible;
        if(!visible)for(uint32_t k=line->frag;k<b->frag_count;k++){b->frags[k].y=oy+y;b->frags[k].h=0;}
        for(unsigned k=0;k<pending_n;k++)place_float(f,s->list[pending[k]].box,y);
        if(forced&&s->list[end-1].type==SEG_NEWLINE&&s->list[end-1].box->inner==BOX_BREAK&&s->list[end-1].box->style->clear)y=web_floats_clear(floats,s->list[end-1].box->style->clear,fy+y)-fy;
        if(cut_at){i=end-1;word_at=cut_at;}else{i=end;word_at=0;}
    }
    return y;
}
float web_layout_lines(web_tree_t *t,web_box_t *b,float cw,float ch,web_floats_t *floats,float fx,float fy){
    float h=lines(t,b,cw,ch,floats,fx,fy,INFINITY);
    if(b->style->text_wrap==2&&b->line_count>1&&b->line_count<=6&&!web_floats_any(floats)){ /* lines of about the same length */
        struct web_segments *s=b->segments;for(size_t i=0;i<s->count;i++)if(s->list[i].type==SEG_FLOAT||s->list[i].type==SEG_NEWLINE)return h;
        uint32_t want=b->line_count;float lo=cw/(float)want/2,hi=cw;
        for(int turn=0;turn<12&&hi-lo>0.5f;turn++){float mid=(lo+hi)/2;lines(t,b,cw,ch,floats,fx,fy,mid);if(b->line_count>want)lo=mid;else hi=mid;}
        h=lines(t,b,cw,ch,floats,fx,fy,hi);
    }
    return h;
}
