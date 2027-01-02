/* Shaders in GLSL to the code of shader.h, in one pass and without a tree:
 * a call reads the text of the function again with its arguments in place,
 * and an operation on constants is run at once. */
#include "shader.h"
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define K (1<<28) /* a register with a constant, until the end */
enum { IS_VAR, IS_TYPE, IS_FUNCTION };
typedef struct func func_t;
typedef struct sym {
    struct sym *next; const char *name; uint32_t n; uint8_t kind,fixed; /* fixed: can't be written */
    gl_type_t type; int reg,depth,kills; int *built; func_t *f; int members,member_count; /* built: a built-in variable: where its register is told; members: <0: the kind of an interface variable, else a block with a name of its own */
} sym_t;
typedef struct { const char *name; uint32_t n; gl_type_t type; uint8_t in,out,fixed,written; } param_t;
struct func { func_t *next; const char *name; uint32_t n; gl_type_t type; param_t *params; int count; size_t body; sym_t *scope; uint8_t busy; };
typedef struct { gl_type_t t; int reg; sym_t *var; uint8_t swn,sw[4]; int dyn,dynmax; } val_t; /* var: can be written; swn: so many components out of order; dyn: the register of an offset or -1 */
typedef struct {
    jmp_buf out; char error[300]; gl_shader_t *s; web_arena_t *a; gl_tokens_t t; size_t at,sealed; /* sealed: the code up to here ends with an operation that writes to a variable */
    sym_t *syms; func_t *functions,*now; int top,max,mute,depth,kills,switches,loops,call_depth,effects;
    uint32_t *known; size_t known_count,known_room,code_room; gl_lane_t *scratch;
    gl_type_t result; int result_reg,call_level,call_kills; int max_outputs; sym_t *color,*data;
} comp_t;

static const gl_type_t VOID={GL_T_VOID,1,1,0,-1,-1,NULL},FLOAT={GL_T_FLOAT,1,1,0,-1,-1,NULL},INT={GL_T_INT,1,1,0,-1,-1,NULL},UINT={GL_T_UINT,1,1,0,-1,-1,NULL},BOOL={GL_T_BOOL,1,1,0,-1,-1,NULL};
static gl_type_t vec(int base,int n){gl_type_t t=FLOAT;t.base=(uint8_t)base;t.rows=(uint8_t)n;return t;}
int gl_type_size(gl_type_t t){int n=t.base==GL_T_STRUCT?t.s->size:t.base==GL_T_VOID?0:t.cols*t.rows;if(t.array>=0)n*=t.array;if(t.more>=0)n*=t.more;return n;}
static int same_type(gl_type_t a,gl_type_t b){return a.base==b.base&&a.cols==b.cols&&a.rows==b.rows&&a.sampler==b.sampler&&a.array==b.array&&a.more==b.more&&a.s==b.s;}
static int plain(gl_type_t t){return t.array<0&&t.base!=GL_T_STRUCT&&t.base!=GL_T_SAMPLER&&t.base!=GL_T_VOID;}
static int scalar(gl_type_t t){return plain(t)&&t.cols*t.rows==1;}
static int whole(gl_type_t t){return t.base==GL_T_INT||t.base==GL_T_UINT;}

static const gl_token_t *tok(comp_t *c){return &c->t.v[c->at];}
_Noreturn static void bad(comp_t *c,const char *form,...){
    int n=snprintf(c->error,sizeof(c->error),"ERROR: 0:%d: '%.*s' : ",tok(c)->line,(int)(tok(c)->n>40?40:tok(c)->n),tok(c)->s);va_list v;va_start(v,form);vsnprintf(c->error+n,sizeof(c->error)-(size_t)n,form,v);va_end(v);longjmp(c->out,1);
}
#define OP2(a,b) ((a)|(b)<<8)
#define OP3(a,b,d) ((a)|(b)<<8|(d)<<16)
static int is(const gl_token_t *t,const char *s){return t->type==TK_NAME&&t->n==strlen(s)&&!memcmp(t->s,s,t->n);}
static int at_op(comp_t *c,int op){return tok(c)->op==op;}
static int take(comp_t *c,int op){if(tok(c)->op!=op)return 0;c->at++;return 1;}
static int word(comp_t *c,const char *s){if(!is(tok(c),s))return 0;c->at++;return 1;}
static void want(comp_t *c,int op){if(!take(c,op)){char s[4]={(char)op,(char)(op>>8),(char)(op>>16),0};bad(c,"syntax error, '%s' expected",s);}}
static const char *keep_name(comp_t *c,const gl_token_t *t){char *s=web_arena_strndup(c->a,t->s,t->n);if(!s)bad(c,"out of memory");return s;}

/* ---- code ---- */
static int alloc(comp_t *c,int n){int r=c->top;c->top+=n;if(c->top>c->max)c->max=c->top;if(c->top>60000)bad(c,"the shader needs too many registers");return r;}
static int constants(comp_t *c,const uint32_t *v,int n){
    for(size_t i=0;i+(size_t)n<=c->known_count;i++)if(!memcmp(c->known+i,v,(size_t)n*4))return K|(int)i;
    if(WEB_GROW(c->known,c->known_room,c->known_count+(size_t)n))bad(c,"out of memory");
    memcpy(c->known+c->known_count,v,(size_t)n*4);c->known_count+=(size_t)n;return K|(int)(c->known_count-(size_t)n);
}
static int kf(comp_t *c,float f){uint32_t u;memcpy(&u,&f,4);return constants(c,&u,1);}
static int ki(comp_t *c,int i){uint32_t u=(uint32_t)i;return constants(c,&u,1);}
static uint32_t known(comp_t *c,int reg,int i){return c->known[(reg&~K)+i];}
/* How many registers an operation reads and writes. */
static void spans(const gl_ins_t *i,int *d,int *a,int *b,int *e){
    int n=i->n,x=i->x;*d=*a=n;*b=*e=0;
    switch(i->op){
    case GL_ADD:case GL_SUB:case GL_MUL:case GL_DIV:case GL_MOD:case GL_MIN:case GL_MAX:case GL_POW:case GL_ATAN2:case GL_STEP:case GL_LT:case GL_LE:case GL_EQ:case GL_NE:case GL_ILT:case GL_ILE:case GL_IEQ:case GL_INE:case GL_ULT:case GL_ULE:
    case GL_IADD:case GL_ISUB:case GL_IMUL:case GL_IDIV:case GL_IMOD:case GL_UDIV:case GL_UMOD:case GL_IMIN:case GL_IMAX:case GL_UMIN:case GL_UMAX:case GL_AND:case GL_OR:case GL_XOR:case GL_SHL:case GL_SHR:case GL_USHR:*b=n;break;
    case GL_CLAMP:case GL_MIX:case GL_SMOOTH:case GL_SELECT:case GL_MAD:*b=*e=n;break;
    case GL_DOT:*d=1;*b=n;break;
    case GL_LENGTH:case GL_ANY:case GL_ALL:*d=1;break;
    case GL_CROSS:*b=3;break;
    case GL_MATMUL:*d=(x&15)*(x>>4&15);*a=(x>>4&15)*(x>>8&15);*b=(x&15)*(x>>8&15);break;
    case GL_DET:*d=1;*a=x*x;break;
    case GL_INVERSE:*d=*a=x*x;break;
    case GL_PACK:*d=x&1?2:1;*a=x&1?1:2;break;
    case GL_TEX:*d=4;*a=n;*b=1;*e=x&GL_TEX_GRAD?2*(n>3?3:n):x&(GL_TEX_BIAS|GL_TEX_LOD)?1:0;break;
    default:break;
    }
    if(i->flat&1&&*a)*a=1;
    if(i->flat&2&&*b)*b=1;
    if(i->flat&4&&*e)*e=1;
}
static void put(comp_t *c,gl_ins_t i){
    if(c->mute)return;
    if(WEB_GROW(c->s->code,c->code_room,c->s->count+1)||c->s->count>400000)bad(c,"the shader is too long");
    c->s->code[c->s->count++]=i;
}
static int pure(int op){return op>=GL_MOV&&op<=GL_SELECT&&op!=GL_MOVM&&op!=GL_LOADX&&op!=GL_STOREX;}
static int result(comp_t *c,gl_ins_t i){ /* -> the register of the result */
    int d,a,b,e;spans(&i,&d,&a,&b,&e);
    if((pure(i.op)||i.op==GL_PACK)&&i.a&K&&(!b||i.b&K)&&(!e||i.c&K)&&d+a+b+e<=200){
        gl_lane_t *r=c->scratch;int in[3]={i.a,i.b,i.c},size[3]={a,b,e},at=d;gl_ins_t k[2]={i,{.op=GL_STOP}};int32_t *to[3]={&k[0].a,&k[0].b,&k[0].c};
        for(int q=0;q<3;q++){*to[q]=at;for(int w=0;w<size[q];w++)for(int l=0;l<GL_LANES;l++)r[at+w].u[l]=known(c,in[q],w);at+=size[q];}
        k[0].d=0;gl_run_t run={.r=r};memset(run.alive,255,sizeof(run.alive));gl_run(k,&run);free(run.stack);
        uint32_t v[64];for(int q=0;q<d&&q<64;q++)v[q]=r[q].u[0];
        return constants(c,v,d);
    }
    i.d=alloc(c,d);put(c,i);return i.d;
}
static int op1(comp_t *c,int op,int n,int a){return result(c,(gl_ins_t){.op=(uint16_t)op,.n=(uint8_t)n,.a=a});}
static int op2(comp_t *c,int op,int n,int a,int b,int flat){return result(c,(gl_ins_t){.op=(uint16_t)op,.n=(uint8_t)n,.a=a,.b=b,.flat=(uint8_t)flat});}
static int op3(comp_t *c,int op,int n,int a,int b,int e,int flat){return result(c,(gl_ins_t){.op=(uint16_t)op,.n=(uint8_t)n,.a=a,.b=b,.c=e,.flat=(uint8_t)flat});}
static void copy(comp_t *c,int d,int a,int n,int masked){while(n>0){int k=n>200?200:n;put(c,(gl_ins_t){.op=masked?GL_MOVM:GL_MOV,.n=(uint8_t)k,.d=d,.a=a});d+=k;a+=k;n-=k;}}
static val_t rvalue(gl_type_t t,int reg){return (val_t){.t=t,.reg=reg,.dyn=-1};}
static int load(comp_t *c,val_t *v){ /* -> all of it in a row */
    int n=gl_type_size(v->t);
    if(v->dyn>=0){
        int full=v->swn?4:n;for(int k=0;k<v->swn;k++)if(k==0||v->sw[k]+1>full)full=v->sw[k]+1;
        if(v->swn){full=0;for(int k=0;k<v->swn;k++)if(v->sw[k]>=full)full=v->sw[k]+1;}
        int d=alloc(c,full);for(int at=0;at<full;at+=200)put(c,(gl_ins_t){.op=GL_LOADX,.n=(uint8_t)(full-at>200?200:full-at),.d=d+at,.a=v->reg+at,.b=v->dyn,.x=v->dynmax});
        v->reg=d;v->dyn=-1;
    }
    if(v->swn){
        if(v->reg&K){uint32_t u[4];for(int k=0;k<v->swn;k++)u[k]=known(c,v->reg,v->sw[k]);v->reg=constants(c,u,v->swn);}
        else{int d=alloc(c,v->swn);for(int k=0;k<v->swn;k++)put(c,(gl_ins_t){.op=GL_MOV,.n=1,.d=d+k,.a=v->reg+v->sw[k]});v->reg=d;}
        v->swn=0;
    }
    v->var=NULL;return v->reg;
}
static int clash(int a,int n,int b,int m){return n&&m&&a<b+m&&b<a+n;}
static void assign(comp_t *c,const val_t *to,int from){
    int n=gl_type_size(to->t);const sym_t *s=to->var;c->effects++;if(!s||s->fixed)bad(c,"l-value required (can't modify it)");
    int masked=s->depth!=c->depth||s->kills!=c->kills;
    if(to->dyn>=0){
        if(!to->swn)for(int at=0;at<n;at+=200)put(c,(gl_ins_t){.op=GL_STOREX,.n=(uint8_t)(n-at>200?200:n-at),.d=to->reg+at,.a=from+at,.c=to->dyn,.x=to->dynmax});
        else for(int k=0;k<to->swn;k++)put(c,(gl_ins_t){.op=GL_STOREX,.n=1,.d=to->reg+to->sw[k],.a=from+k,.c=to->dyn,.x=to->dynmax});
        return;
    }
    if(!(from&K)&&from!=to->reg&&clash(from,n,to->reg,to->swn?4:n)){int d=alloc(c,n);copy(c,d,from,n,0);from=d;}
    if(to->swn){for(int k=0;k<to->swn;k++)copy(c,to->reg+to->sw[k],from+k,1,masked);return;}
    if(!masked&&!c->mute&&c->s->count){ /* the last operation writes there itself */
        gl_ins_t *l=&c->s->code[c->s->count-1];int d,a,b,e;spans(l,&d,&a,&b,&e);int each=l->op<=GL_SMOOTH||(l->op>=GL_LT&&l->op<=GL_SELECT&&l->op!=GL_ANY&&l->op!=GL_ALL);
        if((pure(l->op)||l->op==GL_TEX||l->op==GL_PACK)&&l->d==from&&d==n&&from>=s->reg+gl_type_size(s->type)){
            int fine=1,in[3]={l->a,l->b,l->c},size[3]={a,b,e};for(int k=0;k<3;k++)if(!(in[k]&K)&&clash(to->reg,n,in[k],size[k])&&!(each&&in[k]==to->reg&&size[k]==n))fine=0;
            if(fine){l->d=to->reg;c->sealed=c->s->count;return;}
        }
    }
    if(from!=to->reg)copy(c,to->reg,from,n,masked);
}
/* ---- names ---- */
static sym_t *declare(comp_t *c,int kind,const char *name,uint32_t n,gl_type_t t,int reg){
    sym_t *s=WEB_NEW(c->a,sym_t);if(!s)bad(c,"out of memory");
    *s=(sym_t){.next=c->syms,.kind=(uint8_t)kind,.name=name,.n=n,.type=t,.reg=reg,.depth=c->depth,.kills=c->kills};c->syms=s;return s;
}
static sym_t *find(comp_t *c,const gl_token_t *t){for(sym_t *s=c->syms;s;s=s->next)if(s->n==t->n&&!memcmp(s->name,t->s,t->n))return s;return NULL;}
static val_t expression(comp_t *c);
static val_t assignment(comp_t *c);
static gl_struct_t *structure(comp_t *c);
static int type_of(comp_t *c,gl_type_t *o){ /* 0: no type stands here */
    const gl_token_t *t=tok(c);if(t->type!=TK_NAME)return 0;
    static const struct { const char *name; uint8_t base,cols,rows,sampler; } names[]={
        {"void",GL_T_VOID,1,1,0},{"float",GL_T_FLOAT,1,1,0},{"int",GL_T_INT,1,1,0},{"uint",GL_T_UINT,1,1,0},{"bool",GL_T_BOOL,1,1,0},{"vec2",GL_T_FLOAT,1,2,0},{"vec3",GL_T_FLOAT,1,3,0},{"vec4",GL_T_FLOAT,1,4,0},{"ivec2",GL_T_INT,1,2,0},{"ivec3",GL_T_INT,1,3,0},{"ivec4",GL_T_INT,1,4,0},
        {"uvec2",GL_T_UINT,1,2,0},{"uvec3",GL_T_UINT,1,3,0},{"uvec4",GL_T_UINT,1,4,0},{"bvec2",GL_T_BOOL,1,2,0},{"bvec3",GL_T_BOOL,1,3,0},{"bvec4",GL_T_BOOL,1,4,0},{"mat2",GL_T_FLOAT,2,2,0},{"mat3",GL_T_FLOAT,3,3,0},{"mat4",GL_T_FLOAT,4,4,0},
        {"sampler2D",GL_T_SAMPLER,1,1,GL_S_2D},{"samplerCube",GL_T_SAMPLER,1,1,GL_S_CUBE},
        {"mat2x2",GL_T_FLOAT,2,2,0},{"mat2x3",GL_T_FLOAT,2,3,0},{"mat2x4",GL_T_FLOAT,2,4,0},{"mat3x2",GL_T_FLOAT,3,2,0},{"mat3x3",GL_T_FLOAT,3,3,0},{"mat3x4",GL_T_FLOAT,3,4,0},{"mat4x2",GL_T_FLOAT,4,2,0},{"mat4x3",GL_T_FLOAT,4,3,0},{"mat4x4",GL_T_FLOAT,4,4,0},
        {"sampler3D",GL_T_SAMPLER,1,1,GL_S_3D},{"sampler2DArray",GL_T_SAMPLER,1,1,GL_S_ARRAY},{"sampler2DShadow",GL_T_SAMPLER,1,1,GL_S_2D|GL_S_SHADOW},{"samplerCubeShadow",GL_T_SAMPLER,1,1,GL_S_CUBE|GL_S_SHADOW},{"sampler2DArrayShadow",GL_T_SAMPLER,1,1,GL_S_ARRAY|GL_S_SHADOW},
        {"isampler2D",GL_T_SAMPLER,1,1,GL_S_2D|GL_S_INT},{"isampler3D",GL_T_SAMPLER,1,1,GL_S_3D|GL_S_INT},{"isamplerCube",GL_T_SAMPLER,1,1,GL_S_CUBE|GL_S_INT},{"isampler2DArray",GL_T_SAMPLER,1,1,GL_S_ARRAY|GL_S_INT},
        {"usampler2D",GL_T_SAMPLER,1,1,GL_S_2D|GL_S_UINT},{"usampler3D",GL_T_SAMPLER,1,1,GL_S_3D|GL_S_UINT},{"usamplerCube",GL_T_SAMPLER,1,1,GL_S_CUBE|GL_S_UINT},{"usampler2DArray",GL_T_SAMPLER,1,1,GL_S_ARRAY|GL_S_UINT}};
    for(size_t i=0;i<sizeof(names)/sizeof(*names);i++)if(is(t,names[i].name)){
        if(c->t.version<300&&(i>=22||names[i].base==GL_T_UINT))break;
        *o=(gl_type_t){names[i].base,names[i].cols,names[i].rows,names[i].sampler,-1,-1,NULL};c->at++;return 1;
    }
    if(is(t,"struct")){gl_struct_t *s=structure(c);*o=(gl_type_t){GL_T_STRUCT,1,1,0,-1,-1,s};return 1;}
    sym_t *s=find(c,t);if(s&&s->kind==IS_TYPE){*o=s->type;c->at++;return 1;}
    return 0;
}
static int count_of(comp_t *c){ /* past [ : a constant number ]; 0: nothing in it */
    if(take(c,']'))return 0;
    val_t v=expression(c);if(!scalar(v.t)||!whole(v.t)||!(load(c,&v)&K))bad(c,"array size must be a constant integer expression");
    int n=(int)known(c,v.reg,0);if(n<1||n>16384)bad(c,"array size must be greater than zero");
    want(c,']');return n;
}
static void arrays(comp_t *c,gl_type_t *t){while(take(c,'[')){int n=count_of(c);if(t->array<0)t->array=n;else if(t->more<0)t->more=n;else bad(c,"too many dimensions of an array");}}
static int precision(comp_t *c){return word(c,"highp")?3:word(c,"mediump")?2:word(c,"lowp")?1:0;}
static gl_struct_t *structure(comp_t *c){
    c->at++;gl_struct_t *s=WEB_NEW(c->a,gl_struct_t);if(!s)bad(c,"out of memory");
    *s=(gl_struct_t){.name=""};const gl_token_t *name=NULL;if(tok(c)->type==TK_NAME){name=tok(c);s->name=keep_name(c,name);c->at++;}
    want(c,'{');gl_field_t f[128];
    while(!take(c,'}')){
        precision(c);gl_type_t t;if(!type_of(c,&t)||t.base==GL_T_VOID)bad(c,"a type of a member expected");
        arrays(c,&t);
        do{
            if(s->count==128)bad(c,"too many members");
            if(tok(c)->type!=TK_NAME)bad(c,"a name expected");
            gl_type_t q=t;const char *n=keep_name(c,tok(c));c->at++;arrays(c,&q);f[s->count++]=(gl_field_t){n,q,s->size};s->size+=gl_type_size(q);
        }while(take(c,','));
        want(c,';');
    }
    s->fields=WEB_NEW_N(c->a,gl_field_t,s->count+1);if(!s->fields)bad(c,"out of memory");
    memcpy(s->fields,f,(size_t)s->count*sizeof(*f));if(name)declare(c,IS_TYPE,name->s,name->n,(gl_type_t){GL_T_STRUCT,1,1,0,-1,-1,s},0);
    return s;
}
/* ---- expressions ---- */
static int convert(comp_t *c,int n,int from,int to,int reg){
    static const uint8_t how[5][5]={[GL_T_FLOAT]={0,GL_MOV,GL_I2F,GL_U2F,GL_B2F},[GL_T_INT]={0,GL_F2I,GL_MOV,GL_MOV,GL_B2I},[GL_T_UINT]={0,GL_F2U,GL_MOV,GL_MOV,GL_B2I},[GL_T_BOOL]={0,GL_F2B,GL_I2B,GL_I2B,GL_MOV}};
    int op=how[to][from];return op==GL_MOV?reg:op1(c,op,n,reg);
}
static int gather(comp_t *c,int n,const int *from){ /* single registers to a row */
    int row=1,all=1;for(int i=0;i<n;i++){if(from[i]!=from[0]+i)row=0;if(!(from[i]&K))all=0;}
    if(row)return from[0];
    if(all){uint32_t u[64];for(int i=0;i<n;i++)u[i]=known(c,from[i],0);return constants(c,u,n);}
    int d=alloc(c,n);for(int i=0;i<n;){int k=1;while(i+k<n&&from[i+k]==from[i]+k)k++;copy(c,d+i,from[i],k,0);i+=k;}
    return d;
}
static val_t construct(comp_t *c,gl_type_t t,val_t *v,int n){
    for(int i=0;i<n;i++)load(c,&v[i]);
    if(t.array>=0){
        if(t.array==0)t.array=n;
        gl_type_t e=t;e.array=t.more;e.more=-1;int size=gl_type_size(e);if(n!=t.array)bad(c,"wrong number of arguments of an array");
        int all=1;for(int i=0;i<n;i++){if(!same_type(v[i].t,e))bad(c,"wrong type of an element");if(!(v[i].reg&K))all=0;}
        if(all){uint32_t *u=WEB_NEW_N(c->a,uint32_t,n*size+1);if(!u)bad(c,"out of memory");for(int i=0;i<n;i++)for(int k=0;k<size;k++)u[i*size+k]=known(c,v[i].reg,k);return rvalue(t,constants(c,u,n*size));}
        int d=alloc(c,n*size);for(int i=0;i<n;i++)copy(c,d+i*size,v[i].reg,size,0);
        return rvalue(t,d);
    }
    if(t.base==GL_T_STRUCT){
        if(n!=t.s->count)bad(c,"wrong number of arguments of a structure");
        int d=alloc(c,t.s->size);for(int i=0;i<n;i++){if(!same_type(v[i].t,t.s->fields[i].type))bad(c,"wrong type of a member");copy(c,d+t.s->fields[i].at,v[i].reg,gl_type_size(v[i].t),0);}
        return rvalue(t,d);
    }
    if(!n||!plain(t))bad(c,"invalid constructor");
    for(int i=0;i<n;i++)if(!plain(v[i].t))bad(c,"invalid argument of a constructor");
    int need=t.cols*t.rows,from[64],have=0;
    if(n==1&&scalar(v[0].t)){
        int r=convert(c,1,v[0].t.base,t.base,v[0].reg);if(need==1)return rvalue(t,r);
        int zero=t.cols>1?kf(c,0):0;for(int i=0;i<need;i++)from[i]=t.cols>1&&i/t.rows!=i%t.rows?zero:r;
        return rvalue(t,gather(c,need,from));
    }
    if(n==1&&v[0].t.cols>1&&t.cols>1){
        for(int q=0;q<t.cols;q++)for(int r=0;r<t.rows;r++)from[q*t.rows+r]=q<v[0].t.cols&&r<v[0].t.rows?v[0].reg+q*v[0].t.rows+r:kf(c,q==r);
        return rvalue(t,gather(c,need,from));
    }
    for(int i=0;i<n;i++){
        int k=v[i].t.cols*v[i].t.rows;if(have>=need)bad(c,"too many arguments");
        int r=convert(c,k,v[i].t.base,t.base,v[i].reg);for(int q=0;q<k&&have<need;q++)from[have++]=r+q;
    }
    if(have<need)bad(c,"not enough data provided for construction");
    return rvalue(t,gather(c,need,from));
}
static val_t arithmetic(comp_t *c,int op,val_t a,val_t b){
    int x=load(c,&a),y=load(c,&b);if(!plain(a.t)||!plain(b.t)||a.t.base!=b.t.base||a.t.base==GL_T_BOOL)bad(c,"wrong operand types - no operation '%c' exists that takes them",op);
    int base=a.t.base,n=a.t.cols*a.t.rows,m=b.t.cols*b.t.rows,flat=0;gl_type_t t=a.t;
    if(op=='*'&&(a.t.cols>1||b.t.cols>1)&&n>1&&m>1){
        int ac=a.t.cols,ar=a.t.rows,bc=b.t.cols,br=b.t.rows;if(ac==1){ac=ar;ar=1;} /* a row */
        if(ac!=br)bad(c,"wrong sizes of matrices");
        t.cols=(uint8_t)bc;t.rows=(uint8_t)ar;if(ar==1){t.cols=1;t.rows=(uint8_t)bc;}
        return rvalue(t,result(c,(gl_ins_t){.op=GL_MATMUL,.n=(uint8_t)(bc*ar),.a=x,.b=y,.x=bc|ar<<4|ac<<8}));
    }
    if(n==1&&m>1){flat=1;t=b.t;n=m;}else if(m==1&&n>1)flat=2;else if(a.t.cols!=b.t.cols||a.t.rows!=b.t.rows)bad(c,"wrong operand types - different sizes");
    int f=base==GL_T_FLOAT,u=base==GL_T_UINT,q;
    switch(op){
    case '+':q=f?GL_ADD:GL_IADD;break;case '-':q=f?GL_SUB:GL_ISUB;break;case '*':q=f?GL_MUL:GL_IMUL;break;case '/':q=f?GL_DIV:u?GL_UDIV:GL_IDIV;break;
    default:if(f)bad(c,"wrong operand types");q=op=='%'?(u?GL_UMOD:GL_IMOD):op=='&'?GL_AND:op=='|'?GL_OR:GL_XOR;
    }
    if(q==GL_ADD&&!c->mute&&c->s->count&&c->sealed!=c->s->count){ /* a*b+c */
        gl_ins_t *l=&c->s->code[c->s->count-1];int left=l->d==x&&!(x&K),right=l->d==y&&!(y&K);
        if(l->op==GL_MUL&&l->n==n&&left!=right&&!(left&&flat&1)&&!(right&&flat&2)){l->op=GL_MAD;l->c=left?y:x;if(left?flat&2:flat&1)l->flat|=4;return rvalue(t,l->d);}
    }
    return rvalue(t,op2(c,q,n,x,y,flat));
}
static val_t equal(comp_t *c,val_t a,val_t b,int not){
    if(!same_type(a.t,b.t))bad(c,"wrong operand types of ==");
    int n=gl_type_size(a.t),x=load(c,&a),y=load(c,&b),r=-1;
    for(int at=0;at<n;at+=200){int k=n-at>200?200:n-at,q=op2(c,a.t.base==GL_T_FLOAT||a.t.base==GL_T_STRUCT?GL_EQ:GL_IEQ,k,x+at,y+at,0);q=k>1?op1(c,GL_ALL,k,q):q;r=r<0?q:op2(c,GL_AND,1,r,q,0);}
    return rvalue(BOOL,not?op1(c,GL_NOT,1,r):r);
}
static val_t less(comp_t *c,val_t a,val_t b,int or){
    if(!scalar(a.t)||!scalar(b.t)||a.t.base!=b.t.base||a.t.base==GL_T_BOOL)bad(c,"wrong operand types of a comparison");
    int f=a.t.base==GL_T_FLOAT,u=a.t.base==GL_T_UINT,x=load(c,&a),y=load(c,&b);return rvalue(BOOL,op2(c,or?(f?GL_LE:u?GL_ULE:GL_ILE):(f?GL_LT:u?GL_ULT:GL_ILT),1,x,y,0));
}
static val_t element(comp_t *c,val_t v,val_t i){
    if(!scalar(i.t)||!whole(i.t))bad(c,"an index must be an integer");
    gl_type_t t=v.t;int count,size;
    if(t.array>=0){count=t.array;t.array=t.more;t.more=-1;}else if(!plain(t)||t.cols*t.rows==1)bad(c,"this can't be indexed");else if(t.cols>1){count=t.cols;t.cols=1;}else{count=t.rows;t.rows=1;}
    size=gl_type_size(t);int r=load(c,&i);
    if(v.swn){if(r&K&&known(c,r,0)<v.swn){v.sw[0]=v.sw[known(c,r,0)];v.swn=1;v.t=t;return v;}load(c,&v);}
    v.t=t;
    if(r&K){int k=(int)known(c,r,0);if(k<0||k>=count)bad(c,"index out of range");v.reg+=k*size;return v;}
    if(v.reg&K){int d=alloc(c,count*size);copy(c,d,v.reg,count*size,0);v.reg=d;} /* the code looks for it among the others */
    if(size>1)r=op2(c,GL_IMUL,1,r,ki(c,size),0);
    v.dyn=v.dyn>=0?op2(c,GL_IADD,1,v.dyn,r,0):r;v.dynmax+=(count-1)*size;return v;
}
static val_t member(comp_t *c,val_t v){
    const gl_token_t *t=tok(c);if(t->type!=TK_NAME)bad(c,"a name of a member expected");
    if(v.t.array>=0){if(!is(t,"length"))bad(c,"no such member");int n=v.t.array;c->at++;want(c,'(');want(c,')');return rvalue(INT,ki(c,n));}
    if(v.t.base==GL_T_STRUCT){
        for(int i=0;i<v.t.s->count;i++){const gl_field_t *f=&v.t.s->fields[i];if(is(t,f->name)){v.t=f->type;v.reg+=f->at;c->at++;return v;}}
        bad(c,"no such field in structure");
    }
    if(!plain(v.t)||v.t.cols>1||v.t.rows<2)bad(c,"field selection requires a structure or a vector");
    static const char *const sets[]={"xyzw","rgba","stpq"};uint8_t sw[4];int set=-1,n=(int)t->n;if(n>4)bad(c,"invalid swizzle");
    for(int k=0;k<n;k++){int at=-1;for(int q=0;q<3&&at<0;q++){const char *p=strchr(sets[q],t->s[k]);if(p&&(set<0||set==q)){at=(int)(p-sets[q]);set=q;}}if(at<0||at>=v.t.rows)bad(c,"vector field selection out of range");sw[k]=(uint8_t)at;}
    c->at++;if(v.swn)for(int k=0;k<n;k++)sw[k]=v.sw[sw[k]];
    int row=1;for(int k=1;k<n;k++)if(sw[k]!=sw[0]+k)row=0;
    v.t.rows=(uint8_t)n;if(row){v.reg+=sw[0];v.swn=0;}else{v.swn=(uint8_t)n;memcpy(v.sw,sw,4);}
    return v;
}
#include "builtin.h"
static void statement(comp_t *c,int scope);
static gl_var_t *face_of(comp_t *c,const sym_t *s);
static val_t call(comp_t *c,const gl_token_t *name){
    val_t v[64];int n=0;if(!take(c,')')){if(is(tok(c),"void")&&c->t.v[c->at+1].op==')')c->at+=2;else{do{if(n==64)bad(c,"too many arguments");v[n++]=assignment(c);}while(take(c,','));want(c,')');}}
    func_t *f=NULL;int named=0;
    for(func_t *q=c->functions;q;q=q->next)if(q->n==name->n&&!memcmp(q->name,name->s,name->n)){named=1;if(q->count!=n)continue;int fits=1;for(int i=0;i<n;i++)if(!same_type(q->params[i].type,v[i].t))fits=0;if(fits&&(!f||(q->body&&!f->body)))f=q;}
    if(!f){val_t r;if(!named&&builtin(c,name,v,n,&r))return r;c->at-=1;bad(c,"no matching overloaded function '%.*s' found",(int)name->n,name->s);}
    int size=gl_type_size(f->type);c->effects++;
    for(int i=0;i<n;i++)if(f->params[i].out&&(!v[i].var||v[i].var->fixed))bad(c,"an l-value is required for the out argument %d",i+1);
    if(c->mute){for(int i=0;i<n;i++)if(!f->params[i].out&&v[i].t.base!=GL_T_SAMPLER)load(c,&v[i]);return rvalue(f->type,alloc(c,size));}
    if(f->busy)bad(c,"recursive call of '%.*s'",(int)f->n,f->name);
    if(!f->body)bad(c,"function '%.*s' has no body",(int)f->n,f->name);
    if(c->call_depth>60)bad(c,"calls go too deep");
    int ret=alloc(c,size),reg[64];
    for(int i=0;i<n;i++){
        const param_t *p=&f->params[i];int k=gl_type_size(p->type);if(p->in){val_t q=v[i];reg[i]=load(c,&q);if(p->out||(p->written&&!p->fixed)){int d=alloc(c,k);copy(c,d,reg[i],k,0);reg[i]=d;}}else reg[i]=alloc(c,k);
    }
    sym_t *keep=c->syms;size_t back=c->at;gl_type_t type=c->result;int kreg=c->result_reg,level=c->call_level,kk=c->call_kills,loops=c->loops,switches=c->switches;func_t *now=c->now;
    c->syms=f->scope;c->result=f->type;c->result_reg=ret;c->now=f;c->loops=c->switches=0;f->busy=1;c->call_depth++;
    size_t start=c->s->count;put(c,(gl_ins_t){.op=GL_CALL});int kills=c->kills;
    for(int i=0;i<n;i++){sym_t *s=declare(c,IS_VAR,f->params[i].name,f->params[i].n,f->params[i].type,reg[i]);s->fixed=(uint8_t)(f->params[i].fixed||f->params[i].type.base==GL_T_SAMPLER);}
    c->call_level=c->depth;c->call_kills=c->kills;c->at=f->body;statement(c,0);
    if(kills==c->kills){if(c->s->count>start)c->s->code[start].op=GL_NOP;}else{put(c,(gl_ins_t){.op=GL_CALLED});} /* nobody left early */
    c->kills=kills;c->call_depth--;f->busy=0;c->syms=keep;c->at=back;c->result=type;c->result_reg=kreg;c->call_level=level;c->call_kills=kk;c->now=now;c->loops=loops;c->switches=switches;
    for(int i=0;i<n;i++)if(f->params[i].out)assign(c,&v[i],reg[i]);
    return rvalue(f->type,ret);
}
static val_t primary(comp_t *c){
    const gl_token_t *t=tok(c);
    if(t->type==TK_INT){c->at++;return rvalue(INT,ki(c,(int)t->v.u));}
    if(t->type==TK_UINT){if(c->t.version<300)bad(c,"unsigned integers need GLSL ES 3.00");c->at++;return rvalue(UINT,ki(c,(int)t->v.u));}
    if(t->type==TK_FLOAT){c->at++;return rvalue(FLOAT,kf(c,(float)t->v.f));}
    if(take(c,'(')){val_t v=expression(c);want(c,')');v.var=v.var;return v;}
    if(is(t,"true")||is(t,"false")){c->at++;return rvalue(BOOL,ki(c,t->n==4?-1:0));}
    if(t->type!=TK_NAME)bad(c,"syntax error");
    sym_t *s=find(c,t);
    if(!s||s->kind==IS_TYPE){
        gl_type_t k;if(type_of(c,&k)){
            arrays(c,&k);want(c,'(');val_t v[256];int n=0;if(!take(c,')')){do{if(n==256)bad(c,"too many arguments");v[n++]=assignment(c);}while(take(c,','));want(c,')');}
            return construct(c,k,v,n);
        }
    }
    if(c->t.v[c->at+1].op=='('){c->at+=2;return call(c,t);}
    if(!s)bad(c,"undeclared identifier");
    c->at++;
    if(s->member_count){ /* block.member, block[1].member */
        int part=0;if(s->type.array>=0){want(c,'[');val_t i=expression(c);want(c,']');if(!whole(i.t)||!(load(c,&i)&K))bad(c,"a block has to be indexed with a constant");part=(int)known(c,i.reg,0);if(part<0||part>=s->type.array)bad(c,"index out of range");}
        want(c,'.');for(int i=0;i<s->member_count;i++){gl_var_t *u=&c->s->uniforms[s->members+part*s->member_count+i];const char *d=strrchr(u->name,'.');if(is(tok(c),d?d+1:u->name)){c->at++;if(!c->mute)u->used=1;val_t v=rvalue(u->type,u->reg);v.var=s;return v;}}
        bad(c,"no such member of the block");
    }
    if(s->built){if(s->reg<0){s->reg=alloc(c,0);} if(!c->mute)*s->built=s->reg;}
    if(s->members<0&&!c->mute){gl_var_t *u=face_of(c,s);if(u)u->used=1;}
    val_t v=rvalue(s->type,s->reg);v.var=s;return v;
}
static val_t postfix(comp_t *c){
    val_t v=primary(c);
    for(;;){
        if(take(c,'[')){val_t i=expression(c);want(c,']');v=element(c,v,i);}
        else if(take(c,'.'))v=member(c,v);
        else if(at_op(c,OP2('+','+'))||at_op(c,OP2('-','-'))){
            int up=tok(c)->op==OP2('+','+');c->at++;if(!plain(v.t)||v.t.base==GL_T_BOOL)bad(c,"wrong operand type");
            val_t old=v;int n=gl_type_size(v.t),r=load(c,&old),k=alloc(c,n);copy(c,k,r,n,0);int f=v.t.base==GL_T_FLOAT;
            assign(c,&v,op2(c,f?up?GL_ADD:GL_SUB:up?GL_IADD:GL_ISUB,n,k,f?kf(c,1):ki(c,1),2));v=rvalue(v.t,k);
        }else return v;
    }
}
static val_t unary(comp_t *c){
    int op=tok(c)->type==TK_OP?tok(c)->op:0;
    if(op==OP2('+','+')||op==OP2('-','-')){
        c->at++;val_t v=unary(c),k=v;if(!plain(v.t)||v.t.base==GL_T_BOOL)bad(c,"wrong operand type");
        int f=v.t.base==GL_T_FLOAT,up=op==OP2('+','+'),n=gl_type_size(v.t);int r=op2(c,f?up?GL_ADD:GL_SUB:up?GL_IADD:GL_ISUB,n,load(c,&k),f?kf(c,1):ki(c,1),2);assign(c,&v,r);load(c,&v);return v;
    }
    if(op=='+'||op=='-'){c->at++;val_t v=unary(c);if(!plain(v.t)||v.t.base==GL_T_BOOL)bad(c,"wrong operand type");if(op=='+'){load(c,&v);return v;}int n=gl_type_size(v.t);return rvalue(v.t,op1(c,v.t.base==GL_T_FLOAT?GL_NEG:GL_INEG,n,load(c,&v)));}
    if(op=='!'){c->at++;val_t v=unary(c);if(v.t.base!=GL_T_BOOL||!scalar(v.t))bad(c,"wrong operand type of !");return rvalue(BOOL,op1(c,GL_NOT,1,load(c,&v)));}
    if(op=='~'){c->at++;val_t v=unary(c);if(!plain(v.t)||!whole(v.t))bad(c,"wrong operand type of ~");int n=gl_type_size(v.t);return rvalue(v.t,op1(c,GL_NOT,n,load(c,&v)));}
    return postfix(c);
}
static int level_of(int op){
    switch(op){case '*':case '/':case '%':return 10;case '+':case '-':return 9;case OP2('<','<'):case OP2('>','>'):return 8;case '<':case '>':case OP2('<','='):case OP2('>','='):return 7;case OP2('=','='):case OP2('!','='):return 6;
    case '&':return 5;case '^':return 4;case '|':return 3;case OP2('&','&'):return 2;case OP2('^','^'):return 1;case OP2('|','|'):return 0;default:return -1;}
}
static void branch(comp_t *c,int reg,size_t *at){*at=c->s->count;put(c,(gl_ins_t){.op=GL_IF,.a=reg});c->depth++;}
static void other(comp_t *c,size_t *at){if(!c->mute)c->s->code[*at].x=(int)c->s->count;*at=c->s->count;put(c,(gl_ins_t){.op=GL_ELSE});}
static void joined(comp_t *c,size_t at){if(!c->mute)c->s->code[at].x=(int)c->s->count;put(c,(gl_ins_t){.op=GL_END});c->depth--;}
static val_t binary(comp_t *c,int min){
    val_t a=unary(c);
    for(;;){
        int op=tok(c)->type==TK_OP?tok(c)->op:0,p=op?level_of(op):-1;if(p<0||p<min)return a;
        c->at++;
        if(op==OP2('&','&')||op==OP2('|','|')){
            if(a.t.base!=GL_T_BOOL||!scalar(a.t))bad(c,"wrong operand types");
            int or=op==OP2('|','|'),x=load(c,&a),top=c->top,effects=c->effects;size_t at=c->at,code=c->s->count;val_t b=binary(c,p+1);if(b.t.base!=GL_T_BOOL||!scalar(b.t))bad(c,"wrong operand types");
            if(effects==c->effects||c->mute){a=rvalue(BOOL,op2(c,or?GL_OR:GL_AND,1,x,load(c,&b),0));continue;}
            /* the right side does something: only where the left one lets it */
            c->at=at;c->s->count=code;c->top=top;int r=alloc(c,1);copy(c,r,x,1,0);size_t to;branch(c,or?op1(c,GL_NOT,1,r):r,&to);b=binary(c,p+1);copy(c,r,load(c,&b),1,1);joined(c,to);a=rvalue(BOOL,r);continue;
        }
        val_t b=binary(c,p+1);
        switch(op){
        case OP2('^','^'):if(a.t.base!=GL_T_BOOL||b.t.base!=GL_T_BOOL)bad(c,"wrong operand types");a=rvalue(BOOL,op2(c,GL_XOR,1,load(c,&a),load(c,&b),0));break;
        case OP2('=','='):case OP2('!','='):a=equal(c,a,b,op==OP2('!','='));break;
        case '<':a=less(c,a,b,0);break;case '>':a=less(c,b,a,0);break;case OP2('<','='):a=less(c,a,b,1);break;case OP2('>','='):a=less(c,b,a,1);break;
        case OP2('<','<'):case OP2('>','>'):{
            if(!plain(a.t)||!plain(b.t)||!whole(a.t)||!whole(b.t))bad(c,"wrong operand types of a shift");
            int n=gl_type_size(a.t),x=load(c,&a),y=load(c,&b);a=rvalue(a.t,op2(c,op==OP2('<','<')?GL_SHL:a.t.base==GL_T_UINT?GL_USHR:GL_SHR,n,x,y,gl_type_size(b.t)==1&&n>1?2:0));break;}
        default:a=arithmetic(c,op,a,b);
        }
    }
}
static val_t choice(comp_t *c){
    val_t k=binary(c,0);if(!take(c,'?'))return k;
    if(k.t.base!=GL_T_BOOL||!scalar(k.t))bad(c,"boolean expression expected");
    int q=load(c,&k),top=c->top,effects=c->effects;size_t at=c->at,code=c->s->count;
    val_t a=expression(c);want(c,':');int x=load(c,&a);val_t b=assignment(c);int y=load(c,&b),n=gl_type_size(a.t);if(!same_type(a.t,b.t))bad(c,"wrong operand types of ?:");
    if(a.t.base==GL_T_SAMPLER)bad(c,"samplers can't be chosen");
    if(effects==c->effects||c->mute){if(q&K)return known(c,q,0)?a:b;int d=-1;for(int i=0;i<n;i+=200){int k_=n-i>200?200:n-i,r=op3(c,GL_SELECT,k_,x+i,y+i,q,4);if(!i)d=r;}return rvalue(a.t,d);}
    c->at=at;c->s->count=code;c->top=top;int r=alloc(c,n);size_t to;
    branch(c,q,&to);a=expression(c);want(c,':');copy(c,r,load(c,&a),n,1);other(c,&to);b=assignment(c);copy(c,r,load(c,&b),n,1);joined(c,to);return rvalue(a.t,r);
}
static val_t assignment(comp_t *c){
    val_t a=choice(c);int op=tok(c)->type==TK_OP?tok(c)->op:0,how=0;
    if(op=='=')how='=';else if(op>>8=='='&&strchr("+-*/%&|^",op&255)&&(op&255))how=op&255;else if(op==OP3('<','<','='))how=OP2('<','<');else if(op==OP3('>','>','='))how=OP2('>','>');
    if(!how)return a;
    c->at++;val_t b=assignment(c);if(!a.var)bad(c,"l-value required");
    if(how!='='){
        if(how>255){int n=gl_type_size(a.t);if(!plain(a.t)||!plain(b.t)||!whole(a.t)||!whole(b.t))bad(c,"wrong operand types");val_t o=a;int x=load(c,&o),y=load(c,&b);b=rvalue(a.t,op2(c,how==OP2('<','<')?GL_SHL:a.t.base==GL_T_UINT?GL_USHR:GL_SHR,n,x,y,gl_type_size(b.t)==1&&n>1?2:0));}
        else b=arithmetic(c,how,a,b);
    }
    if(!same_type(a.t,b.t))bad(c,"cannot convert the value to the type of the variable");
    if(a.t.base==GL_T_SAMPLER||(a.t.array>=0&&c->t.version<300))bad(c,"this can't be assigned");
    int from=load(c,&b);assign(c,&a,from);load(c,&a);return a;
}
static val_t expression(comp_t *c){val_t v=assignment(c);while(take(c,','))v=assignment(c);return v;}
/* ---- statements ---- */
static int condition(comp_t *c){val_t v=expression(c);if(v.t.base!=GL_T_BOOL||!scalar(v.t))bad(c,"boolean expression expected");return load(c,&v);}
static int variables(comp_t *c){ /* 0: this is not a declaration */
    size_t at=c->at;int fixed=word(c,"const");precision(c);gl_type_t t;
    if(!type_of(c,&t)){c->at=at;if(fixed)bad(c,"a type expected");return 0;}
    if(!fixed&&!at_op(c,'[')&&tok(c)->type!=TK_NAME&&!at_op(c,';')){c->at=at;return 0;} /* a constructor */
    if(at_op(c,'[')){size_t k=c->at;while(c->t.v[k].type!=TK_END&&c->t.v[k].op!=']')k++;while(c->t.v[k+1].op=='[')while(c->t.v[k].type!=TK_END&&c->t.v[++k].op!=']');if(c->t.v[k+1].op=='('){c->at=at;return 0;}arrays(c,&t);}
    if(take(c,';'))return 1;
    do{
        const gl_token_t *n=tok(c);if(n->type!=TK_NAME)bad(c,"syntax error");
        gl_type_t q=t;c->at++;arrays(c,&q);if(q.base==GL_T_VOID||q.base==GL_T_SAMPLER)bad(c,"illegal use of type '%s'",q.base==GL_T_VOID?"void":"sampler");
        int size=gl_type_size(q),top=c->top,reg=q.array==0?0:alloc(c,size),end=c->top;
        if(take(c,'=')){
            val_t v=assignment(c);if(q.array==0&&v.t.array>0){q.array=v.t.array;size=gl_type_size(q);}
            if(!same_type(v.t,q))bad(c,"cannot convert the value to the type of '%.*s'",(int)n->n,n->s);
            int from=load(c,&v);if(fixed&&from&K){c->top=top;declare(c,IS_VAR,n->s,n->n,q,from)->fixed=1;continue;}
            if(!reg&&!end){reg=alloc(c,size);end=c->top;}else if(t.array==0||q.array>0){if(end==top){reg=alloc(c,size);end=c->top;}}
            sym_t *s=declare(c,IS_VAR,n->s,n->n,q,reg);val_t to=rvalue(q,reg);to.var=s;int effects=c->effects;assign(c,&to,from);c->effects=effects;s->fixed=(uint8_t)fixed;
        }else{if(fixed)bad(c,"constants must be initialized");if(q.array==0)bad(c,"the size of an array is missing");declare(c,IS_VAR,n->s,n->n,q,reg);if(c->depth||c->call_depth)for(int i=0;i<size;i+=200){int k=size-i>200?200:size-i;for(int w=0;w<k;w++)put(c,(gl_ins_t){.op=GL_MOV,.n=1,.d=reg+i+w,.a=ki(c,0)});}}
        c->top=end;
    }while(take(c,','));
    want(c,';');return 1;
}
static void loop(comp_t *c,int kind){ /* 'f', 'w' or 'd' */
    sym_t *syms=c->syms;int top=c->top,loops=c->loops,switches=c->switches,kills=c->kills;size_t cond=0,step=0,out=0,start;
    c->loops++;c->switches=0;if(kind!='d')want(c,'(');
    if(kind=='f'){if(!take(c,';')&&!variables(c)){int k=c->top;expression(c);c->top=k;want(c,';');}}
    put(c,(gl_ins_t){.op=GL_LOOP});start=c->s->count;c->depth++;
    if(kind=='d')cond=0;
    else{
        cond=c->at;int mark=c->top;
        if(!(kind=='f'&&at_op(c,';'))){
            gl_type_t t;size_t k=c->at;if(type_of(c,&t)&&tok(c)->type==TK_NAME){ /* for(;bool x=...;) */
                const gl_token_t *n=tok(c);c->at++;int reg=alloc(c,gl_type_size(t));mark=c->top;want(c,'=');val_t v=assignment(c),to=rvalue(t,reg);to.var=declare(c,IS_VAR,n->s,n->n,t,reg);if(!same_type(t,v.t)||t.base!=GL_T_BOOL)bad(c,"boolean expression expected");assign(c,&to,load(c,&v));out=c->s->count;put(c,(gl_ins_t){.op=GL_BREAKIF,.a=reg});
            }else{c->at=k;int r=condition(c);out=c->s->count;put(c,(gl_ins_t){.op=GL_BREAKIF,.a=r});}
        }else out=(size_t)-1;
        c->top=mark;
        if(kind=='f'){want(c,';');step=c->at;c->mute++;if(!at_op(c,')'))expression(c);c->mute--;c->top=mark;}
        want(c,')');
    }
    statement(c,1);size_t end=c->at;put(c,(gl_ins_t){.op=GL_NEXT});int mark=c->top;
    if(kind=='f'){c->at=step;if(!at_op(c,')'))expression(c);c->at=end;c->top=mark;}
    if(kind=='d'){if(!word(c,"while"))bad(c,"'while' expected");want(c,'(');int r=condition(c);want(c,')');want(c,';');out=c->s->count;put(c,(gl_ins_t){.op=GL_BREAKIF,.a=r});}
    if(!c->mute&&out!=(size_t)-1)c->s->code[out].x=(int)c->s->count;
    put(c,(gl_ins_t){.op=GL_AGAIN,.x=(int)start});c->depth--;(void)cond;
    /* who left by return stays away, who left by break is back */
    c->loops=loops;c->switches=switches;c->syms=syms;c->top=top;c->kills=(c->kills>>20<<20)|(kills&0xfffff);
}
static void choose(comp_t *c){ /* switch */
    want(c,'(');val_t v=expression(c);want(c,')');if(!scalar(v.t)||!whole(v.t))bad(c,"switch needs an integer");
    sym_t *syms=c->syms;int top0=c->top,sel=alloc(c,1),now=alloc(c,1),any=alloc(c,1),kills=c->kills,switches=c->switches;copy(c,sel,load(c,&v),1,0);copy(c,now,ki(c,0),1,0);copy(c,any,ki(c,0),1,0);
    want(c,'{');size_t body=c->at;int deep=1;
    for(size_t k=body;deep&&c->t.v[k].type!=TK_END;k++){ /* does one of them fit? */
        if(c->t.v[k].op=='{')deep++;else if(c->t.v[k].op=='}')deep--;
        else if(deep==1&&is(&c->t.v[k],"case")){c->at=k+1;val_t q=expression(c);if(!(load(c,&q)&K)||!same_type(q.t,v.t))bad(c,"case needs a constant of the same type");int r=op2(c,GL_IEQ,1,sel,q.reg,0);copy(c,any,op2(c,GL_OR,1,any,r,0),1,0);c->top=any+1;}
    }
    c->at=body;c->switches++;put(c,(gl_ins_t){.op=GL_LOOP});int open=0;size_t to=0;
    while(!take(c,'}')){
        int label=is(tok(c),"case")||is(tok(c),"default");
        if(label){
            if(open){joined(c,to);open=0;}
            int r;if(word(c,"default"))r=op1(c,GL_NOT,1,any);else{c->at++;val_t q=expression(c);r=op2(c,GL_IEQ,1,sel,load(c,&q),0);}
            want(c,':');copy(c,now,op2(c,GL_OR,1,now,r,0),1,0);continue;
        }
        if(tok(c)->type==TK_END)bad(c,"syntax error");
        if(!open){branch(c,now,&to);open=1;}
        statement(c,1);
    }
    if(open)joined(c,to);
    put(c,(gl_ins_t){.op=GL_AGAIN,.x=-1});c->switches=switches;c->syms=syms;c->top=top0;c->kills=(c->kills>>20<<20)|(kills&0xfffff);
}
static void statement(comp_t *c,int scope){
    int top=c->top;
    if(at_op(c,'{')){
        sym_t *syms=c->syms;c->at++;while(!take(c,'}')){if(tok(c)->type==TK_END)bad(c,"syntax error");statement(c,0);}
        c->syms=syms;c->top=top;return;
    }
    sym_t *syms=c->syms;
    if(take(c,';'))return;
    if(word(c,"if")){
        want(c,'(');int r=condition(c);want(c,')');
        if(r&K){ /* known now: only one of them stays */
            int yes=known(c,r,0)!=0;if(!yes)c->mute++;
            statement(c,1);if(!yes)c->mute--;
            if(word(c,"else")){if(yes)c->mute++;int k=c->kills;statement(c,1);if(yes){c->mute--;c->kills=k;}}
        }else{size_t at;branch(c,r,&at);c->top=top;statement(c,1);if(word(c,"else")){other(c,&at);statement(c,1);}joined(c,at);}
        c->top=top;c->syms=syms;return;
    }
    if(word(c,"for")){loop(c,'f');return;}
    if(word(c,"while")){loop(c,'w');return;}
    if(word(c,"do")){loop(c,'d');return;}
    if(c->t.version>=300&&word(c,"switch")){choose(c);return;}
    if(word(c,"break")){if(!c->loops&&!c->switches)bad(c,"break outside of a loop");want(c,';');put(c,(gl_ins_t){.op=GL_BREAK});if(!c->mute)c->kills++;return;}
    if(word(c,"continue")){if(!c->loops)bad(c,"continue outside of a loop");want(c,';');put(c,(gl_ins_t){.op=GL_CONTINUE,.x=c->switches});if(!c->mute)c->kills++;return;}
    if(word(c,"discard")){if(!c->s->fragment)bad(c,"discard is for fragment shaders");want(c,';');put(c,(gl_ins_t){.op=GL_DISCARD});if(!c->mute)c->s->discards=1;return;}
    if(word(c,"return")){
        if(!take(c,';')){
            val_t v=expression(c);want(c,';');if(!same_type(v.t,c->result))bad(c,"the function returns another type");
            int from=load(c,&v),n=gl_type_size(v.t),sure=c->depth==c->call_level&&c->kills==c->call_kills;sym_t s={.depth=c->call_level,.kills=c->call_kills,.reg=c->result_reg,.type=v.t};if(n){val_t to=rvalue(v.t,c->result_reg);to.var=&s;assign(c,&to,from);}
            (void)sure;
        }else if(c->result.base!=GL_T_VOID)bad(c,"the function has to return a value");
        c->top=top;int last=c->depth==c->call_level&&c->kills==c->call_kills&&at_op(c,'}');if(!last&&!c->mute){put(c,(gl_ins_t){.op=GL_RETURN});c->kills+=1<<20;}
        return;
    }
    if(variables(c)){if(scope)c->top=top;return;}
    expression(c);want(c,';');c->top=top;c->syms=syms;
}
/* ---- the outside ---- */
#define PUSH(v,n,x) do{if(((n)&(n-1))==0||!(n)){void *q_=realloc(v,(size_t)((n)?(n)*2:1)*sizeof(*v));if(!q_)bad(c,"out of memory");v=q_;}v[(n)++]=(x);}while(0)
static sym_t *built(comp_t *c,const char *name,gl_type_t t,int *reg,int fixed){sym_t *s=declare(c,IS_VAR,name,(uint32_t)strlen(name),t,alloc(c,gl_type_size(t)));s->fixed=(uint8_t)fixed;s->built=reg;return s;}
static void built_ins(comp_t *c){
    gl_shader_t *s=c->s;gl_type_t v4=vec(GL_T_FLOAT,4);
    static const struct { const char *name; int value; } limits[]={{"gl_MaxVertexAttribs",16},{"gl_MaxVertexUniformVectors",1024},{"gl_MaxVaryingVectors",30},{"gl_MaxVertexTextureImageUnits",16},{"gl_MaxCombinedTextureImageUnits",32},{"gl_MaxTextureImageUnits",16},{"gl_MaxFragmentUniformVectors",1024},{"gl_MaxVertexOutputVectors",30},{"gl_MaxFragmentInputVectors",30},{"gl_MinProgramTexelOffset",-8},{"gl_MaxProgramTexelOffset",7}};
    for(size_t i=0;i<sizeof(limits)/sizeof(*limits);i++)declare(c,IS_VAR,limits[i].name,(uint32_t)strlen(limits[i].name),INT,ki(c,limits[i].value))->fixed=1;
    declare(c,IS_VAR,"gl_MaxDrawBuffers",17,INT,ki(c,c->max_outputs))->fixed=1;
    gl_field_t *f=WEB_NEW_N(c->a,gl_field_t,3);gl_struct_t *r=WEB_NEW(c->a,gl_struct_t);if(!f||!r)bad(c,"out of memory");
    f[0]=(gl_field_t){"near",FLOAT,0};f[1]=(gl_field_t){"far",FLOAT,1};f[2]=(gl_field_t){"diff",FLOAT,2};*r=(gl_struct_t){"gl_DepthRangeParameters",f,3,3};
    gl_type_t range={GL_T_STRUCT,1,1,0,-1,-1,r};PUSH(s->uniforms,s->uniform_count,((gl_var_t){.name="gl_DepthRange",.type=range,.reg=alloc(c,3),.location=-1,.block=-1}));sym_t *d=declare(c,IS_VAR,"gl_DepthRange",13,range,s->uniforms[0].reg);d->fixed=1;
    s->position=s->point_size=s->vertex_id=s->instance_id=s->coord=s->facing=s->point=s->color=s->depth=-1;
    if(!s->fragment){
        built(c,"gl_Position",v4,&s->position,0);built(c,"gl_PointSize",FLOAT,&s->point_size,0);
        if(c->t.version>=300){built(c,"gl_VertexID",INT,&s->vertex_id,1);built(c,"gl_InstanceID",INT,&s->instance_id,1);}
    }else{
        built(c,"gl_FragCoord",v4,&s->coord,1);built(c,"gl_FrontFacing",BOOL,&s->facing,1);built(c,"gl_PointCoord",vec(GL_T_FLOAT,2),&s->point,1);
        if(c->t.version<300){gl_type_t all=v4;all.array=c->max_outputs;sym_t *q=built(c,"gl_FragData",all,&s->color,0);built(c,"gl_FragColor",v4,&s->color,0)->reg=q->reg;s->colors=c->max_outputs;if(c->t.extensions&GL_X_DEPTH)built(c,"gl_FragDepthEXT",FLOAT,&s->depth,0);}
        else built(c,"gl_FragDepth",FLOAT,&s->depth,0);
    }
}
static int usable_in(const comp_t *c,const param_t *p,size_t at){ /* is the parameter written in the body? */
    int deep=0;const gl_token_t *v=c->t.v;
    do{
        const gl_token_t *t=&v[at];if(t->op=='{')deep++;else if(t->op=='}')deep--;else if(t->type==TK_END)break;
        if(t->type==TK_NAME&&t->n==p->n&&!memcmp(t->s,p->name,p->n)&&v[at-1].op!='.'){
            int before=v[at-1].op;size_t k=at+1;if(before==OP2('+','+')||before==OP2('-','-'))return 1;
            if((before=='('||before==',')&&(v[k].op==','||v[k].op==')'))return 1; /* perhaps to an out parameter */
            for(;;){if(v[k].op=='.'){k+=2;continue;}if(v[k].op=='['){int q=0;do{if(v[k].op=='[')q++;else if(v[k].op==']')q--;k++;}while(q&&v[k].type!=TK_END);continue;}break;}
            int op=v[k].op;if(op=='='||op==OP2('+','+')||op==OP2('-','-')||op>>16=='='||(op>>8=='='&&strchr("+-*/%&|^",op&255)))return 1;
        }
        at++;
    }while(deep);
    return 0;
}
static void function(comp_t *c,gl_type_t type,const gl_token_t *name){
    func_t *f=WEB_NEW(c->a,func_t);param_t p[64];int n=0;if(!f)bad(c,"out of memory");
    *f=(func_t){.next=c->functions,.name=name->s,.n=name->n,.type=type};
    if(is(tok(c),"void")&&c->t.v[c->at+1].op==')')c->at++;
    if(!take(c,')')){
        do{
            if(n==64)bad(c,"too many parameters");
            param_t *q=&p[n++];*q=(param_t){.in=1};q->fixed=(uint8_t)word(c,"const");if(word(c,"in"));else if(word(c,"out")){q->in=0;q->out=1;}else if(word(c,"inout"))q->out=1;
            precision(c);if(!type_of(c,&q->type))bad(c,"a type of a parameter expected");
            arrays(c,&q->type);if(tok(c)->type==TK_NAME){q->name=tok(c)->s;q->n=tok(c)->n;c->at++;arrays(c,&q->type);}
        }while(take(c,','));
        want(c,')');
    }
    f->params=WEB_NEW_N(c->a,param_t,n+1);if(!f->params)bad(c,"out of memory");
    f->count=n;memcpy(f->params,p,(size_t)n*sizeof(*p));
    if(take(c,';')){c->functions=f;return;}
    if(!at_op(c,'{'))bad(c,"syntax error");
    for(func_t *q=c->functions;q;q=q->next)if(q->n==f->n&&!memcmp(q->name,f->name,f->n)&&q->count==n){int fits=1;for(int i=0;i<n;i++)if(!same_type(q->params[i].type,f->params[i].type))fits=0;if(fits){if(q->body)bad(c,"function already has a body");q->params=f->params;q->body=c->at;q->scope=c->syms;f=q;break;}}
    if(!f->body){f->body=c->at;f->scope=c->syms;c->functions=f;}
    for(int i=0;i<n;i++)f->params[i].written=(uint8_t)usable_in(c,&f->params[i],c->at);
    /* read once without code, for the errors */
    sym_t *syms=c->syms;int top=c->top,kills=c->kills;c->mute++;c->now=f;c->result=f->type;c->result_reg=alloc(c,gl_type_size(f->type));c->call_level=c->depth;c->call_kills=c->kills;
    for(int i=0;i<n;i++){sym_t *s=declare(c,IS_VAR,f->params[i].name,f->params[i].n,f->params[i].type,alloc(c,gl_type_size(f->params[i].type)));s->fixed=f->params[i].fixed;}
    statement(c,0);c->mute--;c->syms=syms;c->top=top;c->kills=kills;
}
typedef struct { int location,flat,centroid,storage,precision,std140; } qual_t; /* storage: 0 none, or GL_V_* + 1 */
static void interface(comp_t *c,const qual_t *q,gl_type_t t,const gl_token_t *n){
    gl_shader_t *s=c->s;gl_var_t v={.name=keep_name(c,n),.type=t,.reg=alloc(c,gl_type_size(t)),.location=q->location,.flat=(uint8_t)q->flat,.centroid=(uint8_t)q->centroid,.precision=(uint8_t)q->precision,.block=-1};
    if(q->storage-1==GL_V_UNIFORM)PUSH(s->uniforms,s->uniform_count,v);else if(q->storage-1==GL_V_IN)PUSH(s->ins,s->in_count,v);else PUSH(s->outs,s->out_count,v);
    sym_t *y=declare(c,IS_VAR,n->s,n->n,t,v.reg);y->fixed=q->storage-1!=GL_V_OUT;y->members=-q->storage;y->depth=0;
}
static gl_var_t *face_of(comp_t *c,const sym_t *s){ /* the lists move while they grow */
    gl_shader_t *k=c->s;int n=s->members==-1?k->uniform_count:s->members==-2?k->in_count:k->out_count;gl_var_t *v=s->members==-1?k->uniforms:s->members==-2?k->ins:k->outs;
    for(int i=0;i<n;i++)if(v[i].block<0&&strlen(v[i].name)==s->n&&!memcmp(v[i].name,s->name,s->n))return &v[i];
    return NULL;
}
static void block(comp_t *c,const gl_token_t *name){
    gl_shader_t *s=c->s;gl_var_t f[256];int n=0;want(c,'{');
    while(!take(c,'}')){
        for(;;){if(word(c,"layout")){want(c,'(');while(!take(c,')'))c->at++;}else if(!precision(c))break;}
        gl_type_t t;if(!type_of(c,&t))bad(c,"a type of a member expected");
        arrays(c,&t);do{if(n==256||tok(c)->type!=TK_NAME)bad(c,"a name expected");gl_type_t q=t;const gl_token_t *k=tok(c);c->at++;arrays(c,&q);f[n++]=(gl_var_t){.name=keep_name(c,k),.type=q,.location=-1};}while(take(c,','));
        want(c,';');
    }
    const gl_token_t *own=NULL;gl_type_t t=VOID;if(tok(c)->type==TK_NAME){own=tok(c);c->at++;arrays(c,&t);}
    want(c,';');gl_block_t b={.name=keep_name(c,name),.instance=own?keep_name(c,own):NULL,.first=s->uniform_count,.count=n,.array=t.array};int many=t.array>0?t.array:1,index=s->block_count;
    for(int k=0;k<many;k++)for(int i=0;i<n;i++){
        gl_var_t v=f[i];v.reg=alloc(c,gl_type_size(v.type));v.block=index;
        if(own){size_t z=strlen(b.name)+strlen(v.name)+2;char *w=web_arena_alloc(c->a,z);if(!w)bad(c,"out of memory");snprintf(w,z,"%s.%s",b.name,v.name);v.name=w;}
        PUSH(s->uniforms,s->uniform_count,v);
        if(!own){sym_t *y=declare(c,IS_VAR,f[i].name,(uint32_t)strlen(f[i].name),v.type,v.reg);y->fixed=1;}
    }
    PUSH(s->blocks,s->block_count,b);if(own){sym_t *y=declare(c,IS_VAR,own->s,own->n,t,0);y->fixed=1;y->members=b.first;y->member_count=n;}
}
static void outside(comp_t *c){
    int three=c->t.version>=300,frag=c->s->fragment;
    while(tok(c)->type!=TK_END){
        if(take(c,';'))continue;
        if(word(c,"precision")){if(!precision(c))bad(c,"a precision expected");gl_type_t t;if(!type_of(c,&t))bad(c,"a type expected");want(c,';');continue;}
        qual_t q={.location=-1};int fixed=0,any=0;size_t start=c->at;
        for(;;any=1){
            if(word(c,"invariant"))continue;
            if(word(c,"const")){fixed=1;continue;}
            if(word(c,"uniform")){q.storage=1;continue;}
            if(!three&&word(c,"attribute")){q.storage=2;continue;}
            if(!three&&word(c,"varying")){q.storage=frag?2:3;continue;}
            if(three&&word(c,"in")){q.storage=2;continue;}
            if(three&&word(c,"out")){q.storage=3;continue;}
            if(three&&word(c,"flat")){q.flat=1;continue;}
            if(three&&word(c,"smooth"))continue;
            if(three&&word(c,"centroid")){q.centroid=1;continue;}
            if(three&&word(c,"layout")){want(c,'(');while(!take(c,')')){if(word(c,"location")){want(c,'=');q.location=(int)tok(c)->v.u;}else if(tok(c)->type==TK_END)bad(c,"syntax error");c->at++;}continue;}
            int p=precision(c);if(p){q.precision=p;continue;}
            break;
        }
        if(any&&tok(c)->type==TK_NAME&&find(c,tok(c))&&find(c,tok(c))->kind==IS_VAR&&!q.storage){while(!take(c,';')){if(tok(c)->type==TK_END)bad(c,"syntax error");c->at++;}continue;} /* invariant gl_Position; */
        if(q.storage==1&&three&&tok(c)->type==TK_NAME&&c->t.v[c->at+1].op=='{'&&!is(tok(c),"struct")){const gl_token_t *n=tok(c);c->at++;block(c,n);continue;}
        if(any&&take(c,';'))continue;
        gl_type_t t;size_t type_at=c->at;if(!type_of(c,&t))bad(c,"syntax error");
        arrays(c,&t);
        if(take(c,';'))continue;
        const gl_token_t *n=tok(c);if(n->type!=TK_NAME)bad(c,"syntax error");
        if(c->t.v[c->at+1].op=='('){c->at+=2;function(c,t,n);continue;}
        if(q.storage){
            do{n=tok(c);if(n->type!=TK_NAME)bad(c,"a name expected");c->at++;gl_type_t k=t;arrays(c,&k);if(k.array==0)bad(c,"the size of an array is missing");if(k.base==GL_T_SAMPLER&&q.storage!=1)bad(c,"samplers must be uniform");interface(c,&q,k,n);}while(take(c,','));
            want(c,';');continue;
        }
        if(t.base==GL_T_STRUCT&&is(&c->t.v[type_at],"struct")){ /* the structure is there already */
            do{n=tok(c);c->at++;gl_type_t k=t;arrays(c,&k);int reg=alloc(c,gl_type_size(k));if(take(c,'=')){val_t v=assignment(c),to=rvalue(k,reg);to.var=declare(c,IS_VAR,n->s,n->n,k,reg);assign(c,&to,load(c,&v));to.var->fixed=(uint8_t)fixed;}else declare(c,IS_VAR,n->s,n->n,k,reg);}while(take(c,','));
            want(c,';');continue;
        }
        c->at=fixed?start:type_at;if(fixed)while(!is(tok(c),"const"))c->at++;
        if(!variables(c))bad(c,"syntax error");
    }
}
static void finish(comp_t *c){
    gl_shader_t *s=c->s;put(c,(gl_ins_t){.op=GL_STOP});
    size_t n=0;int *to=calloc(s->count+1,sizeof(*to));if(!to)bad(c,"out of memory");
    for(size_t i=0;i<s->count;i++){to[i]=(int)n;if(s->code[i].op!=GL_NOP)n++;}
    to[s->count]=(int)n;n=0;
    for(size_t i=0;i<s->count;i++){
        gl_ins_t k=s->code[i];if(k.op==GL_NOP)continue;
        if(k.a&K)k.a=c->max+(k.a&~K);
        if(k.b&K)k.b=c->max+(k.b&~K);
        if(k.c&K)k.c=c->max+(k.c&~K);
        if((k.op==GL_IF||k.op==GL_ELSE||k.op==GL_AGAIN||k.op==GL_BREAKIF)&&k.x>=0)k.x=to[k.x];
        s->code[n++]=k;
    }
    free(to);s->count=n;s->consts=(int)c->known_count;s->regs=c->max+s->consts;void *v=NULL;if(posix_memalign(&v,64,(size_t)(s->consts+1)*sizeof(gl_lane_t)))bad(c,"out of memory");
    s->values=v;
    for(int i=0;i<s->consts;i++)for(int l=0;l<GL_LANES;l++)s->values[i].u[l]=c->known[i];
}
gl_shader_t *gl_shader_compile(const char *text,int fragment,unsigned extensions,int max_outputs){
    gl_shader_t *s=calloc(1,sizeof(*s));comp_t *c=calloc(1,sizeof(*c));void *at=NULL;gl_lane_t *room=posix_memalign(&at,64,201*sizeof(*room))?NULL:at;if(!s||!c||!room){free(s);free(c);free(room);return NULL;}
    c->scratch=room;
    c->s=s;c->a=&s->arena;s->fragment=fragment;c->max_outputs=max_outputs;if(!fragment)extensions&=~(unsigned)GL_X_DERIVATIVES;
    if(!gl_lex(text,c->a,extensions,fragment,&c->t))snprintf(c->error,sizeof(c->error),"%s",c->t.error);
    else if(!setjmp(c->out)){
        s->version=c->t.version;built_ins(c);c->color=NULL;outside(c);
        func_t *f=c->functions;while(f&&!(f->n==4&&!memcmp(f->name,"main",4)&&!f->count))f=f->next;
        if(!f||!f->body)bad(c,"missing main()");
        c->syms=f->scope;c->result=VOID;c->at=f->body;c->now=f;c->call_level=c->depth;c->call_kills=c->kills;f->busy=1;put(c,(gl_ins_t){.op=GL_CALL});statement(c,0);put(c,(gl_ins_t){.op=GL_CALLED});finish(c);
    }
    if(*c->error){s->log=strdup(c->error);free(s->code);s->code=NULL;s->count=0;}
    free(room);free(c->t.v);free(c->known);free(c);return s;
}
void gl_shader_free(gl_shader_t *s){if(!s)return;free(s->log);free(s->code);free(s->values);free(s->uniforms);free(s->ins);free(s->outs);free(s->blocks);web_arena_free(&s->arena);free(s);}
