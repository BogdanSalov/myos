/* The preprocessor of GLSL: text to tokens, with macros and conditions.
 * Interface: shader.h. */
#include "shader.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct macro { struct macro *next; const char *name; uint32_t n; int params; /* -1: not like a function */ gl_token_t *names,*body; uint32_t count; uint8_t busy,gone; } macro_t;
typedef struct { gl_token_t *v; size_t count,room; } list_t;
typedef struct { const char *s,*end; int line; web_arena_t *a; gl_tokens_t *o; macro_t *macros; list_t text; struct { uint8_t on,done,outer; } ifs[64]; int depth; } lexer_t;

static int fail(lexer_t *l,int line,const char *form,...){if(!*l->o->error){int n=snprintf(l->o->error,sizeof(l->o->error),"ERROR: 0:%d: ",line);va_list v;va_start(v,form);vsnprintf(l->o->error+n,sizeof(l->o->error)-(size_t)n,form,v);va_end(v);}return 0;}
static int add(list_t *t,gl_token_t k){if(WEB_GROW(t->v,t->room,t->count+1))return 0;t->v[t->count++]=k;return 1;}
static int same(const gl_token_t *t,const char *s){return t->n==strlen(s)&&!memcmp(t->s,s,t->n);}
static int scan(lexer_t *l,gl_token_t *t,int line_only){ /* 1: one, 0: the end (of the line) */
    int space=0;
    for(;;){
        if(l->s>=l->end)return 0;
        char c=*l->s;
        if(c=='\\'&&(l->s[1]=='\n'||(l->s[1]=='\r'&&l->s[2]=='\n'))){l->s+=l->s[1]=='\n'?2:3;l->line++;continue;}
        if(c=='\n'){if(line_only)return 0;l->s++;l->line++;space=1;continue;}
        if(c==' '||c=='\t'||c=='\r'||c=='\f'||c=='\v'){l->s++;space=1;continue;}
        if(c=='/'&&l->s[1]=='/'){while(l->s<l->end&&*l->s!='\n'){if(*l->s=='\\'&&l->s[1]=='\n'){l->s++;l->line++;}l->s++;}space=1;continue;}
        if(c=='/'&&l->s[1]=='*'){l->s+=2;while(l->s<l->end&&!(*l->s=='*'&&l->s[1]=='/')){if(*l->s=='\n')l->line++;l->s++;}l->s=l->s+2>l->end?l->end:l->s+2;space=1;continue;}
        break;
    }
    const char *s=l->s;*t=(gl_token_t){.space=(uint8_t)space,.line=l->line,.s=s};
    if(isalpha((unsigned char)*s)||*s=='_'){while(isalnum((unsigned char)*l->s)||*l->s=='_')l->s++;t->type=TK_NAME;}
    else if(isdigit((unsigned char)*s)||(*s=='.'&&isdigit((unsigned char)s[1]))){
        char *e;const char *q=s;int real=0;if(!(*q=='0'&&(q[1]|32)=='x')){while(isdigit((unsigned char)*q))q++;if(*q=='.'||(*q|32)=='e')real=1;}
        if(real){t->v.f=strtod(s,&e);t->type=TK_FLOAT;if((*e|32)=='f')e++;}
        else{t->v.u=(uint32_t)strtoull(s,&e,0);t->type=TK_INT;if((*e|32)=='u'){t->type=TK_UINT;e++;}else if((*e|32)=='f'){t->v.f=strtod(s,NULL);t->type=TK_FLOAT;e++;}}
        l->s=e;
    }else{
        static const char *const ops[]={"<<=",">>=","++","--","<=",">=","==","!=","&&","||","^^","<<",">>","+=","-=","*=","/=","%=","&=","|=","^=","##"};
        t->type=TK_OP;size_t n=1;for(size_t i=0;i<sizeof(ops)/sizeof(*ops);i++)if(!strncmp(s,ops[i],strlen(ops[i]))){n=strlen(ops[i]);break;}
        for(size_t i=0;i<n;i++)t->op|=(int)(unsigned char)s[i]<<(8*i);
        l->s+=n;
    }
    t->n=(uint32_t)(l->s-s);return 1;
}
static macro_t *macro_of(lexer_t *l,const gl_token_t *t){for(macro_t *m=l->macros;m;m=m->next)if(m->n==t->n&&!memcmp(m->name,t->s,t->n))return m->gone?NULL:m;return NULL;}
static void define(lexer_t *l,const char *name,uint32_t value){
    macro_t *m=WEB_NEW(l->a,macro_t);gl_token_t *b=WEB_NEW(l->a,gl_token_t);if(!m||!b)return;
    char *s=web_arena_alloc(l->a,12);if(!s)return;
    b->type=TK_INT;b->v.u=value;b->s=s;b->n=(uint32_t)snprintf(s,12,"%u",value);*m=(macro_t){.next=l->macros,.name=name,.n=(uint32_t)strlen(name),.params=-1,.body=b,.count=1};l->macros=m;
}
static int expand(lexer_t *l,const gl_token_t *t,size_t n,list_t *o,int depth){
    if(depth>60)return fail(l,n?t->line:0,"macros go too deep");
    for(size_t i=0;i<n;i++){
        macro_t *m=t[i].type==TK_NAME?macro_of(l,&t[i]):NULL;
        if(!m||m->busy){
            gl_token_t k=t[i];if(k.type==TK_NAME&&same(&k,"__LINE__")){k.type=TK_INT;k.v.u=(uint32_t)k.line;}
            if(!add(o,k))return 0;
            continue;
        }
        int line=t[i].line;if(m->params<0){size_t from=o->count;m->busy=1;int ok=expand(l,m->body,m->count,o,depth+1);m->busy=0;if(!ok)return 0;for(size_t k=from;k<o->count;k++)o->v[k].line=line;continue;}
        if(i+1>=n||t[i+1].op!='('){if(!add(o,t[i]))return 0;continue;}
        size_t start[33],end[33];int count=0,deep=1;size_t k=i+2;start[0]=k;
        for(;k<n&&deep;k++){
            if(t[k].op=='(')deep++;
            else if(t[k].op==')'){if(!--deep)end[count++]=k;}
            else if(t[k].op==','&&deep==1){if(count>30)return fail(l,line,"too many arguments of a macro");end[count++]=k;start[count]=k+1;}
        }
        if(deep)return fail(l,line,"unterminated arguments of '%.*s'",(int)m->n,m->name);
        if(m->params==0&&count==1&&start[0]==end[0])count=0;
        if(count!=m->params)return fail(l,line,"'%.*s' takes %d arguments",(int)m->n,m->name,m->params);
        list_t full={0};int ok=1;
        for(uint32_t b=0;b<m->count&&ok;b++){
            int p=-1;if(m->body[b].type==TK_NAME)for(int q=0;q<m->params;q++)if(m->names[q].n==m->body[b].n&&!memcmp(m->names[q].s,m->body[b].s,m->body[b].n))p=q;
            ok=p<0?add(&full,m->body[b]):expand(l,t+start[p],end[p]-start[p],&full,depth+1);
        }
        size_t from=o->count;m->busy=1;if(ok)ok=expand(l,full.v,full.count,o,depth+1);m->busy=0;free(full.v);if(!ok)return 0;
        for(size_t q=from;q<o->count;q++)o->v[q].line=line;
        i=k-1;
    }
    return 1;
}
static int flush(lexer_t *l){list_t o={.v=l->o->v,.count=l->o->count,.room=l->o->room};int ok=expand(l,l->text.v,l->text.count,&o,0);l->o->v=o.v;l->o->count=o.count;l->o->room=o.room;l->text.count=0;return ok;}
/* ---- #if ---- */
typedef struct { lexer_t *l; const gl_token_t *t,*end; int line,bad; } cond_t;
static int64_t value(cond_t *c,int level);
static int64_t single(cond_t *c){
    if(c->t>=c->end){c->bad=1;return 0;}
    const gl_token_t *t=c->t++;
    if(t->type==TK_INT||t->type==TK_UINT)return t->v.u;
    if(t->op=='!')return !single(c);
    if(t->op=='-')return -single(c);
    if(t->op=='+')return single(c);
    if(t->op=='~')return ~single(c);
    if(t->op=='('){int64_t v=value(c,0);if(c->t<c->end&&c->t->op==')')c->t++;else c->bad=1;return v;}
    if(t->type==TK_NAME)return 0;
    c->bad=1;return 0;
}
static int64_t value(cond_t *c,int level){
    static const struct { int op,level; } ops[]={{'|'|'|'<<8,1},{'&'|'&'<<8,2},{'|',3},{'^',4},{'&',5},{'='|'='<<8,6},{'!'|'='<<8,6},{'<',7},{'>',7},{'<'|'='<<8,7},{'>'|'='<<8,7},{'<'|'<'<<8,8},{'>'|'>'<<8,8},{'+',9},{'-',9},{'*',10},{'/',10},{'%',10}};
    int64_t a=single(c);
    while(c->t<c->end){
        int p=0,op=c->t->op;for(size_t i=0;i<sizeof(ops)/sizeof(*ops);i++)if(ops[i].op==op)p=ops[i].level;
        if(!p||p<=level)break;
        c->t++;int64_t b=value(c,p);
        switch(op){
        case '|'|'|'<<8:a=a||b;break;case '&'|'&'<<8:a=a&&b;break;case '|':a|=b;break;case '^':a^=b;break;case '&':a&=b;break;case '='|'='<<8:a=a==b;break;case '!'|'='<<8:a=a!=b;break;
        case '<':a=a<b;break;case '>':a=a>b;break;case '<'|'='<<8:a=a<=b;break;case '>'|'='<<8:a=a>=b;break;case '<'|'<'<<8:a=(int64_t)((uint64_t)a<<(b&63));break;case '>'|'>'<<8:a>>=b&63;break;
        case '+':a+=b;break;case '-':a-=b;break;case '*':a*=b;break;default:if(!b){c->bad=1;break;}a=op=='/'?a/b:a%b;
        }
    }
    return a;
}
static int holds(lexer_t *l,const gl_token_t *t,size_t n,int line,int *yes){
    list_t o={0},full={0};int ok=1;
    for(size_t i=0;i<n&&ok;i++){ /* defined(X) goes first, X is not replaced there */
        if(t[i].type==TK_NAME&&same(&t[i],"defined")){
            int p=i+1<n&&t[i+1].op=='(';size_t k=i+1+(size_t)p;if(k>=n||t[k].type!=TK_NAME||(p&&(k+1>=n||t[k+1].op!=')'))){ok=fail(l,line,"'defined' needs a name");break;}
            gl_token_t v={.type=TK_INT,.line=line,.s="1",.n=1};v.v.u=macro_of(l,&t[k])!=NULL||same(&t[k],"__LINE__");ok=add(&o,v);i=k+(size_t)p;
        }else ok=add(&o,t[i]);
    }
    if(ok)ok=expand(l,o.v,o.count,&full,0);
    if(ok){cond_t c={.l=l,.t=full.v,.end=full.v+full.count,.line=line};*yes=value(&c,0)!=0;if(c.bad||c.t!=c.end)ok=fail(l,line,"invalid condition");}
    free(o.v);free(full.v);return ok;
}
static int directive(lexer_t *l){
    gl_token_t name,t;int line=l->line;if(!scan(l,&name,1))return 1;
    list_t rest={0};while(scan(l,&t,1))if(!add(&rest,t)){free(rest.v);return 0;}
    int ok=1,on=!l->depth||l->ifs[l->depth-1].on,yes=0;const gl_token_t *r=rest.v;size_t n=rest.count;
    if(same(&name,"if")||same(&name,"ifdef")||same(&name,"ifndef")){
        if(l->depth==64)ok=fail(l,line,"conditions go too deep");
        else{
            if(on){if(name.n==2)ok=holds(l,r,n,line,&yes);else if(!n||r->type!=TK_NAME)ok=fail(l,line,"a name is missing");else yes=(macro_of(l,r)!=NULL)==(name.n==5);}
            l->ifs[l->depth].on=(uint8_t)(on&&yes);l->ifs[l->depth].done=(uint8_t)yes;l->ifs[l->depth++].outer=(uint8_t)on;
        }
    }else if(same(&name,"elif")||same(&name,"else")){
        if(!l->depth)ok=fail(l,line,"#%.*s without #if",(int)name.n,name.s);
        else{int k=l->depth-1;yes=1;if(l->ifs[k].outer&&!l->ifs[k].done&&name.s[2]=='i')ok=holds(l,r,n,line,&yes);l->ifs[k].on=(uint8_t)(l->ifs[k].outer&&!l->ifs[k].done&&yes);l->ifs[k].done|=l->ifs[k].on;}
    }else if(same(&name,"endif")){if(!l->depth)ok=fail(l,line,"#endif without #if");else l->depth--;}
    else if(!on);
    else if(same(&name,"define")){
        if(!n||r->type!=TK_NAME)ok=fail(l,line,"a name is missing");
        else{
            macro_t *m=WEB_NEW(l->a,macro_t);size_t k=1;if(!m){free(rest.v);return 0;}
            *m=(macro_t){.next=l->macros,.name=r->s,.n=r->n,.params=-1};
            if(n>1&&r[1].op=='('&&!r[1].space){m->params=0;m->names=WEB_NEW_N(l->a,gl_token_t,n);for(k=2;k<n&&r[k].op!=')';k++)if(r[k].type==TK_NAME&&m->names)m->names[m->params++]=r[k];k++;if(k>n)ok=fail(l,line,"invalid #define");}
            if(ok){m->count=(uint32_t)(n-k);m->body=WEB_NEW_N(l->a,gl_token_t,m->count+1);if(m->body)memcpy(m->body,r+k,m->count*sizeof(*r));else ok=0;l->macros=m;}
        }
    }else if(same(&name,"undef")){macro_t *m=n?macro_of(l,r):NULL;if(m){macro_t *g=WEB_NEW(l->a,macro_t);if(g){*g=*m;g->gone=1;g->next=l->macros;l->macros=g;}}}
    else if(same(&name,"error"))ok=fail(l,line,"#error %.*s",n?(int)(r[n-1].s+r[n-1].n-r->s):0,n?r->s:"");
    else if(same(&name,"version")){if(!n||r->type!=TK_INT||(r->v.u!=100&&r->v.u!=300))ok=fail(l,line,"this version of GLSL is not supported");else if(l->o->count)ok=fail(l,line,"#version has to come first");else{l->o->version=(int)r->v.u;}}
    else if(same(&name,"extension")){
        static const struct { const char *name; unsigned bit; } known[]={{"GL_OES_standard_derivatives",GL_X_DERIVATIVES},{"GL_EXT_frag_depth",GL_X_DEPTH},{"GL_EXT_shader_texture_lod",GL_X_LOD},{"GL_EXT_draw_buffers",GL_X_BUFFERS}};
        unsigned bit=0;if(n>2)for(size_t i=0;i<4;i++)if(same(r,known[i].name))bit=known[i].bit;
        if(n>2&&!same(r,"all")){if(same(r+2,"disable"))l->o->extensions&=~bit;else if(bit&&(l->o->extensions>>8&bit))l->o->extensions|=bit;else if(same(r+2,"require")&&!(l->o->version==300&&bit))ok=fail(l,line,"extension '%.*s' is not supported",(int)r->n,r->s);}
    }else if(!same(&name,"pragma")&&!same(&name,"line"))ok=fail(l,line,"invalid directive '%.*s'",(int)name.n,name.s);
    free(rest.v);return ok;
}
int gl_lex(const char *text,web_arena_t *a,unsigned extensions,int fragment,gl_tokens_t *o){
    *o=(gl_tokens_t){.version=100,.extensions=extensions<<8};lexer_t l={.s=text,.end=text+strlen(text),.line=1,.a=a,.o=o};int ok=1;
    const char *v=text;while(*v&&isspace((unsigned char)*v))v++;
    int three=!strncmp(v,"#version",8)&&strtol(v+8,NULL,10)==300;
    define(&l,"GL_ES",1);define(&l,"__VERSION__",three?300:100);define(&l,"GL_FRAGMENT_PRECISION_HIGH",1);(void)fragment;
    if(!three){if(extensions&GL_X_DERIVATIVES)define(&l,"GL_OES_standard_derivatives",1);if(extensions&GL_X_DEPTH)define(&l,"GL_EXT_frag_depth",1);if(extensions&GL_X_LOD)define(&l,"GL_EXT_shader_texture_lod",1);if(extensions&GL_X_BUFFERS)define(&l,"GL_EXT_draw_buffers",1);}
    while(ok){
        gl_token_t t;const char *before=l.s;int line=l.line;if(!scan(&l,&t,0))break;
        int first=before==text||line!=t.line;if(!first){const char *q=t.s;while(q>text&&(q[-1]==' '||q[-1]=='\t'))q--;first=q==text||q[-1]=='\n';}
        if(t.op=='#'&&first){ok=flush(&l)&&directive(&l);continue;}
        if(l.depth&&!l.ifs[l.depth-1].on)continue;
        if(t.type==TK_OP&&((unsigned char)*t.s>126||strchr("#$@`\"'\\",*t.s)))ok=fail(&l,t.line,"invalid character");
        else ok=add(&l.text,t);
    }
    if(ok&&l.depth)ok=fail(&l,l.line,"unterminated #if");
    if(ok)ok=flush(&l);
    list_t end={.v=o->v,.count=o->count,.room=o->room};if(ok)ok=add(&end,(gl_token_t){.type=TK_END,.line=l.line,.s="end of file",.n=11});o->v=end.v;o->count=end.count;o->room=end.room;
    free(l.text.v);if(!ok&&!*o->error)snprintf(o->error,sizeof(o->error),"ERROR: out of memory");
    return ok;
}
