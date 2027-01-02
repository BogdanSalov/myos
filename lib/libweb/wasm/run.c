/* The interpreter of WebAssembly. Interface and the form of the code: wasm.h. */
#include "wasm.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

const char *wasm_trap_text(int t){
    static const char *const k[]={"","","unreachable","memory access out of bounds","table index is out of bounds","null function or function signature mismatch","null function or function signature mismatch","divide by zero","divide result unrepresentable","float unrepresentable in integer range","Maximum call stack size exceeded","the script was stopped"};
    return k[t];
}
int64_t wasm_memory_grow(wasm_machine_t *w,wasm_memory_t *m,uint64_t n){
    uint64_t was=m->pages,most=m->max<WASM_MOST_PAGES?m->max:WASM_MOST_PAGES;if(n>most||was>most-n)return -1;
    if(!n)return (int64_t)was;
    uint8_t *v=was?realloc(m->v,(was+n)*WASM_PAGE):calloc(n,WASM_PAGE);if(!v)return -1;
    if(was)memset(v+was*WASM_PAGE,0,n*WASM_PAGE);
    m->v=v;m->pages=was+n;w->moved(w,m);return (int64_t)was;
}
int64_t wasm_table_grow(wasm_machine_t *w,wasm_table_t *t,uint64_t n,wasm_slot_t v){
    uint64_t was=t->count,most=t->max<10000000?t->max:10000000;if(n>most||was>most-n)return -1;
    if(!n)return (int64_t)was;
    wasm_slot_t *k=realloc(t->v,(was+n)*sizeof(*k));if(!k)return -1;
    memset(k+was,0,n*sizeof(*k));t->v=k;t->count=was+n;if(v.l||t->type==WASM_EXTERN)for(uint64_t i=was;i<was+n;i++)w->table_set(w,t,i,v);
    return (int64_t)was;
}
int wasm_memory_init(wasm_instance_t *o,uint32_t i,uint32_t to,uint32_t from,uint32_t n){
    const wasm_data_t *d=&o->module->datas[i];uint64_t size=o->dropped_datas[i]?0:d->n;if((uint64_t)from+n>size||(uint64_t)to+n>o->memory->pages*WASM_PAGE)return WASM_MEMORY_BOUNDS;
    if(n)memcpy(o->memory->v+to,d->v+from,n);
    return WASM_OK;
}
int wasm_table_init(wasm_machine_t *w,wasm_instance_t *o,uint32_t t,uint32_t i,uint32_t to,uint32_t from,uint32_t n){
    const wasm_elem_t *e=&o->module->elems[i];uint64_t size=o->dropped_elems[i]?0:e->count;if((uint64_t)from+n>size||(uint64_t)to+n>o->tables[t]->count)return WASM_TABLE_BOUNDS;
    for(uint32_t k=0;k<n;k++)w->table_set(w,o->tables[t],to+k,e->funcs?(wasm_slot_t){.p=o->funcs[e->funcs[from+k]]}:wasm_eval(w,o,e->exprs[from+k]));
    return WASM_OK;
}
static uint64_t leb(const uint8_t **p,int sign){uint64_t v=0;int i=0;uint8_t b;do{b=*(*p)++;if(i<64)v|=(uint64_t)(b&127)<<i;i+=7;}while(b&128);if(sign&&i<64&&(b&64))v|=~(uint64_t)0<<i;return v;}
wasm_slot_t wasm_eval(wasm_machine_t *w,wasm_instance_t *o,wasm_expr_t x){
    wasm_slot_t s[64];int n=0;const uint8_t *p=x.at;
    for(;;){
        uint8_t op=*p++;wasm_slot_t v={.l=0};
        switch(op){
        case 0x41:case 0x42:v.l=leb(&p,1);break;case 0x43:memcpy(&v.f,p,4);p+=4;break;case 0x44:memcpy(&v.d,p,8);p+=8;break;
        case 0x23:{wasm_global_t *g=o->globals[leb(&p,0)];if(g->type==WASM_EXTERN||g->type==WASM_FUNC)w->global_get(w,g,&v);else v=g->v;break;}
        case 0xd0:p++;break;case 0xd2:v.p=o->funcs[leb(&p,0)];break;
        case 0x6a:n--;s[n-1].i+=s[n].i;continue;case 0x6b:n--;s[n-1].i-=s[n].i;continue;case 0x6c:n--;s[n-1].i*=s[n].i;continue;
        case 0x7c:n--;s[n-1].l+=s[n].l;continue;case 0x7d:n--;s[n-1].l-=s[n].l;continue;case 0x7e:n--;s[n-1].l*=s[n].l;continue;
        default:return s[0];
        }
        s[n++]=v;
    }
}
#define NAN_OR(a,b,x) ((a)!=(a)||(b)!=(b)?(a)+(b):(x))
static float min32(float a,float b){return NAN_OR(a,b,a==b?(signbit(a)?a:b):a<b?a:b);}
static float max32(float a,float b){return NAN_OR(a,b,a==b?(signbit(a)?b:a):a>b?a:b);}
static double min64(double a,double b){return NAN_OR(a,b,a==b?(signbit(a)?a:b):a<b?a:b);}
static double max64(double a,double b){return NAN_OR(a,b,a==b?(signbit(a)?b:a):a>b?a:b);}
typedef struct { const int32_t *pc; wasm_slot_t *f; wasm_instance_t *o; } frame_t;
int wasm_run(wasm_machine_t *w,wasm_func_t *fn,wasm_slot_t *f){
    static const void *const go[OP_COUNT]={
#define L(x) [x]=&&l_##x
#define O(x) [x]=&&n_##x
#define OK_(x) [x]=&&n_##x,[x|OP_K]=&&k_##x
#define OJ(x) [x]=&&n_##x,[x|OP_K]=&&k_##x,[x|OP_JUMP]=&&j_##x,[x|OP_JUMP|OP_K]=&&q_##x
        L(OP_TRAP),L(OP_CONST32),L(OP_CONST64),L(OP_COPY),L(OP_GO),L(OP_GO_IF),L(OP_GO_NOT),L(OP_TABLE),L(OP_RETURN),L(OP_RETURN1),L(OP_RETURNS),L(OP_CALL),L(OP_CALL_REF),L(OP_TAIL),L(OP_TAIL_REF),L(OP_SELECT),
        L(OP_GLOBAL_GET),L(OP_GLOBAL_SET),L(OP_GLOBAL_GET_REF),L(OP_GLOBAL_SET_REF),L(OP_TABLE_GET),L(OP_TABLE_SET),L(OP_TABLE_SIZE),L(OP_TABLE_GROW),L(OP_TABLE_FILL),L(OP_TABLE_COPY),L(OP_TABLE_INIT),L(OP_ELEM_DROP),
        L(OP_MEMORY_SIZE),L(OP_MEMORY_GROW),L(OP_MEMORY_FILL),L(OP_MEMORY_COPY),L(OP_MEMORY_INIT),L(OP_DATA_DROP),L(OP_REF_IS_NULL),L(OP_REF_FUNC),
        OJ(0x46),OJ(0x47),OJ(0x48),OJ(0x49),OJ(0x4a),OJ(0x4b),OJ(0x4c),OJ(0x4d),OJ(0x4e),OJ(0x4f),OJ(0x51),OJ(0x52),OJ(0x53),OJ(0x54),OJ(0x55),OJ(0x56),OJ(0x57),OJ(0x58),OJ(0x59),OJ(0x5a),
        O(0x5b),O(0x5c),O(0x5d),O(0x5e),O(0x5f),O(0x60),O(0x61),O(0x62),O(0x63),O(0x64),O(0x65),O(0x66),O(0x67),O(0x68),O(0x69),OK_(0x6a),OK_(0x6b),OK_(0x6c),O(0x6d),O(0x6e),O(0x6f),O(0x70),
        OK_(0x71),OK_(0x72),OK_(0x73),OK_(0x74),OK_(0x75),OK_(0x76),OK_(0x77),OK_(0x78),O(0x79),O(0x7a),O(0x7b),OK_(0x7c),OK_(0x7d),OK_(0x7e),O(0x7f),O(0x80),O(0x81),O(0x82),OK_(0x83),OK_(0x84),OK_(0x85),OK_(0x86),OK_(0x87),OK_(0x88),OK_(0x89),OK_(0x8a),
        O(0x8b),O(0x8c),O(0x8d),O(0x8e),O(0x8f),O(0x90),O(0x91),O(0x92),O(0x93),O(0x94),O(0x95),O(0x96),O(0x97),O(0x98),O(0x99),O(0x9a),O(0x9b),O(0x9c),O(0x9d),O(0x9e),O(0x9f),O(0xa0),O(0xa1),O(0xa2),O(0xa3),O(0xa4),O(0xa5),O(0xa6),
        O(0xa7),O(0xa8),O(0xa9),O(0xaa),O(0xab),O(0xac),O(0xad),O(0xae),O(0xaf),O(0xb0),O(0xb1),O(0xb2),O(0xb3),O(0xb4),O(0xb5),O(0xb6),O(0xb7),O(0xb8),O(0xb9),O(0xba),O(0xbb),O(0xc0),O(0xc1),O(0xc2),O(0xc3),O(0xc4),
        O(0xc8),O(0xc9),O(0xca),O(0xcb),O(0xcc),O(0xcd),O(0xce),O(0xcf),
        O(0xd0),O(0xd1),O(0xd4),O(0xd5),O(0xd6),O(0xd7),O(0xd8),O(0xd9),O(0xda),O(0xdb),O(0xdc),O(0xdd),O(0xde),O(0xdf),O(0xe2),O(0xe3),O(0xe4),O(0xe5),O(0xe6)};
    frame_t *frames=NULL;uint32_t depth=0,room=0;wasm_instance_t *o;const int32_t *pc;uint8_t *mem;uint64_t limit;int fuel=100000,end=WASM_OK;
    if(w->depth>=5000)return WASM_STACK;
    w->depth++;
#define MEMORY() do{if(o->memory){mem=o->memory->v;limit=o->memory->pages*WASM_PAGE;}else{mem=NULL;limit=0;}}while(0)
#define NEXT(n) do{pc+=(n);goto *go[*pc];}while(0)
#define TRAP(t) do{end=(t);goto out;}while(0)
#define ENTER(fn_,base) do{const wasm_code_t *c_=(fn_)->code;f=(base);if(f+c_->slots+16>w->end)TRAP(WASM_STACK);for(uint32_t i_=c_->params;i_<c_->locals;i_++)f[i_].l=0;o=(fn_)->inst;pc=c_->code;MEMORY();}while(0)
#define HOST(fn_,base) do{if(w->call(w,(fn_),(base)))TRAP(WASM_THREW);MEMORY();}while(0)
#define JUMP(i) do{int32_t d_=pc[i];if(d_<=0&&--fuel<0){fuel=100000;if(w->stop(w))TRAP(WASM_STOPPED);}pc+=d_;goto *go[*pc];}while(0)
#define F(i) f[pc[i]]
#define S32(i) ((int32_t)pc[i])
#define K64(i) ((uint64_t)(int64_t)pc[i])
    if(!fn->code){end=w->call(w,fn,f)?WASM_THREW:WASM_OK;w->depth--;return end;}
    ENTER(fn,f);goto *go[*pc];
l_OP_TRAP:TRAP(WASM_UNREACHABLE);
l_OP_CONST32:F(1).i=(uint32_t)pc[2];NEXT(3);
l_OP_CONST64:F(1).l=(uint32_t)pc[2]|(uint64_t)(uint32_t)pc[3]<<32;NEXT(4);
l_OP_COPY:F(1)=F(2);NEXT(3);
l_OP_GO:JUMP(1);
l_OP_GO_IF:if(F(1).i)JUMP(2);NEXT(3);
l_OP_GO_NOT:if(!F(1).i)JUMP(2);NEXT(3);
l_OP_TABLE:{uint32_t i=F(1).i,n=(uint32_t)pc[2];if(i>n)i=n;JUMP(3+i);}
l_OP_RETURN1:f[0]=F(1);goto back;
l_OP_RETURNS:for(int32_t i=0;i<pc[1];i++)f[i]=f[pc[2]+i];
l_OP_RETURN:
back:
    if(!depth)goto out;
    {frame_t *k=&frames[--depth];pc=k->pc;f=k->f;if(o!=k->o){o=k->o;}MEMORY();}
    goto *go[*pc];
{
    wasm_func_t *to;wasm_slot_t *base;int size;
l_OP_CALL:to=o->funcs[pc[1]];base=f+pc[2];size=3;goto call;
l_OP_CALL_REF:{wasm_table_t *t=o->tables[pc[2]];uint32_t i=F(3).i;if(i>=t->count)TRAP(WASM_TABLE_BOUNDS);to=t->v[i].p;if(!to)TRAP(WASM_NULL_CALL);if(to->type!=o->module->types[pc[1]])TRAP(WASM_TYPE_CALL);base=f+pc[4];size=5;}
call:
    if(!to->code){HOST(to,base);NEXT(size);}
    if(depth>=room){uint32_t n=room?room*2:64;frame_t *k=n>200000?NULL:realloc(frames,n*sizeof(*k));if(!k)TRAP(WASM_STACK);frames=k;room=n;}
    frames[depth++]=(frame_t){pc+size,f,o};ENTER(to,base);goto *go[*pc];
l_OP_TAIL:to=o->funcs[pc[1]];base=f+pc[2];goto tail;
l_OP_TAIL_REF:{wasm_table_t *t=o->tables[pc[2]];uint32_t i=F(3).i;if(i>=t->count)TRAP(WASM_TABLE_BOUNDS);to=t->v[i].p;if(!to)TRAP(WASM_NULL_CALL);if(to->type!=o->module->types[pc[1]])TRAP(WASM_TYPE_CALL);base=f+pc[4];}
tail:
    memmove(f,base,to->type->params*sizeof(*f));
    if(!to->code){HOST(to,f);goto back;}
    if(--fuel<0){fuel=100000;if(w->stop(w))TRAP(WASM_STOPPED);}
    ENTER(to,f);goto *go[*pc];
}
l_OP_SELECT:{wasm_slot_t v=F(4).i?F(2):F(3);F(1)=v;NEXT(5);}
l_OP_GLOBAL_GET:F(1)=o->globals[pc[2]]->v;NEXT(3);
l_OP_GLOBAL_SET:o->globals[pc[1]]->v=F(2);NEXT(3);
l_OP_GLOBAL_GET_REF:w->global_get(w,o->globals[pc[2]],&F(1));NEXT(3);
l_OP_GLOBAL_SET_REF:w->global_set(w,o->globals[pc[1]],F(2));NEXT(3);
l_OP_TABLE_GET:{wasm_table_t *t=o->tables[pc[2]];uint32_t i=F(3).i;if(i>=t->count)TRAP(WASM_TABLE_BOUNDS);w->table_get(w,t,i,&F(1));NEXT(4);}
l_OP_TABLE_SET:{wasm_table_t *t=o->tables[pc[1]];uint32_t i=F(2).i;if(i>=t->count)TRAP(WASM_TABLE_BOUNDS);w->table_set(w,t,i,F(3));NEXT(4);}
l_OP_TABLE_SIZE:F(1).i=(uint32_t)o->tables[pc[2]]->count;NEXT(3);
l_OP_TABLE_GROW:F(1).i=(uint32_t)wasm_table_grow(w,o->tables[pc[2]],F(4).i,F(3));NEXT(5);
l_OP_TABLE_FILL:{wasm_table_t *t=o->tables[pc[1]];uint64_t i=F(2).i,n=F(4).i;if(i+n>t->count)TRAP(WASM_TABLE_BOUNDS);for(uint64_t k=0;k<n;k++)w->table_set(w,t,i+k,F(3));NEXT(5);}
l_OP_TABLE_COPY:{
    wasm_table_t *d=o->tables[pc[4]],*s=o->tables[pc[5]];uint64_t to=F(1).i,from=F(2).i,n=F(3).i;if(to+n>d->count||from+n>s->count)TRAP(WASM_TABLE_BOUNDS);
    for(uint64_t k=0;k<n;k++){uint64_t i=to<=from?k:n-1-k;wasm_slot_t v;w->table_get(w,s,from+i,&v);w->table_set(w,d,to+i,v);}NEXT(6);
}
l_OP_TABLE_INIT:{int r=wasm_table_init(w,o,(uint32_t)pc[4],(uint32_t)pc[5],F(1).i,F(2).i,F(3).i);if(r)TRAP(r);NEXT(6);}
l_OP_ELEM_DROP:o->dropped_elems[pc[1]]=1;NEXT(2);
l_OP_MEMORY_SIZE:F(1).i=(uint32_t)o->memory->pages;NEXT(2);
l_OP_MEMORY_GROW:{uint32_t n=F(2).i;F(1).i=(uint32_t)wasm_memory_grow(w,o->memory,n);MEMORY();NEXT(3);}
l_OP_MEMORY_FILL:{uint64_t to=F(1).i,n=F(3).i;if(to+n>limit)TRAP(WASM_MEMORY_BOUNDS);if(n)memset(mem+to,(int)(F(2).i&255),n);NEXT(6);}
l_OP_MEMORY_COPY:{uint64_t to=F(1).i,from=F(2).i,n=F(3).i;if(to+n>limit||from+n>limit)TRAP(WASM_MEMORY_BOUNDS);if(n)memmove(mem+to,mem+from,n);NEXT(6);}
l_OP_MEMORY_INIT:{int r=wasm_memory_init(o,(uint32_t)pc[4],F(1).i,F(2).i,F(3).i);if(r)TRAP(r);NEXT(6);}
l_OP_DATA_DROP:o->dropped_datas[pc[1]]=1;NEXT(2);
l_OP_REF_IS_NULL:F(1).i=!F(2).l;NEXT(3);
l_OP_REF_FUNC:F(1).p=o->funcs[pc[2]];NEXT(3);
/* ---- whole numbers ---- */
#define CMP(x,t,m,op) n_##x:F(1).i=(t)F(2).m op (t)F(3).m;NEXT(4);k_##x:F(1).i=(t)F(2).m op (t)(int64_t)pc[3];NEXT(4);j_##x:if((t)F(1).m op (t)F(2).m)JUMP(3);NEXT(4);q_##x:if((t)F(1).m op (t)(int64_t)pc[2])JUMP(3);NEXT(4);
    CMP(0x46,uint32_t,i,==)CMP(0x47,uint32_t,i,!=)CMP(0x48,int32_t,s,<)CMP(0x49,uint32_t,i,<)CMP(0x4a,int32_t,s,>)CMP(0x4b,uint32_t,i,>)CMP(0x4c,int32_t,s,<=)CMP(0x4d,uint32_t,i,<=)CMP(0x4e,int32_t,s,>=)CMP(0x4f,uint32_t,i,>=)
    CMP(0x51,uint64_t,l,==)CMP(0x52,uint64_t,l,!=)CMP(0x53,int64_t,sl,<)CMP(0x54,uint64_t,l,<)CMP(0x55,int64_t,sl,>)CMP(0x56,uint64_t,l,>)CMP(0x57,int64_t,sl,<=)CMP(0x58,uint64_t,l,<=)CMP(0x59,int64_t,sl,>=)CMP(0x5a,uint64_t,l,>=)
#define BIN32(x,e) n_##x:{uint32_t a=F(2).i,b=F(3).i;F(1).i=(uint32_t)(e);NEXT(4);}k_##x:{uint32_t a=F(2).i,b=(uint32_t)pc[3];F(1).i=(uint32_t)(e);NEXT(4);}
#define BIN64(x,e) n_##x:{uint64_t a=F(2).l,b=F(3).l;F(1).l=(uint64_t)(e);NEXT(4);}k_##x:{uint64_t a=F(2).l,b=K64(3);F(1).l=(uint64_t)(e);NEXT(4);}
    BIN32(0x6a,a+b)BIN32(0x6b,a-b)BIN32(0x6c,a*b)BIN32(0x71,a&b)BIN32(0x72,a|b)BIN32(0x73,a^b)BIN32(0x74,a<<(b&31))BIN32(0x75,(int32_t)a>>(b&31))BIN32(0x76,a>>(b&31))BIN32(0x77,a<<(b&31)|a>>(-b&31))BIN32(0x78,a>>(b&31)|a<<(-b&31))
    BIN64(0x7c,a+b)BIN64(0x7d,a-b)BIN64(0x7e,a*b)BIN64(0x83,a&b)BIN64(0x84,a|b)BIN64(0x85,a^b)BIN64(0x86,a<<(b&63))BIN64(0x87,(int64_t)a>>(b&63))BIN64(0x88,a>>(b&63))BIN64(0x89,a<<(b&63)|a>>(-b&63))BIN64(0x8a,a>>(b&63)|a<<(-b&63))
n_0x6d:{int32_t a=F(2).s,b=F(3).s;if(!b)TRAP(WASM_DIVIDE);if(a==INT32_MIN&&b==-1)TRAP(WASM_OVERFLOW);F(1).s=a/b;NEXT(4);}
n_0x6e:{uint32_t a=F(2).i,b=F(3).i;if(!b)TRAP(WASM_DIVIDE);F(1).i=a/b;NEXT(4);}
n_0x6f:{int32_t a=F(2).s,b=F(3).s;if(!b)TRAP(WASM_DIVIDE);F(1).s=b==-1?0:a%b;NEXT(4);}
n_0x70:{uint32_t a=F(2).i,b=F(3).i;if(!b)TRAP(WASM_DIVIDE);F(1).i=a%b;NEXT(4);}
n_0x7f:{int64_t a=F(2).sl,b=F(3).sl;if(!b)TRAP(WASM_DIVIDE);if(a==INT64_MIN&&b==-1)TRAP(WASM_OVERFLOW);F(1).sl=a/b;NEXT(4);}
n_0x80:{uint64_t a=F(2).l,b=F(3).l;if(!b)TRAP(WASM_DIVIDE);F(1).l=a/b;NEXT(4);}
n_0x81:{int64_t a=F(2).sl,b=F(3).sl;if(!b)TRAP(WASM_DIVIDE);F(1).sl=b==-1?0:a%b;NEXT(4);}
n_0x82:{uint64_t a=F(2).l,b=F(3).l;if(!b)TRAP(WASM_DIVIDE);F(1).l=a%b;NEXT(4);}
#define ONE(x,out,in,e) n_##x:{__typeof__(f->in) a=F(2).in;F(1).out=(__typeof__(f->out))(e);NEXT(3);}
    ONE(0x67,i,i,a?__builtin_clz(a):32)ONE(0x68,i,i,a?__builtin_ctz(a):32)ONE(0x69,i,i,__builtin_popcount(a))ONE(0x79,l,l,a?__builtin_clzll(a):64)ONE(0x7a,l,l,a?__builtin_ctzll(a):64)ONE(0x7b,l,l,__builtin_popcountll(a))
    ONE(0xa7,i,l,a)ONE(0xac,sl,s,a)ONE(0xad,l,i,a)ONE(0xc0,s,i,(int8_t)a)ONE(0xc1,s,i,(int16_t)a)ONE(0xc2,sl,l,(int8_t)a)ONE(0xc3,sl,l,(int16_t)a)ONE(0xc4,sl,l,(int32_t)a)
/* ---- numbers with fractions ---- */
#define TEST(x,m,op) n_##x:F(1).i=F(2).m op F(3).m;NEXT(4);
    TEST(0x5b,f,==)TEST(0x5c,f,!=)TEST(0x5d,f,<)TEST(0x5e,f,>)TEST(0x5f,f,<=)TEST(0x60,f,>=)TEST(0x61,d,==)TEST(0x62,d,!=)TEST(0x63,d,<)TEST(0x64,d,>)TEST(0x65,d,<=)TEST(0x66,d,>=)
    ONE(0x8b,i,i,a&0x7fffffffu)ONE(0x8c,i,i,a^0x80000000u)ONE(0x8d,f,f,ceilf(a))ONE(0x8e,f,f,floorf(a))ONE(0x8f,f,f,truncf(a))ONE(0x90,f,f,nearbyintf(a))ONE(0x91,f,f,sqrtf(a))
    ONE(0x99,l,l,a&~((uint64_t)1<<63))ONE(0x9a,l,l,a^(uint64_t)1<<63)ONE(0x9b,d,d,ceil(a))ONE(0x9c,d,d,floor(a))ONE(0x9d,d,d,trunc(a))ONE(0x9e,d,d,nearbyint(a))ONE(0x9f,d,d,sqrt(a))
#define TWO(x,m,e) n_##x:{__typeof__(f->m) a=F(2).m,b=F(3).m;F(1).m=(e);NEXT(4);}
    TWO(0x92,f,a+b)TWO(0x93,f,a-b)TWO(0x94,f,a*b)TWO(0x95,f,a/b)TWO(0x96,f,min32(a,b))TWO(0x97,f,max32(a,b))TWO(0x98,i,(a&0x7fffffffu)|(b&0x80000000u))
    TWO(0xa0,d,a+b)TWO(0xa1,d,a-b)TWO(0xa2,d,a*b)TWO(0xa3,d,a/b)TWO(0xa4,d,min64(a,b))TWO(0xa5,d,max64(a,b))TWO(0xa6,l,(a&~((uint64_t)1<<63))|(b&(uint64_t)1<<63))
    ONE(0xb2,f,s,a)ONE(0xb3,f,i,a)ONE(0xb4,f,sl,a)ONE(0xb5,f,l,a)ONE(0xb6,f,d,a)ONE(0xb7,d,s,a)ONE(0xb8,d,i,a)ONE(0xb9,d,sl,a)ONE(0xba,d,l,a)ONE(0xbb,d,f,a)
/* x: a trap when it doesn't fit, y: the nearest that fits; low and high are outside */
#define WHOLE(x,y,out,in,t,low,high,least,most) n_##x:{__typeof__(f->in) a=F(2).in;if(a!=a||!(a>(low)&&a<(high)))TRAP(WASM_CONVERT);F(1).out=(t)a;NEXT(3);}n_##y:{__typeof__(f->in) a=F(2).in;F(1).out=a!=a?0:!(a>(low))?(least):!(a<(high))?(most):(t)a;NEXT(3);}
    WHOLE(0xa8,0xc8,s,f,int32_t,-2147483904.0f,2147483648.0f,INT32_MIN,INT32_MAX)WHOLE(0xa9,0xc9,i,f,uint32_t,-1.0f,4294967296.0f,0,UINT32_MAX)WHOLE(0xaa,0xca,s,d,int32_t,-2147483649.0,2147483648.0,INT32_MIN,INT32_MAX)WHOLE(0xab,0xcb,i,d,uint32_t,-1.0,4294967296.0,0,UINT32_MAX)
    WHOLE(0xae,0xcc,sl,f,int64_t,-9223373136366403584.0f,9223372036854775808.0f,INT64_MIN,INT64_MAX)WHOLE(0xaf,0xcd,l,f,uint64_t,-1.0f,18446744073709551616.0f,0,UINT64_MAX)WHOLE(0xb0,0xce,sl,d,int64_t,-9223372036854777856.0,9223372036854775808.0,INT64_MIN,INT64_MAX)WHOLE(0xb1,0xcf,l,d,uint64_t,-1.0,18446744073709551616.0,0,UINT64_MAX)
/* ---- memory ---- */
#define LOAD(x,out,t) n_##x:{uint64_t a=(uint64_t)F(2).i+(uint32_t)pc[3];if(a+sizeof(t)>limit)TRAP(WASM_MEMORY_BOUNDS);t v;memcpy(&v,mem+a,sizeof(t));F(1).out=v;NEXT(4);}
    LOAD(0xd0,i,uint32_t)LOAD(0xd1,l,uint64_t)LOAD(0xd4,s,int8_t)LOAD(0xd5,i,uint8_t)LOAD(0xd6,s,int16_t)LOAD(0xd7,i,uint16_t)LOAD(0xd8,sl,int8_t)LOAD(0xd9,l,uint8_t)LOAD(0xda,sl,int16_t)LOAD(0xdb,l,uint16_t)LOAD(0xdc,sl,int32_t)LOAD(0xdd,l,uint32_t)
#define STORE(x,in,t) n_##x:{uint64_t a=(uint64_t)F(1).i+(uint32_t)pc[3];if(a+sizeof(t)>limit)TRAP(WASM_MEMORY_BOUNDS);t v=(t)F(2).in;memcpy(mem+a,&v,sizeof(t));NEXT(4);}
    STORE(0xde,i,uint32_t)STORE(0xdf,l,uint64_t)STORE(0xe2,i,uint8_t)STORE(0xe3,i,uint16_t)STORE(0xe4,l,uint8_t)STORE(0xe5,l,uint16_t)STORE(0xe6,l,uint32_t)
out:
    free(frames);w->depth--;return end;
}
