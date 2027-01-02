/* CSS tokens, var() substitution, calc() and lengths. Interface: css.h. */
#include "css.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int space(char c){return c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\f';}
static int digit(char c){return c>='0'&&c<='9';}
static int name_start(char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'||(unsigned char)c>=128;}
static int name_char(char c){return name_start(c)||digit(c)||c=='-';}
static int hex(char c){return digit(c)?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;}
static char lower(char c){return c>='A'&&c<='Z'?c+32:c;}

static int escape_at(const char *p,const char *end){return p+1<end&&p[0]=='\\'&&p[1]!='\n';}
static int ident_at(const char *p,const char *end){
    if(p>=end)return 0;
    if(*p=='-'){p++;return p<end&&(name_start(*p)||*p=='-'||escape_at(p,end));}
    return name_start(*p)||escape_at(p,end);
}
static const char *skip_escape(const char *p,const char *end){
    p++;
    if(p<end&&hex(*p)>=0){for(unsigned i=0;i<6&&p<end&&hex(*p)>=0;i++)p++;if(p<end&&space(*p))p++;}
    else if(p<end)p++;
    return p;
}
static const char *name_end(const char *p,const char *end){
    while(p<end){
        if(name_char(*p))p++;
        else if(escape_at(p,end))p=skip_escape(p,end);
        else break;
    }
    return p;
}
static int number_at(const char *p,const char *end){
    if(p<end&&(*p=='+'||*p=='-'))p++;
    return p<end&&(digit(*p)||(*p=='.'&&p+1<end&&digit(p[1])));
}
/* strtod() needs a terminated string and obeys the locale. */
static double number(const char **at,const char *end,int *integer){
    const char *p=*at;int neg=0;double v=0;*integer=1;
    if(*p=='+'||*p=='-')neg=*p++=='-';
    while(p<end&&digit(*p))v=v*10+(*p++-'0');
    if(p+1<end&&*p=='.'&&digit(p[1])){
        double place=0.1;p++;*integer=0;
        while(p<end&&digit(*p)){v+=(*p++-'0')*place;place*=0.1;}
    }
    if(p<end&&(*p=='e'||*p=='E')){
        const char *q=p+1;int eneg=0,e=0;
        if(q<end&&(*q=='+'||*q=='-'))eneg=*q++=='-';
        if(q<end&&digit(*q)){while(q<end&&digit(*q)){if(e<1000)e=e*10+*q-'0';q++;}v*=pow(10,eneg?-e:e);p=q;*integer=0;}
    }
    *at=p;return neg?-v:v;
}
css_tok_t css_next(css_cur_t *c){
    css_tok_t t={0};const char *p=c->p,*end=c->end;
    while(p+1<end&&p[0]=='/'&&p[1]=='*'){
        p+=2;while(p+1<end&&!(p[0]=='*'&&p[1]=='/'))p++;
        p=p+1<end?p+2:end;
    }
    t.s=p;
    if(p>=end){c->p=end;return t;}
    if(space(*p)){while(p<end&&space(*p))p++;t.t=CSS_T_WS;t.c=' ';}
    else if(*p=='"'||*p=='\''){
        char q=*p++;t.s=p;t.t=CSS_T_STRING;
        while(p<end&&*p!=q){if(*p=='\n'){t.t=CSS_T_BAD;break;}if(*p=='\\'&&p+1<end)p++;p++;}
        if(p>end)p=end;
        t.n=(size_t)(p-t.s);
        if(p<end&&*p==q)p++;
        c->p=p;return t;
    }else if(number_at(p,end)){
        int integer;t.sign=*p=='+'||*p=='-';t.v=number(&p,end,&integer);t.integer=(uint8_t)integer;t.t=CSS_T_NUM;
        if(p<end&&*p=='%'){p++;t.t=CSS_T_PCT;}
        else if(ident_at(p,end)){t.t=CSS_T_DIM;t.unit=p;p=name_end(p,end);t.unit_n=(size_t)(p-t.unit);}
    }else if(ident_at(p,end)){
        p=name_end(p,end);t.t=CSS_T_IDENT;t.n=(size_t)(p-t.s);
        if(p<end&&*p=='('){
            p++;t.t=CSS_T_FUNC;
            if(t.n==3&&css_word(t.s,3,"url")){
                const char *q=p;while(q<end&&space(*q))q++;
                if(q<end&&*q!='"'&&*q!='\''){
                    t.t=CSS_T_URL;t.s=q;
                    while(q<end&&*q!=')'){if(*q=='\\'&&q+1<end)q++;q++;}
                    if(q>end)q=end;
                    const char *z=q;while(z>t.s&&space(z[-1]))z--;
                    t.n=(size_t)(z-t.s);c->p=q<end?q+1:end;return t;
                }
            }
        }
        c->p=p;return t;
    }else if(*p=='#'&&p+1<end&&(name_char(p[1])||escape_at(p+1,end))){
        t.s=++p;p=name_end(p,end);t.t=CSS_T_HASH;
    }else if(*p=='@'&&ident_at(p+1,end)){t.s=++p;p=name_end(p,end);t.t=CSS_T_AT;}
    else if(end-p>=4&&!memcmp(p,"<!--",4)){p+=4;t.t=CSS_T_WS;t.c=' ';}
    else if(end-p>=3&&!memcmp(p,"-->",3)){p+=3;t.t=CSS_T_WS;t.c=' ';}
    else{t.t=CSS_T_DELIM;t.c=*p++;}
    t.n=(size_t)(p-t.s);c->p=p;return t;
}
css_tok_t css_next_solid(css_cur_t *c){css_tok_t t;do t=css_next(c);while(t.t==CSS_T_WS);return t;}
css_tok_t css_peek(css_cur_t c){return css_next_solid(&c);}
void css_skip_ws(css_cur_t *c){
    for(;;){
        while(c->p<c->end&&space(*c->p))c->p++;
        if(c->end-c->p<2||c->p[0]!='/'||c->p[1]!='*')return;
        c->p+=2;while(c->end-c->p>1&&!(c->p[0]=='*'&&c->p[1]=='/'))c->p++;
        c->p=c->end-c->p>1?c->p+2:c->end;
    }
}
css_cur_t css_block(css_cur_t *c,char close){
    css_cur_t inner={c->p,c->end};char stack[64];unsigned depth=0;
    for(;;){
        css_tok_t t=css_next(c);
        if(t.t==CSS_T_END){inner.end=c->end;return inner;}
        char open=t.t==CSS_T_FUNC?'(':t.t==CSS_T_DELIM?t.c:0;
        if(!open)continue;
        if(!depth&&open==close&&t.t==CSS_T_DELIM){inner.end=c->p-1;return inner;}
        if(open=='('||open=='['||open=='{'){if(depth<sizeof(stack))stack[depth]=open=='('?')':open=='['?']':'}';depth++;}
        else if(depth&&depth<=sizeof(stack)&&open==stack[depth-1])depth--;
        else if(depth&&open=='}'){
            /* An unclosed ( does not swallow the rest of the sheet. */
            while(depth&&stack[(depth<=sizeof(stack)?depth:sizeof(stack))-1]!='}')depth--;
            if(depth)depth--;
            else if(close=='}'){inner.end=c->p-1;return inner;}
        }
    }
}
int css_word(const char *s,size_t n,const char *word){
    for(size_t i=0;i<n;i++)if(!word[i]||lower(s[i])!=word[i])return 0;
    return !word[n];
}
int css_is(const css_tok_t *t,const char *word){return (t->t==CSS_T_IDENT||t->t==CSS_T_FUNC||t->t==CSS_T_AT)&&css_word(t->s,t->n,word);}
static size_t utf8(unsigned cp,char out[4]){
    if(cp<0x80){out[0]=(char)cp;return 1;}
    if(cp<0x800){out[0]=(char)(0xc0|(cp>>6));out[1]=(char)(0x80|(cp&63));return 2;}
    if(cp<0x10000){out[0]=(char)(0xe0|(cp>>12));out[1]=(char)(0x80|((cp>>6)&63));out[2]=(char)(0x80|(cp&63));return 3;}
    out[0]=(char)(0xf0|(cp>>18));out[1]=(char)(0x80|((cp>>12)&63));out[2]=(char)(0x80|((cp>>6)&63));out[3]=(char)(0x80|(cp&63));return 4;
}
size_t css_unescape(const char *s,size_t n,char *out,size_t cap){
    const char *end=s+n;size_t at=0;
    if(!cap)return 0;
    while(s<end&&at+5<=cap){
        if(*s!='\\'){out[at++]=*s++;continue;}
        if(++s>=end)break;
        if(*s=='\n'){s++;continue;}
        if(hex(*s)<0){out[at++]=*s++;continue;}
        unsigned cp=0;for(unsigned i=0;i<6&&s<end&&hex(*s)>=0;i++)cp=cp*16+(unsigned)hex(*s++);
        if(s<end&&space(*s))s++;
        if(!cp||cp>0x10ffff||(cp>=0xd800&&cp<0xe000))cp=0xfffd;
        at+=utf8(cp,out+at);
    }
    while(s<end&&at+1<cap&&*s!='\\')out[at++]=*s++;
    out[at]=0;return at;
}
char *css_dup(web_arena_t *a,const char *s,size_t n){
    if(!memchr(s,'\\',n))return web_arena_strndup(a,s,n);
    char *p=web_arena_alloc(a,n*3/2+8);if(p)css_unescape(s,n,p,n*3/2+8);return p;
}

/* ---- var() ---- */
static const css_var_t *var_in(const css_vars_t *v,uint32_t h,const char *s,size_t n){
    if(v->table){
        for(uint32_t i=h&v->mask;v->table[i];i=(i+1)&v->mask)if(v->table[i]->hash==h&&v->table[i]->length==n&&!memcmp(v->table[i]->name,s,n))return v->table[i];
        return NULL;
    }
    for(const css_var_t *x=v->list;x;x=x->next)if(x->hash==h&&x->length==n&&!memcmp(x->name,s,n))return x;
    return NULL;
}
const css_var_t *css_var_find(const css_vars_t *v,const char *s,size_t n){
    if(!v)return NULL;
    uint32_t h=web_hash(s,n);const css_registered_t *r=v->registered;
    while(r&&!(r->hash==h&&r->length==n&&!memcmp(r->name,s,n)))r=r->next;
    for(const css_vars_t *k=v;k;k=k->parent){
        const css_var_t *x=var_in(k,h,s,n);
        if(x){if(x->value)return x;break;}
        if(r&&!r->inherits)break;
    }
    return r?r->initial:NULL;
}
typedef struct {char *s;size_t n,cap;int fail;} text_t;
static void put(text_t *b,const char *s,size_t n){
    if(b->fail)return;
    if(b->n+n>1u<<20||WEB_GROW(b->s,b->cap,b->n+n+1)){b->fail=1;return;}
    memcpy(b->s+b->n,s,n);b->n+=n;b->s[b->n]=0;
}
static int substitute(const css_vars_t *vars,text_t *b,css_cur_t c,const css_var_t **chain,unsigned depth){
    if(depth>=24)return 0;
    while(!b->fail){
        const char *start=c.p;css_tok_t t=css_next(&c);
        if(t.t==CSS_T_END)return 1;
        if(t.t==CSS_T_FUNC&&(css_is(&t,"var")||css_is(&t,"env"))){
            int env=css_is(&t,"env");
            css_cur_t in=css_block(&c,')');css_tok_t name=css_next_solid(&in);
            if(name.t!=CSS_T_IDENT)return 0;
            css_tok_t comma=css_next_solid(&in);
            while(env&&comma.t==CSS_T_NUM)comma=css_next_solid(&in);
            int fallback=comma.t==CSS_T_DELIM&&comma.c==',';
            if(comma.t!=CSS_T_END&&!fallback)return 0;
            const css_var_t *v=env?NULL:css_var_find(vars,name.s,name.n);
            for(unsigned i=0;v&&i<depth;i++)if(chain[i]==v)v=NULL;
            size_t before=b->n;
            if(v){
                chain[depth]=v;
                if(substitute(vars,b,(css_cur_t){v->value,v->value+strlen(v->value)},chain,depth+1)){put(b," ",1);continue;}
                b->n=before;
            }
            if(!fallback){if(env){put(b,"0px",3);continue;}return 0;}
            if(!substitute(vars,b,in,chain,depth+1))return 0;
            continue;
        }
        put(b,start,(size_t)(c.p-start));
    }
    return 0;
}
char *css_resolve_vars(const css_vars_t *vars,const char *s,size_t n,web_arena_t *a,size_t *len){
    const css_var_t *chain[24];text_t b={0};char *out=NULL;
    if(substitute(vars,&b,(css_cur_t){s,s+n},chain,0)&&!b.fail){out=web_arena_strndup(a,b.s?b.s:"",b.n);*len=b.n;}
    free(b.s);return out;
}

/* ---- lengths and calc() ---- */
enum { U_NUM, U_PX, U_EM, U_REM, U_VW, U_VH, U_VMIN, U_VMAX, U_CH, U_EX, U_LH, U_RLH, U_PT, U_PC, U_IN, U_CM, U_MM, U_Q, U_CQW, U_CQH, U_PCT };
static int length_unit(const char *s,size_t n){
    static const struct {const char *name;uint8_t unit;} units[]={{"px",U_PX},{"em",U_EM},{"rem",U_REM},{"vw",U_VW},{"vh",U_VH},{"vmin",U_VMIN},{"vmax",U_VMAX},{"ch",U_CH},{"ex",U_EX},{"lh",U_LH},{"rlh",U_RLH},{"pt",U_PT},{"pc",U_PC},{"in",U_IN},{"cm",U_CM},{"mm",U_MM},{"q",U_Q},
        {"dvw",U_VW},{"svw",U_VW},{"lvw",U_VW},{"dvh",U_VH},{"svh",U_VH},{"lvh",U_VH},{"vi",U_VW},{"vb",U_VH},{"cqw",U_CQW},{"cqi",U_CQW},{"cqh",U_CQH},{"cqb",U_CQH},{"cap",U_EX},{"ic",U_EM}};
    for(size_t i=0;i<sizeof(units)/sizeof(*units);i++)if(css_word(s,n,units[i].name))return units[i].unit;
    return -1;
}
static double to_px(double v,int unit,const css_env_t *e){
    double vw=e->vw/100.0,vh=e->vh/100.0;
    switch(unit){
    case U_EM:return v*e->em;
    case U_REM:return v*e->rem;
    case U_VW:return v*vw;
    case U_VH:return v*vh;
    case U_VMIN:return v*(vw<vh?vw:vh);
    case U_VMAX:return v*(vw>vh?vw:vh);
    case U_CH:case U_EX:return v*e->em*0.5;
    case U_LH:return v*(e->line_height>0?e->line_height:e->em*1.2);
    case U_RLH:return v*e->rem*1.2;
    case U_PT:return v*96/72;
    case U_PC:return v*16;
    case U_IN:return v*96;
    case U_CM:return v*96/2.54;
    case U_MM:return v*96/25.4;
    case U_Q:return v*96/101.6;
    case U_CQW:return v*(e->cqw>0?e->cqw:e->vw)/100;
    case U_CQH:return v*(e->cqh>0?e->cqh:e->vh)/100;
    default:return v;
    }
}
/* The tree of a calc(): n number, l px+pct (as two nodes), + - * / and functions. Evaluated in
 * place: a value is a number, or px and a percentage, or an unresolved tree. */
typedef struct {uint8_t t;double n,px,pct;const css_calc_t *tree;} sum_t; /* t: 0 number, 1 length, 2 tree */
typedef struct {css_cur_t c;const css_env_t *env;unsigned depth;int angle;web_arena_t *arena;} calc_t;
static const css_calc_t *node(calc_t *c,char op,const css_calc_t *a,const css_calc_t *b,double v){
    css_calc_t *n=WEB_NEW(c->arena,css_calc_t);if(n){n->op=op;n->a[0]=a;n->a[1]=b;n->v=v;}return n;
}
static const css_calc_t *tree(calc_t *c,sum_t s){
    if(s.t==2)return s.tree;
    if(s.t==0)return node(c,'n',NULL,NULL,s.n);
    const css_calc_t *px=node(c,'p',NULL,NULL,s.px),*pct=node(c,'%',NULL,NULL,s.pct);
    return s.pct==0?px:s.px==0?pct:node(c,'+',px,pct,0);
}
static int calc_sum(calc_t *,sum_t *);
static int calc_args(calc_t *c,sum_t *v,unsigned max){
    unsigned n=0;
    for(;;){
        if(n==max||!calc_sum(c,&v[n]))return -1;
        n++;
        css_tok_t t=css_next_solid(&c->c);
        if(t.t==CSS_T_END||(t.t==CSS_T_DELIM&&t.c==')'))return (int)n;
        if(t.t!=CSS_T_DELIM||t.c!=',')return -1;
    }
}
static int calc_cmp(const sum_t *a,const sum_t *b,double *d){ /* 0 when a base is needed */
    if(a->t==2||b->t==2||a->t!=b->t)return 0;
    if(a->t==0){*d=a->n-b->n;return 1;}
    if(a->pct==b->pct){*d=a->px-b->px;return 1;}
    if(a->px==b->px){*d=a->pct-b->pct;return 1;}
    return 0;
}
static int calc_minmax(calc_t *c,sum_t *v,int n,int max,sum_t *out){
    sum_t best=v[0];
    for(int i=1;i<n;i++){
        double d;
        if(calc_cmp(&v[i],&best,&d)){if(max?d>0:d<0)best=v[i];}
        else{if((best.t==0)!=(v[i].t==0))return 0;best=(sum_t){.t=2,.tree=node(c,max?'M':'m',tree(c,best),tree(c,v[i]),0)};}
    }
    *out=best;return 1;
}
static int calc_value(calc_t *c,sum_t *out){
    css_tok_t t=css_next_solid(&c->c);*out=(sum_t){0};
    if(t.t==CSS_T_NUM){out->n=t.v;return 1;}
    if(t.t==CSS_T_PCT){out->t=1;out->pct=t.v;return 1;}
    if(t.t==CSS_T_DIM){
        int u=length_unit(t.unit,t.unit_n);
        if(u>=0){out->t=1;out->px=to_px(t.v,u,c->env);return 1;}
        if(css_word(t.unit,t.unit_n,"deg")||css_word(t.unit,t.unit_n,"s")){out->n=t.v;return 1;}
        if(css_word(t.unit,t.unit_n,"turn")){out->n=t.v*360;return 1;}
        if(css_word(t.unit,t.unit_n,"rad")){out->n=t.v*180/M_PI;return 1;}
        if(css_word(t.unit,t.unit_n,"ms")){out->n=t.v/1000;return 1;}
        return 0;
    }
    if(t.t==CSS_T_IDENT){
        if(css_is(&t,"pi")){out->n=M_PI;return 1;}
        if(css_is(&t,"e")){out->n=M_E;return 1;}
        if(css_is(&t,"infinity")){out->n=1e9;return 1;}
        if(css_is(&t,"-infinity")){out->n=-1e9;return 1;}
        return 0;
    }
    if(c->depth>24)return 0;
    c->depth++;int ok=0;sum_t v[16];int n;
    if((t.t==CSS_T_DELIM&&t.c=='(')||css_is(&t,"calc")||css_is(&t,"-webkit-calc")||css_is(&t,"-moz-calc")){n=calc_args(c,v,1);if(n==1){*out=v[0];ok=1;}}
    else if(t.t==CSS_T_FUNC){
        n=calc_args(c,v,16);
        if(n<1)goto done;
        if(css_is(&t,"min"))ok=calc_minmax(c,v,n,0,out);
        else if(css_is(&t,"max"))ok=calc_minmax(c,v,n,1,out);
        else if(css_is(&t,"clamp")&&n==3){sum_t m[2]={v[1],v[2]},r;ok=calc_minmax(c,m,2,0,&r);if(ok){m[0]=v[0];m[1]=r;ok=calc_minmax(c,m,2,1,out);}}
        else if(n==1&&v[0].t==0){
            double x=v[0].n;ok=1;
            if(css_is(&t,"sqrt"))out->n=sqrt(x);
            else if(css_is(&t,"abs"))out->n=fabs(x);
            else if(css_is(&t,"sign"))out->n=x>0?1:x<0?-1:0;
            else if(css_is(&t,"sin"))out->n=sin(x*(c->angle?M_PI/180:1));
            else if(css_is(&t,"cos"))out->n=cos(x*(c->angle?M_PI/180:1));
            else if(css_is(&t,"tan"))out->n=tan(x*(c->angle?M_PI/180:1));
            else if(css_is(&t,"exp"))out->n=exp(x);
            else if(css_is(&t,"log"))out->n=log(x);
            else if(css_is(&t,"round"))out->n=floor(x+0.5);
            else ok=0;
        }else if(n==1&&css_is(&t,"abs")&&v[0].t==1&&v[0].pct==0){*out=v[0];out->px=fabs(out->px);ok=1;}
        else if(n==2&&v[0].t!=2&&v[0].t==v[1].t&&v[0].pct==0&&v[1].pct==0){
            double a=v[0].t?v[0].px:v[0].n,b=v[1].t?v[1].px:v[1].n,r=0;ok=b!=0;
            if(css_is(&t,"mod"))r=b?a-b*floor(a/b):0;
            else if(css_is(&t,"rem"))r=b?fmod(a,b):0;
            else if(css_is(&t,"round"))r=b?floor(a/b+0.5)*b:0;
            else if(css_is(&t,"pow")){r=pow(a,b);ok=1;}
            else if(css_is(&t,"hypot")){r=hypot(a,b);ok=1;}
            else ok=0;
            out->t=v[0].t;if(out->t)out->px=r;else out->n=r;
        }
    }
done:c->depth--;return ok;
}
static int calc_product(calc_t *c,sum_t *out){
    if(!calc_value(c,out))return 0;
    for(;;){
        css_cur_t back=c->c;css_tok_t t=css_next_solid(&c->c);
        if(t.t!=CSS_T_DELIM||(t.c!='*'&&t.c!='/')){c->c=back;return 1;}
        sum_t b;if(!calc_value(c,&b))return 0;
        if(t.c=='/'){
            if(b.t==0){if(b.n==0)b.n=1e-9;b.n=1/b.n;}
            else if(b.t==1&&out->t==1&&b.pct==0&&out->pct==0&&b.px!=0){*out=(sum_t){.n=out->px/b.px};continue;}
            else return 0;
        }
        if(out->t!=0&&b.t!=0)return 0;
        if(out->t==0){sum_t x=*out;*out=b;b=x;}
        if(out->t==0)out->n*=b.n;
        else if(out->t==1){out->px*=b.n;out->pct*=b.n;}
        else out->tree=node(c,'*',out->tree,NULL,b.n);
    }
}
static int calc_sum(calc_t *c,sum_t *out){
    if(!calc_product(c,out))return 0;
    for(;;){
        css_cur_t back=c->c;css_tok_t t=css_next_solid(&c->c);
        int sign=0;
        if(t.t==CSS_T_DELIM&&(t.c=='+'||t.c=='-'))sign=t.c=='+'?1:-1;
        else if((t.t==CSS_T_NUM||t.t==CSS_T_DIM||t.t==CSS_T_PCT)&&t.sign){c->c=back;css_skip_ws(&c->c);sign=1;}
        else{c->c=back;return 1;}
        sum_t b;if(!calc_product(c,&b))return 0;
        if((out->t==0)!=(b.t==0))return 0;
        if(out->t==0)out->n+=sign*b.n;
        else if(out->t==1&&b.t==1){out->px+=sign*b.px;out->pct+=sign*b.pct;}
        else{
            const css_calc_t *r=tree(c,b);if(sign<0)r=node(c,'*',r,NULL,-1);
            *out=(sum_t){.t=2,.tree=node(c,'+',tree(c,*out),r,0)};
        }
    }
}
static double calc_eval(const css_calc_t *n,double base){
    if(!n)return 0;
    switch(n->op){
    case 'n':case 'p':return n->v;
    case '%':return n->v*base/100;
    case '+':return calc_eval(n->a[0],base)+calc_eval(n->a[1],base);
    case '*':return calc_eval(n->a[0],base)*n->v;
    default:{double a=calc_eval(n->a[0],base),b=calc_eval(n->a[1],base);return n->op=='M'?(a>b?a:b):(a<b?a:b);}
    }
}
float css_len(const css_len_t *l,float base){
    if(l->t==CSS_LEN)return l->px+l->pct*base/100;
    return l->t==CSS_CALC?(float)calc_eval(l->calc,base):0;
}
/* `text` is a whole math function. */
static int math(const char *s,size_t n,const css_env_t *env,sum_t *out){
    static web_arena_t none;
    calc_t c={.c={s,s+n},.env=env,.angle=1,.arena=env->arena?env->arena:&none};
    return calc_value(&c,out)&&css_next_solid(&c.c).t==CSS_T_END;
}
static int math_word(const css_tok_t *t){
    static const char *const words[]={"calc","min","max","clamp","-webkit-calc","-moz-calc","round","mod","rem","abs","sign","sqrt","pow","hypot","sin","cos","tan","exp","log"};
    if(t->t==CSS_T_FUNC)for(size_t i=0;i<sizeof(words)/sizeof(*words);i++)if(css_is(t,words[i]))return 1;
    return 0;
}
/* One number, percentage, dimension or math function. kind: 0 number, 1 length or percentage,
 * 2 angle in degrees, 3 time in seconds, 4 fr, 5 resolution. */
static const css_env_t plain={.em=16,.rem=16,.vw=1024,.vh=768,.line_height=19};
int css_read_number(css_cur_t *c,const css_env_t *env,int *kind,css_value_t *v){
    css_cur_t back=*c;css_skip_ws(&back);*c=back;css_tok_t t=css_next(c);*v=(css_value_t){.t=CSS_V_NUM};
    if(t.t==CSS_T_NUM){v->n=t.v;v->kw=t.integer;*kind=0;return 1;}
    if(t.t==CSS_T_PCT){v->t=CSS_V_LEN;v->unit=U_PCT;v->n=t.v;*kind=1;return 1;}
    if(t.t==CSS_T_DIM){
        int u=length_unit(t.unit,t.unit_n);v->n=t.v;
        if(u>=0){v->t=CSS_V_LEN;v->unit=(uint8_t)u;*kind=1;return 1;}
        static const struct {const char *name;double scale;int kind;} other[]={{"deg",1,2},{"rad",180/M_PI,2},{"turn",360,2},{"grad",0.9,2},{"s",1,3},{"ms",0.001,3},{"fr",1,4},{"dpi",1.0/96,5},{"dppx",1,5},{"x",1,5},{"dpcm",2.54/96,5}};
        for(size_t i=0;i<sizeof(other)/sizeof(*other);i++)if(css_word(t.unit,t.unit_n,other[i].name)){v->n*=other[i].scale;*kind=other[i].kind;return 1;}
    }
    if(math_word(&t)){
        css_block(c,')');size_t n=(size_t)(c->p-back.p);sum_t s;
        web_arena_t scratch={0};css_env_t e=env?*env:plain;
        if(!env)e.arena=&scratch;
        int ok=math(back.p,n,&e,&s);web_arena_free(&scratch);
        if(!ok){*c=back;return 0;}
        if(s.t==0){v->n=s.n;*kind=0;v->kw=1;
            /* A time or an angle inside tells what the number means. */
            css_cur_t in={back.p,back.p+n};
            for(css_tok_t x=css_next(&in);x.t!=CSS_T_END;x=css_next(&in))if(x.t==CSS_T_DIM&&length_unit(x.unit,x.unit_n)<0)*kind=css_word(x.unit,x.unit_n,"s")||css_word(x.unit,x.unit_n,"ms")?3:2;
            return 1;}
        *kind=1;v->t=CSS_V_LEN;v->p=back.p;v->len=n;v->kind=1;return 1; /* computed later */
    }
    *c=back;return 0;
}
css_len_t css_compute_len(const css_value_t *v,const css_env_t *env){
    css_len_t l={0};
    if(v->kind==1){
        sum_t s;
        if(!math(v->p,v->len,env,&s))return l;
        if(s.t==2){l.t=CSS_CALC;l.calc=s.tree;}else if(s.t==1){l.px=(float)(s.px>33554428?33554428:s.px<-33554428?-33554428:s.px);l.pct=(float)s.pct;}
        return l;
    }
    /* 0% is not 0: it is `auto` where the base is unknown. */
    if(v->unit==U_PCT)l.pct=v->n==0?CSS_ZERO_PCT:(float)v->n;
    else{double px=to_px(v->n,v->unit,env);l.px=(float)(px>33554428?33554428:px<-33554428?-33554428:px);}
    return l;
}
int css_parse_length(const char *s,size_t n,const css_env_t *env,css_len_t *out){
    css_cur_t c={s,s+n};css_value_t v;int kind;
    if(!css_read_number(&c,env,&kind,&v)||css_peek(c).t!=CSS_T_END)return 0;
    if(kind==0&&v.n==0)*out=(css_len_t){0};
    else if(kind==1)*out=css_compute_len(&v,env);
    else return 0;
    return 1;
}
