/* Selectors: parsing and matching against the Lexbor tree. Interface: css.h. */
#include "values.h"
#include <string.h>
#include <lexbor/dom/interfaces/text.h>
#include <strings.h>

static const struct {const char *name;uint8_t id;} pseudo_classes[]={
    {"hover",PC_HOVER},{"active",PC_ACTIVE},{"focus",PC_FOCUS},{"focus-visible",PC_FOCUS_VISIBLE},{"-moz-focusring",PC_FOCUS_VISIBLE},{"focus-within",PC_FOCUS_WITHIN},{"target",PC_TARGET},{"target-within",PC_TARGET_WITHIN},
    {"link",PC_LINK},{"any-link",PC_LINK},{"-webkit-any-link",PC_LINK},{"first-child",PC_FIRST},{"last-child",PC_LAST},{"only-child",PC_ONLY},{"first-of-type",PC_FIRST_TYPE},{"last-of-type",PC_LAST_TYPE},{"only-of-type",PC_ONLY_TYPE},
    {"empty",PC_EMPTY},{"root",PC_ROOT},{"scope",PC_SCOPE},{"checked",PC_CHECKED},{"default",PC_CHECKED},{"disabled",PC_DISABLED},{"enabled",PC_ENABLED},{"required",PC_REQUIRED},{"optional",PC_OPTIONAL},{"read-only",PC_READ_ONLY},{"read-write",PC_READ_WRITE},
    {"placeholder-shown",PC_PLACEHOLDER},{"valid",PC_VALID},{"in-range",PC_VALID},{"invalid",PC_INVALID},{"out-of-range",PC_INVALID},{"indeterminate",PC_INDETERMINATE},{"open",PC_OPEN},{"popover-open",PC_POPOVER},{"modal",PC_MODAL},{"fullscreen",PC_FULLSCREEN},{"-webkit-full-screen",PC_FULLSCREEN},{"-moz-full-screen",PC_FULLSCREEN},{"defined",PC_DEFINED}};
/* Known names that never match here. */
static const char never[]="visited|autofill|-webkit-autofill|user-invalid|user-valid|-moz-ui-invalid|playing|paused|picture-in-picture|current|past|future|local-link|blank|active-view-transition|seeking|muted|buffering|stalled|xr-overlay|-webkit-drag|state|window-inactive|horizontal|vertical|increment|decrement|start|end|double-button|single-button|no-button|corner-present|-moz-placeholder";

typedef struct {web_arena_t *a;const css_selector_t *parent;unsigned depth;int uses_parent;} sel_t;
static css_selector_t *list(sel_t *,css_cur_t *,int relative,int forgiving);
static css_simple_t *simple(sel_t *s,int type){css_simple_t *n=WEB_NEW(s->a,css_simple_t);if(n)n->type=(uint8_t)type;return n;}
static void name(sel_t *s,css_simple_t *n,const css_tok_t *t){n->name=css_dup(s->a,t->s,t->n);if(n->name){n->length=strlen(n->name);n->hash=web_hash(n->name,n->length);}}
static void lower(const char *from){for(char *p=(char *)(uintptr_t)from;p&&*p;p++)if(*p>='A'&&*p<='Z')*p+=32;}
static uint32_t widest(const css_selector_t *l){uint32_t m=0;for(const css_complex_t *c=l?l->first:NULL;c;c=c->next)if(c->specificity>m)m=c->specificity;return m;}
static int stateful(const css_selector_t *l){for(const css_complex_t *c=l?l->first:NULL;c;c=c->next)if(c->stateful)return 1;return 0;}
static int nth(css_cur_t *c,int *a,int *b){ /* an+b */
    char t[40];size_t n=0;const char *of=NULL;css_cur_t k=*c;
    css_skip_ws(&k);
    for(;k.p<k.end&&n+1<sizeof(t);k.p++){
        char ch=*k.p;if(ch>='A'&&ch<='Z')ch+=32;
        if((ch=='o'||ch=='O')&&n&&!memcmp(k.p,"of",2>(k.end-k.p)?(size_t)(k.end-k.p):2)&&(t[n-1]=='n'||(t[n-1]>='0'&&t[n-1]<='9')||t[0]=='e'||t[0]=='o')&&k.p[-1]<=' '){of=k.p;break;}
        if(ch>' ')t[n++]=ch;
    }
    t[n]=0;k.p=of?of:k.end;*c=k;
    if(!strcmp(t,"odd")){*a=2;*b=1;return 1;}
    if(!strcmp(t,"even")){*a=2;*b=0;return 1;}
    const char *p=t;int sign=1,v=0,digits=0;*a=*b=0;
    if(*p=='+'||*p=='-'){sign=*p=='-'?-1:1;p++;}
    while(*p>='0'&&*p<='9'){if(v<100000)v=v*10+(*p-'0');p++;digits=1;}
    if(*p!='n'){*b=sign*v;return digits&&!*p;}
    *a=sign*(digits?v:1);p++;if(!*p)return 1;
    if(*p!='+'&&*p!='-')return 0;
    sign=*p=='-'?-1:1;p++;if(*p<'0'||*p>'9')return 0;
    for(v=0;*p>='0'&&*p<='9';p++)if(v<100000)v=v*10+(*p-'0');
    *b=sign*v;return !*p;
}
static int attribute(sel_t *s,css_cur_t in,css_simple_t *n){
    css_tok_t t=css_next_solid(&in);
    if(css_delim(&in,'|'))t=css_next_solid(&in); /* a namespace */
    if(t.t!=CSS_T_IDENT)return 0;
    name(s,n,&t);lower(n->name);
    t=css_next_solid(&in);if(t.t==CSS_T_END)return 1;
    if(t.t!=CSS_T_DELIM)return 0;
    n->op=(uint8_t)t.c;
    if(t.c!='='){if(!strchr("~|^$*",t.c)||!css_delim(&in,'='))return 0;}
    t=css_next_solid(&in);if(t.t!=CSS_T_STRING&&t.t!=CSS_T_IDENT&&t.t!=CSS_T_NUM&&t.t!=CSS_T_DIM)return 0;
    if(t.t==CSS_T_NUM||t.t==CSS_T_DIM)return 0;
    n->value=css_dup(s->a,t.s,t.n);n->value_length=n->value?strlen(n->value):0;
    if(css_take(&in,"i"))n->flags=1;else css_take(&in,"s");
    static const char *const folded[]={"type","lang","dir","method","rel","align","valign","charset","checked","disabled","media","target","shape","scope"};
    for(size_t i=0;i<sizeof(folded)/sizeof(*folded);i++)if(!strcmp(n->name?n->name:"",folded[i]))n->flags=1;
    return css_end(in);
}
static int pseudo_element(const css_tok_t *t){
    int k=css_keyword(&(css_tok_t){.t=CSS_T_IDENT,.s=t->s,.n=t->n},"before|after|marker|placeholder|-webkit-input-placeholder|-moz-placeholder|-ms-input-placeholder|selection|-moz-selection|backdrop|first-letter|first-line");
    static const uint8_t ids[]={CSS_PE_BEFORE,CSS_PE_AFTER,CSS_PE_MARKER,CSS_PE_PLACEHOLDER,CSS_PE_PLACEHOLDER,CSS_PE_PLACEHOLDER,CSS_PE_PLACEHOLDER,CSS_PE_SELECTION,CSS_PE_SELECTION,CSS_PE_BACKDROP,CSS_PE_FIRST_LETTER,CSS_PE_FIRST_LINE};
    if(k>=0)return ids[k];
    if((t->n>8&&!strncasecmp(t->s,"-webkit-",8))||css_keyword(&(css_tok_t){.t=CSS_T_IDENT,.s=t->s,.n=t->n},"file-selector-button|details-content|cue|view-transition|view-transition-old|view-transition-new|view-transition-group|target-text|highlight|spelling-error|grammar-error|-moz-focus-inner|-moz-focus-outer|-moz-range-thumb|-moz-range-track|-moz-range-progress|-moz-progress-bar|-moz-list-bullet|-moz-color-swatch|scroll-marker|scroll-button|picker|checkmark|picker-icon|column")>=0)return CSS_PE_OTHER;
    return 0;
}
static int compound(sel_t *s,css_cur_t *c,css_complex_t *x,css_simple_t **out){
    css_simple_t *head=NULL,**tail=&head;int any=0;
    for(;;){
        css_cur_t k=*c;css_tok_t t=css_next(&k);css_simple_t *n=NULL;
        if(t.t==CSS_T_IDENT&&!any){
            if(k.p<k.end&&*k.p=='|'&&(k.p+1==k.end||k.p[1]!='|')){css_next(&k);t=css_next(&k);}
            if(t.t==CSS_T_IDENT){n=simple(s,CSS_S_TAG);if(!n)return 0;name(s,n,&t);lower(n->name);n->hash=web_hash(n->name,n->length);x->specificity+=1;}
            else if(t.t==CSS_T_DELIM&&t.c=='*')n=simple(s,CSS_S_ANY);
            else return 0;
        }else if(t.t==CSS_T_DELIM&&t.c=='*'&&!any){
            n=simple(s,CSS_S_ANY);
            if(k.p<k.end&&*k.p=='|'){css_next(&k);css_tok_t e=css_next(&k);if(e.t==CSS_T_IDENT){n->type=CSS_S_TAG;name(s,n,&e);lower(n->name);n->hash=web_hash(n->name,n->length);x->specificity+=1;}else if(e.t!=CSS_T_DELIM||e.c!='*')return 0;}
        }else if(t.t==CSS_T_DELIM&&t.c=='&'){
            s->uses_parent=1;
            if(s->parent){n=simple(s,CSS_S_IS);if(n){n->list=(css_selector_t *)(uintptr_t)s->parent;x->specificity+=widest(s->parent);x->stateful|=(uint8_t)stateful(s->parent);}}
            else{n=simple(s,CSS_S_PSEUDO);if(n)n->pseudo=PC_SCOPE;}
        }else if(t.t==CSS_T_HASH){n=simple(s,CSS_S_ID);if(!n)return 0;name(s,n,&t);n->hash=web_hash_lower(n->name,n->length);x->specificity+=0x10000;}
        else if(t.t==CSS_T_DELIM&&t.c=='.'){
            t=css_next(&k);if(t.t!=CSS_T_IDENT)return 0;
            n=simple(s,CSS_S_CLASS);if(!n)return 0;name(s,n,&t);n->hash=web_hash_lower(n->name,n->length);x->specificity+=0x100;
        }else if(t.t==CSS_T_DELIM&&t.c=='['){
            n=simple(s,CSS_S_ATTR);if(!n||!attribute(s,css_block(&k,']'),n))return 0;
            x->specificity+=0x100;
        }else if(t.t==CSS_T_DELIM&&t.c==':'){
            int twice=0;t=css_next(&k);if(t.t==CSS_T_DELIM&&t.c==':'){twice=1;t=css_next(&k);}
            if(t.t!=CSS_T_IDENT&&t.t!=CSS_T_FUNC)return 0;
            css_cur_t in={0};if(t.t==CSS_T_FUNC)in=css_block(&k,')');
            int old=css_keyword(&(css_tok_t){.t=CSS_T_IDENT,.s=t.s,.n=t.n},"before|after|first-letter|first-line|-moz-placeholder|-ms-input-placeholder|-moz-selection")>=0;
            if(twice&&t.t==CSS_T_FUNC&&(css_is(&t,"slotted")||css_is(&t,"part"))){
                if(x->tree||x->pseudo)return 0;
                int part=css_is(&t,"part");css_simple_t *all=NULL,**end=&all;
                if(part)for(;;){css_tok_t w=css_next_solid(&in);if(w.t!=CSS_T_IDENT)break;*end=simple(s,CSS_S_PART);if(!*end)return 0;name(s,*end,&w);end=&(*end)->next;}
                else{*end=simple(s,CSS_S_IS);if(!*end||!((*end)->list=list(s,&in,0,0)))return 0;x->specificity+=widest((*end)->list);x->stateful|=(uint8_t)stateful((*end)->list);end=&(*end)->next;}
                if(!all)return 0;
                if(!head&&!(head=simple(s,CSS_S_ANY)))return 0;
                x->tree=part?CSS_TREE_PART:CSS_TREE_SLOTTED;x->behind=all;x->specificity+=1;tail=end;any=1;*c=k;continue;
            }
            if(twice||old){
                int pe=pseudo_element(&t);if(!pe)return 0;
                if(x->pseudo)pe=CSS_PE_OTHER; /* ::before::marker */
                x->pseudo=(uint8_t)pe;x->specificity+=1;any=1;*c=k;continue;
            }
            n=simple(s,CSS_S_PSEUDO);if(!n)return 0;
            if(css_is(&t,"host")||css_is(&t,"host-context")){
                n->type=css_is(&t,"host")?CSS_S_HOST:CSS_S_HOST_CONTEXT;x->specificity+=0x100;
                if(t.t==CSS_T_FUNC){n->list=list(s,&in,0,0);if(!n->list)return 0;x->specificity+=widest(n->list);x->stateful|=(uint8_t)stateful(n->list);}
            }else if(t.t==CSS_T_IDENT){
                int found=0;
                for(size_t i=0;i<sizeof(pseudo_classes)/sizeof(*pseudo_classes);i++)if(css_is(&t,pseudo_classes[i].name)){n->pseudo=pseudo_classes[i].id;found=1;break;}
                if(!found){if(css_keyword(&t,never)<0)return 0;n->type=CSS_S_NEVER;}
                else if(n->pseudo<=PC_FOCUS_WITHIN)x->stateful=1;
                x->specificity+=0x100;
            }else if(css_is(&t,"not")||css_is(&t,"is")||css_is(&t,"where")||css_is(&t,"matches")||css_is(&t,"-webkit-any")||css_is(&t,"-moz-any")||css_is(&t,"has")){
                int not=css_is(&t,"not"),has=css_is(&t,"has"),where=css_is(&t,"where");
                n->type=not?CSS_S_NOT:has?CSS_S_HAS:where?CSS_S_WHERE:CSS_S_IS;
                n->list=list(s,&in,has,!not&&!has);if(!n->list)return 0;
                if(!where)x->specificity+=widest(n->list);
                x->stateful|=(uint8_t)stateful(n->list);
            }else if(css_is(&t,"nth-child")||css_is(&t,"nth-last-child")||css_is(&t,"nth-of-type")||css_is(&t,"nth-last-of-type")){
                n->type=css_is(&t,"nth-child")?CSS_S_NTH:css_is(&t,"nth-last-child")?CSS_S_NTH_LAST:css_is(&t,"nth-of-type")?CSS_S_NTH_TYPE:CSS_S_NTH_LAST_TYPE;
                if(!nth(&in,&n->a,&n->b))return 0;
                x->specificity+=0x100;
                if(!css_end(in)){if(!css_take(&in,"of")||n->type>CSS_S_NTH_LAST)return 0;n->list=list(s,&in,0,0);if(!n->list)return 0;x->specificity+=widest(n->list);}
            }else if(css_is(&t,"lang")){n->type=CSS_S_LANG;css_tok_t l=css_next_solid(&in);if(l.t!=CSS_T_IDENT&&l.t!=CSS_T_STRING)return 0;name(s,n,&l);x->specificity+=0x100;}
            else if(css_is(&t,"dir")){n->pseudo=css_take(&in,"rtl")?PC_RTL:PC_LTR;x->specificity+=0x100;}
            else if(css_keyword(&(css_tok_t){.t=CSS_T_IDENT,.s=t.s,.n=t.n},"state|current|active-view-transition-type")>=0){n->type=CSS_S_NEVER;x->specificity+=0x100;}
            else return 0;
        }else break;
        if(!n)return 0;
        /* Nothing but :hover and the like goes behind a pseudo-element. */
        if(x->pseudo&&(n->type!=CSS_S_PSEUDO||n->pseudo>PC_FOCUS_WITHIN)){if(x->pseudo!=CSS_PE_OTHER&&n->type!=CSS_S_NEVER&&n->type!=CSS_S_NOT&&n->type!=CSS_S_IS&&n->type!=CSS_S_WHERE)return 0;n->type=CSS_S_NEVER;}
        *tail=n;tail=&n->next;any=1;*c=k;
    }
    if(!any)return 0;
    if(!head){head=simple(s,CSS_S_ANY);if(!head)return 0;}
    *out=head;return 1;
}
static css_complex_t *complex(sel_t *s,css_cur_t *c,int relative){
    css_complex_t *x=WEB_NEW(s->a,css_complex_t);css_simple_t *left=NULL;char comb=0;if(!x)return NULL;
    css_skip_ws(c);
    {css_tok_t t=css_peek(*c);if(relative&&t.t==CSS_T_DELIM&&(t.c=='>'||t.c=='+'||t.c=='~')){css_next_solid(c);comb=t.c;}}
    int implicit=relative&&(relative==1||s->parent),before=s->uses_parent;
    for(int first=1;;first=0){
        css_simple_t *n;css_skip_ws(c);if(!compound(s,c,x,&n))return NULL;
        if(!first){n->left=left;n->combinator=comb;}
        else if(comb||relative==1){ /* `> a` starts at the anchor */
            css_simple_t *at;
            if(relative==1){at=simple(s,CSS_S_PSEUDO);if(at)at->pseudo=PC_ANCHOR;}
            else{at=simple(s,CSS_S_IS);if(at)at->list=(css_selector_t *)(uintptr_t)s->parent;x->specificity+=widest(s->parent);x->stateful|=(uint8_t)stateful(s->parent);s->uses_parent=1;}
            if(!at)return NULL;
            n->left=at;n->combinator=comb?comb:' ';
        }
        left=x->last=n;
        int space=css_next(&(css_cur_t){c->p,c->end}).t==CSS_T_WS;css_skip_ws(c);
        css_tok_t t=css_peek(*c);
        if(t.t==CSS_T_END||(t.t==CSS_T_DELIM&&t.c==','))break;
        if(t.t==CSS_T_DELIM&&(t.c=='>'||t.c=='+'||t.c=='~')){css_next_solid(c);comb=t.c;}
        else if(t.t==CSS_T_DELIM&&t.c=='|')return NULL;
        else if(space)comb=' ';
        else return NULL;
        if(x->pseudo)return NULL;
    }
    if(implicit&&relative==2&&s->uses_parent==before){ /* a nested rule without & is below its parent */
        css_simple_t *l=x->last;while(l->left)l=l->left;
        css_simple_t *at=simple(s,CSS_S_IS);if(!at)return NULL;
        at->list=(css_selector_t *)(uintptr_t)s->parent;l->left=at;l->combinator=' ';x->specificity+=widest(s->parent);x->stateful|=(uint8_t)stateful(s->parent);
    }
    return x;
}
static css_selector_t *list(sel_t *s,css_cur_t *c,int relative,int forgiving){
    css_selector_t *l=WEB_NEW(s->a,css_selector_t);css_complex_t **tail;if(!l||s->depth>16)return NULL;
    tail=&l->first;s->depth++;
    for(;;){
        css_cur_t start=*c;css_complex_t *x=complex(s,c,relative);
        if(x){*tail=x;tail=&x->next;}
        else if(!forgiving||s->a->failed){s->depth--;return NULL;}
        else{ /* only this one is dropped */
            *c=start;
            for(;;){css_cur_t k=*c;css_tok_t t=css_next(&k);if(t.t==CSS_T_END||(t.t==CSS_T_DELIM&&t.c==','))break;if(t.t==CSS_T_FUNC)css_block(&k,')');else if(t.t==CSS_T_DELIM&&(t.c=='('||t.c=='['))css_block(&k,t.c=='('?')':']');*c=k;}
        }
        if(!css_delim(c,','))break;
    }
    s->depth--;return css_end(*c)?l:NULL;
}
css_selector_t *css_parse_selector(web_arena_t *a,const char *text,size_t n,const css_selector_t *parent,int relative){
    sel_t s={.a=a,.parent=parent};css_cur_t c={text,text+n};
    return list(&s,&c,relative?1:parent?2:0,0);
}
/* ---- matching ---- */
static int element(const lxb_dom_node_t *n){return n&&n->type==LXB_DOM_NODE_TYPE_ELEMENT;}
static const lxb_dom_node_t *before(const lxb_dom_node_t *n){do n=n->prev;while(n&&!element(n));return n;}
static const lxb_dom_node_t *after(const lxb_dom_node_t *n){do n=n->next;while(n&&!element(n));return n;}
const char *css_attr(const lxb_dom_node_t *n,const char *name_,size_t *len){
    const lxb_dom_attr_t *a=((const lxb_dom_element_t *)n)->first_attr;if(!a)return NULL;
    size_t k=0,m=0;int other=0;for(;name_[m];m++)other|=name_[m]>='A'&&name_[m]<='Z'; /* Lexbor asks a table of all names, which takes longer than these few */
    for(;a;a=a->next){const char *t=(const char *)lxb_dom_attr_local_name((lxb_dom_attr_t *)(uintptr_t)a,&k);if(k==m&&t&&!memcmp(t,name_,m))break;other|=a->qualified_name!=0;}
    if(!a&&(!other||!(a=lxb_dom_element_attr_by_name((lxb_dom_element_t *)(uintptr_t)n,(const lxb_char_t *)name_,m))))return NULL;
    const char *v=(const char *)lxb_dom_attr_value((lxb_dom_attr_t *)(uintptr_t)a,&k);if(len)*len=v?k:0;return v?v:"";
}
static int has(const lxb_dom_node_t *n,const char *name_){return css_attr(n,name_,NULL)!=NULL;}
static int space(char c){return c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\f';}
static int word_in(const char *v,size_t n,const char *w,size_t k,int fold){
    if(!k)return 0;
    for(size_t i=0;i<n;){
        while(i<n&&space(v[i]))i++;
        size_t at=i;while(i<n&&!space(v[i]))i++;
        if(i-at==k&&!(fold?strncasecmp(v+at,w,k):memcmp(v+at,w,k)))return 1;
    }
    return 0;
}
static int attr_match(const css_simple_t *s,const lxb_dom_node_t *n){
    size_t k=0;const char *v=css_attr(n,s->name,&k);if(!v)return 0;
    if(!s->op)return 1;
    const char *w=s->value;size_t m=s->value_length;int fold=s->flags&1;
#define SAME(a,b,len) (!(fold?strncasecmp(a,b,len):memcmp(a,b,len)))
    switch(s->op){
    case '=':return k==m&&SAME(v,w,m);
    case '~':return word_in(v,k,w,m,fold);
    case '|':return k>=m&&SAME(v,w,m)&&(k==m||v[m]=='-');
    case '^':return m&&k>=m&&SAME(v,w,m);
    case '$':return m&&k>=m&&SAME(v+k-m,w,m);
    case '*':if(!m)return 0;for(size_t i=0;i+m<=k;i++)if(SAME(v+i,w,m))return 1;return 0;
    }
#undef SAME
    return 0;
}
static int same_type(const lxb_dom_node_t *a,const lxb_dom_node_t *b){return a->local_name==b->local_name;}
static int nth_match(const css_simple_t *s,const lxb_dom_node_t *n,css_state_t *st){
    int type=s->type==CSS_S_NTH_TYPE||s->type==CSS_S_NTH_LAST_TYPE,last=s->type==CSS_S_NTH_LAST||s->type==CSS_S_NTH_LAST_TYPE,i=1;
    if(s->list&&!css_match_list(s->list,n,st))return 0;
    for(const lxb_dom_node_t *k=last?after(n):before(n);k;k=last?after(k):before(k))
        if((!type||same_type(k,n))&&(!s->list||css_match_list(s->list,k,st)))i++;
    int d=i-s->b;return s->a==0?d==0:d%s->a==0&&d/s->a>=0;
}
static int within(const lxb_dom_node_t *inner,const lxb_dom_node_t *n,const css_state_t *st){for(;inner;inner=st->above?st->above(inner):inner->parent)if(inner==n)return 1;return 0;}
static int control_tag(const lxb_dom_node_t *n){switch(n->local_name){case LXB_TAG_INPUT:case LXB_TAG_BUTTON:case LXB_TAG_SELECT:case LXB_TAG_TEXTAREA:case LXB_TAG_OPTION:case LXB_TAG_OPTGROUP:case LXB_TAG_FIELDSET:return 1;default:return 0;}}
static int disabled(const lxb_dom_node_t *n){
    if(!control_tag(n))return 0;
    if(has(n,"disabled"))return 1;
    for(const lxb_dom_node_t *p=n->parent,*in=n;p;in=p,p=p->parent){
        if(n->local_name==LXB_TAG_OPTION){if(element(p)&&p->local_name==LXB_TAG_OPTGROUP&&has(p,"disabled"))return 1;if(p->local_name==LXB_TAG_SELECT)return 0;continue;}
        if(element(p)&&p->local_name==LXB_TAG_FIELDSET&&has(p,"disabled")&&in->local_name!=LXB_TAG_LEGEND)return 1;
    }
    return 0;
}
static int type_is(const lxb_dom_node_t *n,const char *words){
    size_t k=0;const char *v=css_attr(n,"type",&k);if(!v)return 0;
    return css_keyword(&(css_tok_t){.t=CSS_T_IDENT,.s=v,.n=k},words)>=0;
}
static int writable(const lxb_dom_node_t *n){
    if(n->local_name==LXB_TAG_TEXTAREA)return !has(n,"readonly")&&!disabled(n);
    if(n->local_name==LXB_TAG_INPUT)return !type_is(n,"button|submit|reset|checkbox|radio|hidden|image|file|color|range")&&!has(n,"readonly")&&!disabled(n);
    size_t k;const char *v=css_attr(n,"contenteditable",&k);return v&&strcmp(v,"false");
}
static int control(css_state_t *st,const lxb_dom_node_t *n,int what){return st->control?st->control(st->control_ctx,n,what):-1;}
static int pseudo_match(const css_simple_t *s,const lxb_dom_node_t *n,css_state_t *st){
    switch(s->pseudo){
    case PC_HOVER:return within(st->hover,n,st);
    case PC_ACTIVE:return within(st->active,n,st);
    case PC_FOCUS:return st->focus==n;
    case PC_FOCUS_VISIBLE:return st->focus==n&&(st->focus_visible||n->local_name==LXB_TAG_TEXTAREA||(n->local_name==LXB_TAG_INPUT&&writable(n)));
    case PC_FOCUS_WITHIN:return within(st->focus,n,st);
    case PC_TARGET:return st->target==n;
    case PC_TARGET_WITHIN:return within(st->target,n,st);
    case PC_LINK:return (n->local_name==LXB_TAG_A||n->local_name==LXB_TAG_AREA)&&has(n,"href");
    case PC_FIRST:return !before(n);
    case PC_LAST:return !after(n);
    case PC_ONLY:return !before(n)&&!after(n);
    case PC_FIRST_TYPE:case PC_LAST_TYPE:case PC_ONLY_TYPE:
        if(s->pseudo!=PC_LAST_TYPE)for(const lxb_dom_node_t *k=before(n);k;k=before(k))if(same_type(k,n))return 0;
        if(s->pseudo!=PC_FIRST_TYPE)for(const lxb_dom_node_t *k=after(n);k;k=after(k))if(same_type(k,n))return 0;
        return 1;
    case PC_EMPTY:
        for(const lxb_dom_node_t *k=n->first_child;k;k=k->next){if(element(k))return 0;if(k->type==LXB_DOM_NODE_TYPE_TEXT&&lxb_dom_interface_text((lxb_dom_node_t *)(uintptr_t)k)->char_data.data.length)return 0;}
        return 1;
    case PC_ROOT:return n->parent&&n->parent->type==LXB_DOM_NODE_TYPE_DOCUMENT;
    case PC_SCOPE:return st->scope?st->scope==n:n->parent&&n->parent->type==LXB_DOM_NODE_TYPE_DOCUMENT;
    case PC_ANCHOR:return st->anchor==n;
    case PC_CHECKED:{
        if(n->local_name==LXB_TAG_OPTION){int live=control(st,n,CSS_CONTROL_CHECKED);return live>=0?live:has(n,"selected");}
        if(n->local_name!=LXB_TAG_INPUT||!type_is(n,"checkbox|radio"))return 0;
        int live=control(st,n,CSS_CONTROL_CHECKED);return live>=0?live:has(n,"checked");
    }
    case PC_DISABLED:return disabled(n);
    case PC_ENABLED:return control_tag(n)&&!disabled(n);
    case PC_REQUIRED:case PC_OPTIONAL:return (n->local_name==LXB_TAG_INPUT||n->local_name==LXB_TAG_SELECT||n->local_name==LXB_TAG_TEXTAREA)&&has(n,"required")==(s->pseudo==PC_REQUIRED);
    case PC_READ_ONLY:return !writable(n);
    case PC_READ_WRITE:return writable(n);
    case PC_PLACEHOLDER:{
        size_t k=0;if(n->local_name!=LXB_TAG_INPUT&&n->local_name!=LXB_TAG_TEXTAREA)return 0;
        const char *p=css_attr(n,"placeholder",&k);if(!p)return 0;
        int live=control(st,n,CSS_CONTROL_EMPTY);if(live>=0)return live;
        p=css_attr(n,"value",&k);return !p||!k;
    }
    case PC_VALID:case PC_INVALID:{
        if(n->local_name!=LXB_TAG_INPUT&&n->local_name!=LXB_TAG_SELECT&&n->local_name!=LXB_TAG_TEXTAREA)return 0;
        int live=control(st,n,CSS_CONTROL_VALID);
        if(live<0){size_t k=0;const char *v=css_attr(n,"value",&k);live=!has(n,"required")||(v&&k);}
        return live==(s->pseudo==PC_VALID);
    }
    case PC_INDETERMINATE:return control(st,n,CSS_CONTROL_INDETERMINATE)==1||(n->local_name==LXB_TAG_PROGRESS&&!has(n,"value"));
    case PC_OPEN:return (n->local_name==LXB_TAG_DETAILS||n->local_name==LXB_TAG_DIALOG)&&has(n,"open");
    case PC_POPOVER:return control(st,n,CSS_CONTROL_POPOVER)==1;
    case PC_MODAL:return control(st,n,CSS_CONTROL_MODAL)==1;
    case PC_FULLSCREEN:return control(st,n,CSS_CONTROL_FULLSCREEN)==1;
    case PC_DEFINED:{size_t k;const char *q=(const char *)lxb_dom_element_local_name((lxb_dom_element_t *)(uintptr_t)n,&k);return !memchr(q,'-',k)||control(st,n,-1)==1;}
    case PC_LTR:case PC_RTL:
        for(const lxb_dom_node_t *k=n;k;k=k->parent)if(element(k)){int r=css_node_rtl(k);if(r>=0)return r==(s->pseudo==PC_RTL);}
        return s->pseudo==PC_LTR;
    }
    return 0;
}
static int lang_match(const css_simple_t *s,const lxb_dom_node_t *n){
    for(;n;n=n->parent)if(element(n)){size_t k;const char *v=css_attr(n,"lang",&k);if(v)return k>=s->length&&!strncasecmp(v,s->name,s->length)&&(k==s->length||v[s->length]=='-');}
    return 0;
}
static int has_match(const css_simple_t *s,const lxb_dom_node_t *n,css_state_t *st){
    css_state_t in=*st;in.anchor=n;
    for(const css_complex_t *c=s->list->first;c;c=c->next){
        /* Where the last compound can be: below the anchor, or behind it. */
        int sibling=0,deep=0;
        for(const css_simple_t *x=c->last;x&&x->combinator;x=x->left){if(x->combinator=='+'||x->combinator=='~')sibling=!(x->left&&x->left->combinator)||sibling;else deep=1;}
        const lxb_dom_node_t *top=sibling?after(n):n;
        for(;top;top=sibling?after(top):NULL){
            const lxb_dom_node_t *k=top;
            if(!sibling){k=n->first_child;if(!k)break;}
            for(;;){
                if(element(k)){if(!st->budget)return 0;st->budget--;in.budget=st->budget;int ok=css_match(c,k,&in);st->budget=in.budget;if(ok)return 1;}
                if(deep&&k->first_child){k=k->first_child;continue;}
                const lxb_dom_node_t *stop=sibling?top:n;
                while(k!=stop&&!k->next)k=k->parent;
                if(k==stop)break;
                k=k->next;
            }
        }
    }
    return 0;
}
static int quirky(const lxb_dom_node_t *n){return n->owner_document->compat_mode==LXB_DOM_DOCUMENT_CMODE_QUIRKS;} /* such pages don't care about the case of names */
static int simple_match(const css_simple_t *s,const lxb_dom_node_t *n,css_state_t *st){
    size_t k=0;const char *v;
    switch(s->type){
    case CSS_S_ANY:return 1;
    case CSS_S_TAG:v=(const char *)lxb_dom_element_local_name((lxb_dom_element_t *)(uintptr_t)n,&k);return k==s->length&&!strncasecmp(v,s->name,k);
    case CSS_S_ID:{const lxb_dom_attr_t *a=((const lxb_dom_element_t *)n)->attr_id;if(!a)return 0;v=(const char *)lxb_dom_attr_value((lxb_dom_attr_t *)(uintptr_t)a,&k);return v&&k==s->length&&(!memcmp(v,s->name,k)||(quirky(n)&&!strncasecmp(v,s->name,k)));}
    case CSS_S_CLASS:{const lxb_dom_attr_t *a=((const lxb_dom_element_t *)n)->attr_class;if(!a)return 0;v=(const char *)lxb_dom_attr_value((lxb_dom_attr_t *)(uintptr_t)a,&k);return v&&word_in(v,k,s->name,s->length,quirky(n));}
    case CSS_S_ATTR:return attr_match(s,n);
    case CSS_S_PSEUDO:return pseudo_match(s,n,st);
    case CSS_S_NTH:case CSS_S_NTH_LAST:case CSS_S_NTH_TYPE:case CSS_S_NTH_LAST_TYPE:return nth_match(s,n,st);
    case CSS_S_NOT:return !css_match_list(s->list,n,st);
    case CSS_S_IS:case CSS_S_WHERE:return css_match_list(s->list,n,st);
    case CSS_S_HAS:return has_match(s,n,st);
    case CSS_S_LANG:return lang_match(s,n);
    case CSS_S_HOST:case CSS_S_HOST_CONTEXT:{
        if(!st->host||n!=st->host)return 0;
        if(!s->list)return s->type==CSS_S_HOST;
        const lxb_dom_node_t *host=st->host;int ok=0;st->host=NULL; /* seen from outside */
        for(const lxb_dom_node_t *q=n;q&&!ok;q=s->type==CSS_S_HOST?NULL:st->above?st->above(q):q->parent)ok=element(q)&&css_match_list(s->list,q,st);
        st->host=host;return ok;
    }
    case CSS_S_PART:v=css_attr(n,"part",&k);return v&&word_in(v,k,s->name,s->length,0);
    default:return 0;
    }
}
static int names_host(const css_simple_t *c){
    for(;c;c=c->next){
        if(c->type==CSS_S_HOST||c->type==CSS_S_HOST_CONTEXT)return 1;
        if((c->type==CSS_S_IS||c->type==CSS_S_WHERE)&&c->list)for(const css_complex_t *x=c->list->first;x;x=x->next)if(names_host(x->last))return 1;
    }
    return 0;
}
int css_about_host(const css_complex_t *c){return names_host(c->last);}
static const lxb_dom_node_t *parent_of(const lxb_dom_node_t *n,const css_state_t *st){ /* the host is the parent of what stands at the top of its tree, for its own rules */
    const lxb_dom_node_t *p=n->parent;if(element(p))return p;
    return p&&st->host&&n!=st->host&&p->type==LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT?st->host:NULL;
}
static int compounds(const css_simple_t *c,const lxb_dom_node_t *n,css_state_t *st){
    if(st->host&&n==st->host&&!names_host(c))return 0;
    for(const css_simple_t *s=c;s;s=s->next)if(!simple_match(s,n,st))return 0;
    const css_simple_t *left=c->left;if(!left)return 1;
    switch(c->combinator){
    case '>':n=parent_of(n,st);return n&&compounds(left,n,st);
    case '+':n=before(n);return n&&compounds(left,n,st);
    case '~':while((n=before(n)))if(compounds(left,n,st))return 1;return 0;
    default:while((n=parent_of(n,st)))if(compounds(left,n,st))return 1;return 0;
    }
}
int css_match(const css_complex_t *c,const lxb_dom_node_t *n,css_state_t *st){return element(n)&&!c->tree&&compounds(c->last,n,st);}
int css_match_tree(const css_complex_t *c,const lxb_dom_node_t *n,const lxb_dom_node_t *from,css_state_t *st){
    const lxb_dom_node_t *host=st->host;st->host=NULL;int ok=1;
    for(const css_simple_t *s=c->behind;s&&ok;s=s->next)ok=simple_match(s,n,st);
    st->host=host;return ok&&compounds(c->last,from,st);
}
int css_match_list(const css_selector_t *l,const lxb_dom_node_t *n,css_state_t *st){
    for(const css_complex_t *c=l->first;c;c=c->next)if(!c->pseudo&&css_match(c,n,st))return 1;
    return 0;
}
int css_compound_has(const css_simple_t *s,const lxb_dom_node_t *n,css_state_t *st){for(;s;s=s->next)if(s->type==CSS_S_HAS&&!simple_match(s,n,st))return 0;return 1;}
int css_compound_may(const css_simple_t *s,const lxb_dom_node_t *n,int but){
    for(;s;s=s->next)if((s->type==CSS_S_TAG||s->type==CSS_S_ID||s->type==CSS_S_CLASS||s->type==CSS_S_ATTR)&&s->type!=but&&!simple_match(s,n,NULL))return 0;
    return 1;
}
