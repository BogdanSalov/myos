/* Reads a WebAssembly module, checks it and makes the code of its functions.
 * Interface and the form of the code: wasm.h. */
#include "wasm.h"
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../base/arena.h"

enum { ANY=0 };
enum { SLOT, LOCAL, CONST };
typedef struct { uint8_t type,kind; uint32_t at; uint64_t k; } val_t; /* at: the slot or the local */
typedef struct { uint8_t op,dead,dead_before; const wasm_type_t *type; uint32_t height,start,fixes,otherwise; } block_t; /* fixes: jumps to its end, a list in c->fixes; otherwise: the jump of an `if` */
typedef struct { uint32_t at,from,next; } fix_t;
typedef struct {
    const uint8_t *p,*end,*start; char *error; size_t error_size; jmp_buf out;
    wasm_module_t *m; uint8_t *declared; uint32_t declared_count; int has_data_count; uint32_t data_count;
    /* of one function */
    uint8_t *locals; uint32_t local_count,local_capacity; uint32_t *uses,use_capacity; val_t *stack; uint32_t sp,stack_capacity; block_t *blocks; uint32_t depth,block_capacity;
    fix_t *fixes; uint32_t fix_count,fix_capacity; int32_t *code; uint32_t size,capacity,most; int dead; uint32_t last; /* where the last instruction begins; UINT32_MAX: a jump may come behind it */
} ctx_t;
static void __attribute__((noreturn,format(printf,2,3))) bad(ctx_t *c,const char *f,...){va_list v;va_start(v,f);char t[160];vsnprintf(t,sizeof(t),f,v);va_end(v);snprintf(c->error,c->error_size,"%s (at byte %zu)",t,(size_t)(c->p-c->start));longjmp(c->out,1);}
static void *need(ctx_t *c,void *v){if(!v)bad(c,"no memory");return v;}
#define ROOM(v,cap,n) do{if((n)>(cap)){size_t cap_=(cap);if(web_grow((void **)&(v),&cap_,(n),sizeof(*(v))))bad(c,"no memory");(cap)=(uint32_t)cap_;}}while(0)
/* ---- reading ---- */
static uint8_t byte(ctx_t *c){if(c->p>=c->end)bad(c,"the module ends too early");return *c->p++;}
static uint32_t u32(ctx_t *c){uint32_t v=0;for(int i=0;;i+=7){uint8_t b=byte(c);if(i==28&&b>15)bad(c,"a number is too long");v|=(uint32_t)(b&127)<<i;if(!(b&128))return v;}}
static int64_t sleb(ctx_t *c,int bits){
    uint64_t v=0;
    for(int i=0;;){uint8_t b=byte(c);int left=bits-i;if(left<7){int8_t top=(int8_t)((uint8_t)(b<<1))>>1;if((b&128)||(top>>(left-1)!=0&&top>>(left-1)!=-1))bad(c,"a number is too long");}v|=(uint64_t)(b&127)<<i;i+=7;if(!(b&128)){if(i<64&&(b&64))v|=~(uint64_t)0<<i;return (int64_t)v;}}
}
static wasm_name_t bytes_of(ctx_t *c){uint32_t n=u32(c);if(n>(size_t)(c->end-c->p))bad(c,"the module ends too early");wasm_name_t r={c->p,n};c->p+=n;return r;}
static wasm_name_t name_of(ctx_t *c){
    wasm_name_t r=bytes_of(c);for(uint32_t i=0;i<r.n;){uint8_t b=r.v[i];int k=b<0x80?1:b>=0xc2&&b<0xe0?2:b>=0xe0&&b<0xf0?3:b>=0xf0&&b<0xf5?4:0;if(!k||i+(uint32_t)k>r.n)bad(c,"a name is not UTF-8");for(int j=1;j<k;j++)if((r.v[i+(uint32_t)j]&0xc0)!=0x80)bad(c,"a name is not UTF-8");if((b==0xe0&&r.v[i+1]<0xa0)||(b==0xed&&r.v[i+1]>0x9f)||(b==0xf0&&r.v[i+1]<0x90)||(b==0xf4&&r.v[i+1]>0x8f))bad(c,"a name is not UTF-8");i+=(uint32_t)k;}
    return r;
}
static int is_ref(uint8_t t){return t==WASM_FUNC||t==WASM_EXTERN;}
static uint8_t type_of(ctx_t *c){uint8_t t=byte(c);if(t<WASM_F64&&!is_ref(t))bad(c,"the type 0x%02x is not known",t);if(t>WASM_I32)bad(c,"the type 0x%02x is not known",t);return t;}
static uint8_t ref_of(ctx_t *c){uint8_t t=byte(c);if(!is_ref(t))bad(c,"0x%02x is not a type of references",t);return t;}
static uint32_t count_of(ctx_t *c,uint32_t least){uint32_t n=u32(c);if(n>(size_t)(c->end-c->p)/least)bad(c,"a list is longer than the module");return n;}
static wasm_limits_t limits_of(ctx_t *c,uint8_t type,uint64_t most){uint8_t f=byte(c);if(f>1)bad(c,"limits of the kind %u are not supported",f);wasm_limits_t l={type,u32(c),WASM_NO_MAX};if(f)l.max=u32(c);if(l.min>most||(f&&l.max>most))bad(c,"a limit is too big");if(l.max<l.min)bad(c,"the smallest size is above the biggest");return l;}
/* ---- types: equal ones are one object ---- */
static struct { pthread_mutex_t lock; const wasm_type_t **v; size_t count,capacity; } types={.lock=PTHREAD_MUTEX_INITIALIZER};
const wasm_type_t *wasm_type(const uint8_t *t,uint32_t params,uint32_t results){
    const wasm_type_t *r=NULL;pthread_mutex_lock(&types.lock);
    for(size_t i=0;i<types.count&&!r;i++){const wasm_type_t *k=types.v[i];if(k->params==params&&k->results==results&&!memcmp(k->t,t,params+results))r=k;}
    if(!r&&!WEB_GROW(types.v,types.capacity,types.count+1)){wasm_type_t *k=malloc(sizeof(*k)+params+results);if(k){*k=(wasm_type_t){params,results,(uint8_t *)(k+1)};if(params+results)memcpy(k->t,t,params+results);types.v[types.count++]=r=k;}}
    pthread_mutex_unlock(&types.lock);return r;
}
static const wasm_type_t *type_at(ctx_t *c,uint32_t i){if(i>=c->m->type_count)bad(c,"there is no type %u",i);return c->m->types[i];}
/* ---- constant expressions ---- */
static wasm_expr_t expr(ctx_t *c,uint8_t want,uint32_t globals){
    wasm_expr_t r={c->p};uint8_t s[64];int n=0;
    for(;;){
        uint8_t op=byte(c),t=0;
        switch(op){
        case 0x41:sleb(c,32);t=WASM_I32;break;case 0x42:sleb(c,64);t=WASM_I64;break;case 0x43:for(int i=0;i<4;i++)byte(c);t=WASM_F32;break;case 0x44:for(int i=0;i<8;i++)byte(c);t=WASM_F64;break;
        case 0x23:{uint32_t i=u32(c);if(i>=globals)bad(c,"there is no global %u for a constant",i);if(c->m->globals[i].mutable_)bad(c,"a constant needs a global that doesn't change");t=c->m->globals[i].type;break;}
        case 0xd0:t=ref_of(c);break;case 0xd2:{uint32_t i=u32(c);if(i>=c->m->func_count)bad(c,"there is no function %u",i);if(c->declared)c->declared[i]=1;t=WASM_FUNC;break;}
        case 0x6a:case 0x6b:case 0x6c:case 0x7c:case 0x7d:case 0x7e:{uint8_t k=op<0x70?WASM_I32:WASM_I64;if(n<2||s[n-1]!=k||s[n-2]!=k)bad(c,"a constant has the wrong type");n--;continue;}
        case 0x0b:if(n!=1||s[0]!=want)bad(c,"a constant has the wrong type");return r;
        default:bad(c,"0x%02x can't be in a constant",op);
        }
        if(n>=64)bad(c,"a constant is too long");s[n++]=t;
    }
}
/* ---- making code ---- */
static uint32_t word(ctx_t *c,int32_t w){if(c->dead)return 0;ROOM(c->code,c->capacity,c->size+1);c->code[c->size]=w;return c->size++;}
static uint32_t op(ctx_t *c,int o){if(!c->dead)c->last=c->size;return word(c,o);}
static void emit(ctx_t *c,int o,int n,...){op(c,o);va_list v;va_start(v,n);while(n--)word(c,(int32_t)va_arg(v,uint32_t));va_end(v);}
static uint32_t slot(ctx_t *c,uint32_t pos){uint32_t s=c->local_count+pos;if(s+1>c->most)c->most=s+1;return s;}
static val_t *push(ctx_t *c,uint8_t type){ROOM(c->stack,c->stack_capacity,c->sp+1);val_t *v=&c->stack[c->sp];*v=(val_t){type,SLOT,slot(c,c->sp),0};c->sp++;return v;}
static block_t *top(ctx_t *c){return &c->blocks[c->depth-1];}
static const char *text_of(uint8_t t){return t==WASM_I32?"i32":t==WASM_I64?"i64":t==WASM_F32?"f32":t==WASM_F64?"f64":t==WASM_FUNC?"funcref":t==WASM_EXTERN?"externref":"any";}
static val_t pop(ctx_t *c,uint8_t want){
    block_t *b=top(c);if(c->sp==b->height){if(b->dead)return (val_t){want,SLOT,slot(c,c->sp),0};bad(c,"a value is missing on the stack");}
    val_t v=c->stack[--c->sp];if(v.type!=want&&want!=ANY&&v.type!=ANY)bad(c,"%s is needed, not %s",text_of(want),text_of(v.type));
    if(v.kind==LOCAL)c->uses[v.at]--;
    if(v.type==ANY)v.type=want;
    return v;
}
static void put_const(ctx_t *c,uint32_t to,const val_t *v){if(v->type==WASM_I32||v->type==WASM_F32)emit(c,OP_CONST32,2,to,(uint32_t)v->k);else emit(c,OP_CONST64,3,to,(uint32_t)v->k,(uint32_t)(v->k>>32));}
static void move(ctx_t *c,uint32_t to,const val_t *v){if(v->kind==CONST)put_const(c,to,v);else if(v->at!=to)emit(c,OP_COPY,2,to,v->at);}
/* Where the value of v, which stood at the place pos, can be read. */
static uint32_t at(ctx_t *c,val_t *v,uint32_t pos){if(v->kind==CONST){uint32_t s=slot(c,pos);put_const(c,s,v);v->kind=SLOT;v->at=s;}return v->at;}
static void settle(ctx_t *c,uint32_t from,uint32_t to){for(uint32_t i=from;i<to;i++){val_t *v=&c->stack[i];if(v->kind==SLOT)continue;uint32_t s=slot(c,i);if(v->kind==LOCAL)c->uses[v->at]--;move(c,s,v);v->kind=SLOT;v->at=s;}} /* values go to their places on the stack */
static uint32_t here(ctx_t *c){c->last=UINT32_MAX;return c->size;}
static void patch(ctx_t *c,uint32_t list){for(uint32_t i=list;i;){fix_t *f=&c->fixes[i];c->code[f->at]=(int32_t)(c->size-f->from);i=f->next;}here(c);}
static void fix(ctx_t *c,uint32_t *list,uint32_t at,uint32_t from){if(c->dead)return;ROOM(c->fixes,c->fix_capacity,c->fix_count+1);c->fixes[c->fix_count]=(fix_t){at,from,*list};*list=c->fix_count++;}
static void go_dead(ctx_t *c){block_t *b=top(c);while(c->sp>b->height){val_t *v=&c->stack[--c->sp];if(v->kind==LOCAL)c->uses[v->at]--;}b->dead=1;c->dead=1;}
static uint32_t arity(const block_t *b,const uint8_t **t){if(b->op==0x03){*t=b->type->t;return b->type->params;}*t=b->type->t+b->type->params;return b->type->results;}
static void begin(ctx_t *c,uint8_t o,const wasm_type_t *t){ /* the parameters are popped already */
    ROOM(c->blocks,c->block_capacity,c->depth+1);c->blocks[c->depth]=(block_t){.op=o,.dead_before=(uint8_t)c->dead,.type=t,.height=c->sp,.start=here(c)};c->depth++;
    for(uint32_t i=0;i<t->params;i++)push(c,t->t[i]);
}
static void look(ctx_t *c,const uint8_t *t,uint32_t n){ /* the top of the stack has these types */
    block_t *b=top(c);
    for(uint32_t i=0;i<n;i++){
        if(c->sp-b->height<=i){if(b->dead)return;bad(c,"a value is missing on the stack");}
        uint8_t k=c->stack[c->sp-1-i].type,w=t[n-1-i];if(k!=w&&k!=ANY)bad(c,"%s is needed, not %s",text_of(w),text_of(k));
    }
}
static void check(ctx_t *c,const uint8_t *t,uint32_t n){ /* the same; behind a jump it puts there what is missing */
    look(c,t,n);if(!top(c)->dead)return;
    for(uint32_t i=n;i--;)pop(c,t[i]);
    for(uint32_t i=0;i<n;i++)push(c,t[i]);
}
static void leave(ctx_t *c){ /* the results on top of the stack go out */
    const wasm_type_t *t=c->blocks[0].type;uint32_t n=t->results;if(c->dead)return;
    if(!n)emit(c,OP_RETURN,0);
    else if(n==1){val_t v=c->stack[c->sp-1];emit(c,OP_RETURN1,1,at(c,&v,c->sp-1));}
    else{settle(c,c->sp-n,c->sp);emit(c,OP_RETURNS,2,n,slot(c,c->sp-n));}
}
static void jump(ctx_t *c,uint32_t depth){ /* br, its values stay on the stack */
    block_t *b=&c->blocks[c->depth-1-depth];if(b==c->blocks){leave(c);return;}
    const uint8_t *t;uint32_t n=arity(b,&t);if(c->dead)return;
    for(uint32_t i=0;i<n;i++)move(c,slot(c,b->height+i),&c->stack[c->sp-n+i]);
    uint32_t from=op(c,OP_GO),w=word(c,0);if(b->op==0x03)c->code[w]=(int32_t)(b->start-from);else fix(c,&b->fixes,w,from);
}
static block_t *label(ctx_t *c,uint32_t depth){if(depth>=c->depth)bad(c,"there is no block %u",depth);return &c->blocks[c->depth-1-depth];}
/* A comparison right before a jump becomes one instruction with it. */
typedef struct { int op; uint32_t a,b; } test_t;
static test_t test_of(ctx_t *c){
    val_t v=pop(c,WASM_I32);test_t t={OP_GO_IF,0,0};if(c->dead)return t;
    if(v.kind==SLOT&&c->last!=UINT32_MAX&&c->code[c->last+1]==(int32_t)v.at&&v.at>=c->local_count){
        int o=c->code[c->last],k=o&~OP_K;if((k>=0x46&&k<=0x4f)||(k>=0x51&&k<=0x5a)){t=(test_t){o|OP_JUMP,(uint32_t)c->code[c->last+2],(uint32_t)c->code[c->last+3]};c->size=c->last;c->last=UINT32_MAX;return t;}
    }
    t.a=at(c,&v,c->sp);return t;
}
static uint32_t test_jump(ctx_t *c,test_t t,int when){ /* the word with the distance */
    if(!(t.op&OP_JUMP)){op(c,when?OP_GO_IF:OP_GO_NOT);word(c,(int32_t)t.a);return word(c,0);}
    static const uint8_t other[]={1,0,8,9,6,7,4,5,2,3};int k=t.op&0xff,first=k<0x50?0x46:0x51;if(!when)k=first+other[k-first];
    op(c,k|(t.op&~0xff));word(c,(int32_t)t.a);word(c,(int32_t)t.b);return word(c,0);
}
/* ---- instructions ---- */
static const struct { uint8_t in,args,out; } numeric[0x80]={ /* from 0x45 */
#define N1(a,b,t,o) [a-0x45 ... b-0x45]={WASM_##t,1,WASM_##o}
#define N2(a,b,t,o) [a-0x45 ... b-0x45]={WASM_##t,2,WASM_##o}
    N1(0x45,0x45,I32,I32),N2(0x46,0x4f,I32,I32),N1(0x50,0x50,I64,I32),N2(0x51,0x5a,I64,I32),N2(0x5b,0x60,F32,I32),N2(0x61,0x66,F64,I32),N1(0x67,0x69,I32,I32),N2(0x6a,0x78,I32,I32),N1(0x79,0x7b,I64,I64),N2(0x7c,0x8a,I64,I64),
    N1(0x8b,0x91,F32,F32),N2(0x92,0x98,F32,F32),N1(0x99,0x9f,F64,F64),N2(0xa0,0xa6,F64,F64),N1(0xa7,0xa7,I64,I32),N1(0xa8,0xa9,F32,I32),N1(0xaa,0xab,F64,I32),N1(0xac,0xad,I32,I64),N1(0xae,0xaf,F32,I64),N1(0xb0,0xb1,F64,I64),
    N1(0xb2,0xb3,I32,F32),N1(0xb4,0xb5,I64,F32),N1(0xb6,0xb6,F64,F32),N1(0xb7,0xb8,I32,F64),N1(0xb9,0xba,I64,F64),N1(0xbb,0xbb,F32,F64),N1(0xbc,0xbc,F32,I32),N1(0xbd,0xbd,F64,I64),N1(0xbe,0xbe,I32,F32),N1(0xbf,0xbf,I64,F64),N1(0xc0,0xc1,I32,I32),N1(0xc2,0xc4,I64,I64)};
static int has_const(int o){return (o>=0x46&&o<=0x4f)||(o>=0x51&&o<=0x5a)||(o>=0x6a&&o<=0x6c)||(o>=0x71&&o<=0x78)||(o>=0x7c&&o<=0x7e)||(o>=0x83&&o<=0x8a);}
static int swaps(int o){return o==0x46||o==0x47||o==0x51||o==0x52||o==0x6a||o==0x6c||(o>=0x71&&o<=0x73)||o==0x7c||o==0x7e||(o>=0x83&&o<=0x85);}
static void number(ctx_t *c,int o){
    uint8_t in=numeric[o-0x45].in,out=numeric[o-0x45].out;
    if(numeric[o-0x45].args==1){
        val_t v=pop(c,in);uint32_t a=at(c,&v,c->sp);
        if(o==0x45||o==0x50){val_t *r=push(c,out);emit(c,(o+1)|OP_K,3,r->at,a,0);return;} /* eqz is a comparison with 0 */
        if(o>=0xbc&&o<=0xbf){val_t *r=push(c,out);if(v.kind==LOCAL){r->kind=LOCAL;r->at=v.at;c->uses[v.at]++;}return;} /* the same bits */
        val_t *r=push(c,out);emit(c,o,2,r->at,a);return;
    }
    val_t b=pop(c,in),a=pop(c,in);uint32_t pa=c->sp,pb=c->sp+1;
    if(a.kind==CONST&&b.kind!=CONST&&swaps(o)){val_t t=a;a=b;b=t;}
    int k=b.kind==CONST&&has_const(o)&&(in==WASM_I32||(int64_t)b.k==(int32_t)b.k);uint32_t x=at(c,&a,pa),y=k?(uint32_t)b.k:at(c,&b,pb);val_t *r=push(c,out);emit(c,k?o|OP_K:o,3,r->at,x,y);
}
static void address(ctx_t *c,uint32_t most,uint32_t *offset){if(!c->m->memory_count)bad(c,"there is no memory");uint32_t a=u32(c);if(a>most)bad(c,"the alignment is too big");*offset=u32(c);}
static void set_local(ctx_t *c,uint32_t i,val_t *v){
    uint32_t was=c->size;if(c->uses[i])for(uint32_t k=0;k<c->sp;k++)if(c->stack[k].kind==LOCAL&&c->stack[k].at==i)settle(c,k,k+1);
    if(!c->dead&&c->size==was&&v->kind==SLOT&&c->last!=UINT32_MAX&&c->code[c->last+1]==(int32_t)v->at&&v->at>=c->local_count){int o=c->code[c->last];if(o==OP_CONST32||o==OP_CONST64||o==OP_COPY||o==OP_SELECT||o==OP_GLOBAL_GET||(o>=0x45&&o<OP_LOAD+14)||(o>=0x145&&o<0x1c5)){c->code[c->last+1]=(int32_t)i;c->last=UINT32_MAX;return;}} /* the instruction writes to the local itself */
    move(c,i,v);c->last=UINT32_MAX;
}
static const wasm_type_t *block_type(ctx_t *c){
    uint8_t b=c->p<c->end?*c->p:0;if(b==0x40){c->p++;return need(c,(void *)(uintptr_t)wasm_type(NULL,0,0));}
    if(b>=0x40&&b<0x80){uint8_t t=type_of(c);return need(c,(void *)(uintptr_t)wasm_type(&t,0,1));}
    int64_t i=sleb(c,33);if(i<0)bad(c,"not a type of a block");return type_at(c,(uint32_t)i);
}
static void call(ctx_t *c,const wasm_type_t *t,int o,uint32_t x,uint32_t y,uint32_t z){ /* x y z: the words before the place of the arguments */
    check(c,t->t,t->params);if(!c->dead){settle(c,c->sp-t->params,c->sp);for(uint32_t i=0;i<t->params;i++)c->stack[c->sp-t->params+i].at=slot(c,c->sp-t->params+i);}
    uint32_t base=c->local_count+c->sp-t->params;if(base+t->results>c->most)c->most=base+t->results;
    if(o==OP_CALL||o==OP_TAIL)emit(c,o,2,x,base);else emit(c,o,4,x,y,z,base);
    for(uint32_t i=0;i<t->params;i++)pop(c,ANY);
}
static uint32_t table_at(ctx_t *c){uint32_t i=u32(c);if(i>=c->m->table_count)bad(c,"there is no table %u",i);return i;}
static void three(ctx_t *c,int o,uint32_t x,uint32_t y){ /* three i32 from the stack */
    val_t n=pop(c,WASM_I32),s=pop(c,WASM_I32),d=pop(c,WASM_I32);uint32_t p=c->sp,a=at(c,&d,p),b=at(c,&s,p+1),k=at(c,&n,p+2);emit(c,o,5,a,b,k,x,y);
}
static void function(ctx_t *c,const wasm_type_t *type,wasm_code_t *out){
    wasm_module_t *m=c->m;c->local_count=type->params;ROOM(c->locals,c->local_capacity,c->local_count+1);memcpy(c->locals,type->t,type->params);
    for(uint32_t k=u32(c);k;k--){uint32_t n=u32(c);uint8_t t=type_of(c);if(n>50000||c->local_count+n>50000)bad(c,"too many locals");ROOM(c->locals,c->local_capacity,c->local_count+n+1);memset(c->locals+c->local_count,t,n);c->local_count+=n;}
    ROOM(c->uses,c->use_capacity,c->local_count+1);memset(c->uses,0,(c->local_count+1)*sizeof(*c->uses));
    c->sp=c->depth=c->size=0;c->fix_count=1;c->most=c->local_count+1;c->dead=0;c->last=UINT32_MAX;ROOM(c->fixes,c->fix_capacity,1);
    const wasm_type_t *outer=need(c,(void *)(uintptr_t)wasm_type(type->t+type->params,0,type->results));begin(c,0x02,outer);
    while(c->depth){
        uint8_t o=byte(c);
        if(o>=0x45&&o<=0xc4){number(c,o);continue;}
        if(o>=0x28&&o<=0x3e){ /* loads, then stores */
            static const uint8_t t[]={WASM_I32,WASM_I64,WASM_F32,WASM_F64,WASM_I32,WASM_I32,WASM_I32,WASM_I32,WASM_I64,WASM_I64,WASM_I64,WASM_I64,WASM_I64,WASM_I64,WASM_I32,WASM_I64,WASM_F32,WASM_F64,WASM_I32,WASM_I32,WASM_I64,WASM_I64,WASM_I64},al[]={2,3,2,3,0,0,1,1,0,0,1,1,2,2,2,3,2,3,0,1,0,1,2};
            uint32_t off;int i=o-0x28;address(c,al[i],&off);
            if(o<0x36){val_t a=pop(c,WASM_I32);uint32_t x=at(c,&a,c->sp);val_t *r=push(c,t[i]);emit(c,OP_LOAD+(i==2?0:i==3?1:i),3,r->at,x,off);}
            else{val_t v=pop(c,t[i]),a=pop(c,WASM_I32);uint32_t x=at(c,&a,c->sp),y=at(c,&v,c->sp+1);emit(c,OP_LOAD+(i==16?14:i==17?15:i),3,x,y,off);}
            continue;
        }
        switch(o){
        case 0x00:emit(c,OP_TRAP,0);go_dead(c);break;case 0x01:break;
        case 0x02:case 0x03:{const wasm_type_t *t=block_type(c);check(c,t->t,t->params);if(!c->dead)settle(c,0,c->sp);for(uint32_t i=0;i<t->params;i++)pop(c,ANY);begin(c,o,t);break;}
        case 0x04:{const wasm_type_t *t=block_type(c);test_t k=test_of(c);check(c,t->t,t->params);if(!c->dead)settle(c,0,c->sp);uint32_t from=c->size,w=test_jump(c,k,0);for(uint32_t i=0;i<t->params;i++)pop(c,ANY);begin(c,o,t);fix(c,&top(c)->otherwise,w,from);break;}
        case 0x05:{
            block_t *b=top(c);if(b->op!=0x04)bad(c,"else without if");const uint8_t *t;uint32_t n=arity(b,&t);check(c,t,n);if(c->sp!=b->height+n)bad(c,"values are left on the stack");
            if(!c->dead){settle(c,b->height,c->sp);uint32_t from=op(c,OP_GO),w=word(c,0);fix(c,&b->fixes,w,from);}
            while(c->sp>b->height)pop(c,ANY);
            b->op=0x05;b->dead=0;c->dead=b->dead_before;if(!c->dead)patch(c,b->otherwise);b->otherwise=0;for(uint32_t i=0;i<b->type->params;i++)push(c,b->type->t[i]);b->dead=0;break;
        }
        case 0x0b:{
            block_t *b=top(c);const uint8_t *t=b->type->t+b->type->params;uint32_t n=b->type->results;check(c,t,n);if(c->sp!=b->height+n)bad(c,"values are left on the stack");
            if(b->op==0x04&&(b->type->params!=n||memcmp(b->type->t,t,n)))bad(c,"an if without else changes the types");
            if(c->depth==1){leave(c);while(c->sp)pop(c,ANY);c->depth--;break;}
            if(!c->dead)settle(c,b->height,c->sp);
            while(c->sp>b->height)pop(c,ANY);
            c->dead=b->dead_before;if(!c->dead){patch(c,b->fixes);patch(c,b->otherwise);}
            c->depth--;for(uint32_t i=0;i<n;i++)push(c,t[i]);break;
        }
        case 0x0c:{uint32_t d=u32(c);const uint8_t *t;uint32_t n=arity(label(c,d),&t);check(c,t,n);jump(c,d);go_dead(c);break;}
        case 0x0d:{
            uint32_t d=u32(c);block_t *b=label(c,d);test_t k=test_of(c);const uint8_t *t;uint32_t n=arity(b,&t);check(c,t,n);if(c->dead)break;
            settle(c,c->sp-n,c->sp);int straight=b!=c->blocks&&(!n||c->sp-n==b->height);uint32_t from=c->size,w=test_jump(c,k,straight);
            if(straight){if(b->op==0x03)c->code[w]=(int32_t)(b->start-from);else fix(c,&b->fixes,w,from);here(c);}
            else{jump(c,d);c->code[w]=(int32_t)(c->size-from);here(c);}
            break;
        }
        case 0x0e:{
            uint32_t n=count_of(c,1);const uint8_t *list=c->p;val_t v=pop(c,WASM_I32);uint32_t x=c->dead?0:at(c,&v,c->sp),from=0,args=UINT32_MAX;
            for(uint32_t i=0;i<=n;i++){const uint8_t *t;uint32_t k=arity(label(c,u32(c)),&t);if(args!=UINT32_MAX&&args!=k)bad(c,"the blocks of br_table differ");args=k;look(c,t,k);}
            const uint8_t *after=c->p;
            if(!c->dead){
                settle(c,c->sp-args,c->sp);from=op(c,OP_TABLE);word(c,(int32_t)x);word(c,(int32_t)n);uint32_t first=c->size;for(uint32_t i=0;i<=n;i++)word(c,0);
                uint32_t *stub=need(c,calloc(c->depth,sizeof(*stub)));c->p=list;
                for(uint32_t i=0;i<=n;i++){
                    uint32_t d=u32(c);block_t *b=label(c,d);if(b!=c->blocks&&(!args||c->sp-args==b->height)){if(b->op==0x03)c->code[first+i]=(int32_t)(b->start-from);else fix(c,&b->fixes,first+i,from);continue;}
                    if(!stub[d]){stub[d]=c->size;jump(c,d);here(c);}c->code[first+i]=(int32_t)(stub[d]-from);
                }
                free(stub);c->p=after;
            }
            go_dead(c);break;
        }
        case 0x0f:{const wasm_type_t *t=c->blocks[0].type;check(c,t->t,t->results);leave(c);go_dead(c);break;}
        case 0x10:case 0x12:{
            uint32_t i=u32(c);if(i>=m->func_count)bad(c,"there is no function %u",i);const wasm_type_t *t=m->funcs[i];
            if(o==0x12&&(t->results!=type->results||memcmp(t->t+t->params,type->t+type->params,t->results)))bad(c,"a tail call returns other types");
            call(c,t,o==0x10?OP_CALL:OP_TAIL,i,0,0);if(o==0x12)go_dead(c);else for(uint32_t k=0;k<t->results;k++)push(c,t->t[t->params+k]);break;
        }
        case 0x11:case 0x13:{
            uint32_t ti=u32(c);const wasm_type_t *t=type_at(c,ti);uint32_t tab=table_at(c);if(m->tables[tab].type!=WASM_FUNC)bad(c,"the table has no functions");
            if(o==0x13&&(t->results!=type->results||memcmp(t->t+t->params,type->t+type->params,t->results)))bad(c,"a tail call returns other types");
            val_t v=pop(c,WASM_I32);uint32_t x=at(c,&v,c->sp);call(c,t,o==0x11?OP_CALL_REF:OP_TAIL_REF,ti,tab,x);if(o==0x13)go_dead(c);else for(uint32_t k=0;k<t->results;k++)push(c,t->t[t->params+k]);break;
        }
        case 0x1a:pop(c,ANY);break;
        case 0x1b:case 0x1c:{
            uint8_t t=ANY;if(o==0x1c){if(u32(c)!=1)bad(c,"select takes one type");t=type_of(c);}
            val_t k=pop(c,WASM_I32),b=pop(c,t),a=pop(c,t);if(o==0x1b){if(is_ref(a.type)||is_ref(b.type))bad(c,"select of references needs a type");if(a.type!=b.type&&a.type!=ANY&&b.type!=ANY)bad(c,"select of two types");t=a.type!=ANY?a.type:b.type;}
            uint32_t p=c->sp,x=at(c,&a,p),y=at(c,&b,p+1),z=at(c,&k,p+2);val_t *r=push(c,t);emit(c,OP_SELECT,4,r->at,x,y,z);break;
        }
        case 0x20:{uint32_t i=u32(c);if(i>=c->local_count)bad(c,"there is no local %u",i);val_t *v=push(c,c->locals[i]);v->kind=LOCAL;v->at=i;c->uses[i]++;break;}
        case 0x21:case 0x22:{uint32_t i=u32(c);if(i>=c->local_count)bad(c,"there is no local %u",i);val_t v=pop(c,c->locals[i]);if(!c->dead&&!(v.kind==LOCAL&&v.at==i))set_local(c,i,&v);if(o==0x22){val_t *r=push(c,c->locals[i]);r->kind=LOCAL;r->at=i;c->uses[i]++;}break;}
        case 0x23:{uint32_t i=u32(c);if(i>=m->global_count)bad(c,"there is no global %u",i);val_t *r=push(c,m->globals[i].type);emit(c,is_ref(r->type)?OP_GLOBAL_GET_REF:OP_GLOBAL_GET,2,r->at,i);break;}
        case 0x24:{uint32_t i=u32(c);if(i>=m->global_count)bad(c,"there is no global %u",i);if(!m->globals[i].mutable_)bad(c,"the global %u doesn't change",i);val_t v=pop(c,m->globals[i].type);emit(c,is_ref(v.type)?OP_GLOBAL_SET_REF:OP_GLOBAL_SET,2,i,at(c,&v,c->sp));break;}
        case 0x25:{uint32_t i=table_at(c);val_t v=pop(c,WASM_I32);uint32_t x=at(c,&v,c->sp);val_t *r=push(c,m->tables[i].type);emit(c,OP_TABLE_GET,3,r->at,i,x);break;}
        case 0x26:{uint32_t i=table_at(c);val_t v=pop(c,m->tables[i].type),k=pop(c,WASM_I32);uint32_t x=at(c,&k,c->sp),y=at(c,&v,c->sp+1);emit(c,OP_TABLE_SET,3,i,x,y);break;}
        case 0x3f:case 0x40:{
            if(byte(c))bad(c,"only one memory is supported");
            if(!m->memory_count)bad(c,"there is no memory");
            if(o==0x3f){val_t *r=push(c,WASM_I32);emit(c,OP_MEMORY_SIZE,1,r->at);}else{val_t v=pop(c,WASM_I32);uint32_t x=at(c,&v,c->sp);val_t *r=push(c,WASM_I32);emit(c,OP_MEMORY_GROW,2,r->at,x);}break;
        }
        case 0x41:{int64_t k=sleb(c,32);val_t *v=push(c,WASM_I32);v->kind=CONST;v->k=(uint64_t)k;break;}
        case 0x42:{int64_t k=sleb(c,64);val_t *v=push(c,WASM_I64);v->kind=CONST;v->k=(uint64_t)k;break;}
        case 0x43:case 0x44:{int n=o==0x43?4:8;uint64_t k=0;for(int i=0;i<n;i++)k|=(uint64_t)byte(c)<<(i*8);val_t *v=push(c,o==0x43?WASM_F32:WASM_F64);v->kind=CONST;v->k=k;break;}
        case 0xd0:{uint8_t t=ref_of(c);val_t *v=push(c,t);v->kind=CONST;v->k=0;break;}
        case 0xd1:{val_t v=pop(c,ANY);if(v.type!=ANY&&!is_ref(v.type))bad(c,"ref.is_null needs a reference");uint32_t x=at(c,&v,c->sp);val_t *r=push(c,WASM_I32);emit(c,OP_REF_IS_NULL,2,r->at,x);break;}
        case 0xd2:{uint32_t i=u32(c);if(i>=m->func_count)bad(c,"there is no function %u",i);if(!c->declared[i])bad(c,"the function %u is not declared for references",i);val_t *r=push(c,WASM_FUNC);emit(c,OP_REF_FUNC,2,r->at,i);break;}
        case 0xfc:{
            uint32_t k=u32(c);
            if(k<8){static const uint8_t in[]={WASM_F32,WASM_F32,WASM_F64,WASM_F64,WASM_F32,WASM_F32,WASM_F64,WASM_F64};val_t v=pop(c,in[k]);uint32_t x=at(c,&v,c->sp);val_t *r=push(c,k<4?WASM_I32:WASM_I64);emit(c,OP_SAT+(int)k,2,r->at,x);break;}
            switch(k){
            case 8:case 9:{uint32_t i=u32(c);if(!c->has_data_count)bad(c,"the count of the data is missing");if(i>=c->data_count)bad(c,"there is no data %u",i);if(k==9){emit(c,OP_DATA_DROP,1,i);break;}if(byte(c)||!m->memory_count)bad(c,"there is no memory");three(c,OP_MEMORY_INIT,i,0);break;}
            case 10:if(byte(c)||byte(c)||!m->memory_count)bad(c,"there is no memory");three(c,OP_MEMORY_COPY,0,0);break;
            case 11:if(byte(c)||!m->memory_count)bad(c,"there is no memory");three(c,OP_MEMORY_FILL,0,0);break;
            case 12:{uint32_t e=u32(c),t=table_at(c);if(e>=m->elem_count)bad(c,"there are no elements %u",e);if(m->elems[e].type!=m->tables[t].type)bad(c,"the elements are for another table");three(c,OP_TABLE_INIT,t,e);break;}
            case 13:{uint32_t e=u32(c);if(e>=m->elem_count)bad(c,"there are no elements %u",e);emit(c,OP_ELEM_DROP,1,e);break;}
            case 14:{uint32_t d=table_at(c),s=table_at(c);if(m->tables[d].type!=m->tables[s].type)bad(c,"the tables differ");three(c,OP_TABLE_COPY,d,s);break;}
            case 15:{uint32_t i=table_at(c);val_t n=pop(c,WASM_I32),v=pop(c,m->tables[i].type);uint32_t x=at(c,&v,c->sp),y=at(c,&n,c->sp+1);val_t *r=push(c,WASM_I32);emit(c,OP_TABLE_GROW,4,r->at,i,x,y);break;}
            case 16:{uint32_t i=table_at(c);val_t *r=push(c,WASM_I32);emit(c,OP_TABLE_SIZE,2,r->at,i);break;}
            case 17:{uint32_t i=table_at(c);val_t n=pop(c,WASM_I32),v=pop(c,m->tables[i].type),s=pop(c,WASM_I32);uint32_t p=c->sp,a=at(c,&s,p),b=at(c,&v,p+1),e=at(c,&n,p+2);emit(c,OP_TABLE_FILL,4,i,a,b,e);break;}
            default:bad(c,"the instruction 0xfc %u is not supported",k);
            }
            break;
        }
        default:bad(c,"the instruction 0x%02x is not supported",o);
        }
    }
    out->params=type->params;out->locals=c->local_count;out->slots=c->most+1;out->code=need(c,malloc((c->size+1)*sizeof(int32_t)));memcpy(out->code,c->code,c->size*sizeof(int32_t));out->code[c->size]=OP_TRAP;
}
/* ---- sections ---- */
#define LIST(v,n) ((n)?need(c,calloc((n),sizeof(*(v)))):NULL)
static void imports(ctx_t *c){
    wasm_module_t *m=c->m;uint32_t n=count_of(c,4);m->imports=LIST(m->imports,n);m->import_count=n;m->funcs=LIST(m->funcs,n);m->tables=LIST(m->tables,n);m->globals=LIST(m->globals,n);
    for(uint32_t i=0;i<n;i++){
        wasm_import_t *k=&m->imports[i];k->module=name_of(c);k->name=name_of(c);k->kind=byte(c);
        if(k->kind==WASM_KIND_FUNC){k->index=m->func_count;m->funcs[m->func_count++]=type_at(c,u32(c));}
        else if(k->kind==WASM_KIND_TABLE){uint8_t t=ref_of(c);k->index=m->table_count;m->tables[m->table_count++]=limits_of(c,t,UINT32_MAX);}
        else if(k->kind==WASM_KIND_MEMORY){if(m->memory_count++)bad(c,"only one memory is supported");m->memory=limits_of(c,0,65536);}
        else if(k->kind==WASM_KIND_GLOBAL){uint8_t t=type_of(c),x=byte(c);if(x>1)bad(c,"not a kind of a global");k->index=m->global_count;m->globals[m->global_count++]=(wasm_global_type_t){t,x,{NULL}};}
        else bad(c,"an import of the kind %u is not supported",k->kind);
    }
    m->func_imports=m->func_count;m->table_imports=m->table_count;m->memory_imports=m->memory_count;m->global_imports=m->global_count;
}
static void elements(ctx_t *c){
    wasm_module_t *m=c->m;uint32_t n=count_of(c,2);m->elems=LIST(m->elems,n);
    for(;m->elem_count<n;m->elem_count++){
        wasm_elem_t *e=&m->elems[m->elem_count];uint32_t f=u32(c);if(f>7)bad(c,"not a kind of elements");
        e->mode=f&1?f&2?2:1:0;e->type=WASM_FUNC;if(!(f&1)){if(f&2)e->table=u32(c);if(e->table>=m->table_count)bad(c,"there is no table %u",e->table);e->offset=expr(c,WASM_I32,m->global_count);}
        if(f&3){if(f&4)e->type=ref_of(c);else if(byte(c))bad(c,"not a kind of elements");}
        if(!(f&1)&&m->tables[e->table].type!=e->type)bad(c,"the elements are for another table");
        uint32_t k=e->count=count_of(c,1);if(f&4)e->exprs=LIST(e->exprs,k);else e->funcs=LIST(e->funcs,k);
        for(uint32_t i=0;i<k;i++)if(f&4)e->exprs[i]=expr(c,e->type,m->global_count);else{uint32_t x=u32(c);if(x>=m->func_count)bad(c,"there is no function %u",x);e->funcs[i]=x;c->declared[x]=1;}
    }
}
static void section(ctx_t *c,uint8_t id,const uint8_t **code){
    wasm_module_t *m=c->m;
    switch(id){
    case 1:{uint32_t n=count_of(c,3);m->types=LIST(m->types,n);for(;m->type_count<n;m->type_count++){if(byte(c)!=0x60)bad(c,"only types of functions are supported");uint32_t p=count_of(c,1);const uint8_t *a=c->p;for(uint32_t i=0;i<p;i++)type_of(c);uint32_t r=count_of(c,1);const uint8_t *b=c->p;for(uint32_t i=0;i<r;i++)type_of(c);if(p>1000||r>1000)bad(c,"a function has too many parameters");uint8_t t[2000];memcpy(t,a,p);memcpy(t+p,b,r);m->types[m->type_count]=need(c,(void *)(uintptr_t)wasm_type(t,p,r));}break;}
    case 2:imports(c);break;
    case 3:{uint32_t n=count_of(c,1);if(n>1000000)bad(c,"too many functions");m->funcs=need(c,realloc(m->funcs,(m->func_count+n+1)*sizeof(*m->funcs)));for(uint32_t i=0;i<n;i++)m->funcs[m->func_count++]=type_at(c,u32(c));break;}
    case 4:{uint32_t n=count_of(c,3);m->tables=need(c,realloc(m->tables,(m->table_count+n+1)*sizeof(*m->tables)));for(uint32_t i=0;i<n;i++){uint8_t t=ref_of(c);m->tables[m->table_count++]=limits_of(c,t,UINT32_MAX);}break;}
    case 5:{uint32_t n=count_of(c,2);for(uint32_t i=0;i<n;i++){if(m->memory_count++)bad(c,"only one memory is supported");m->memory=limits_of(c,0,65536);}break;}
    case 6:{uint32_t n=count_of(c,3),had=m->global_count;m->globals=need(c,realloc(m->globals,(had+n+1)*sizeof(*m->globals)));for(uint32_t i=0;i<n;i++){uint8_t t=type_of(c),x=byte(c);if(x>1)bad(c,"not a kind of a global");m->globals[m->global_count]=(wasm_global_type_t){t,x,expr(c,t,m->global_count)};m->global_count++;}break;}
    case 7:{
        uint32_t n=count_of(c,3);m->exports=LIST(m->exports,n);
        for(;m->export_count<n;m->export_count++){wasm_export_t *e=&m->exports[m->export_count];e->name=name_of(c);e->kind=byte(c);e->index=u32(c);uint32_t most=e->kind==WASM_KIND_FUNC?m->func_count:e->kind==WASM_KIND_TABLE?m->table_count:e->kind==WASM_KIND_MEMORY?m->memory_count:e->kind==WASM_KIND_GLOBAL?m->global_count:0;if(e->index>=most)bad(c,"an export of something that isn't there");if(e->kind==WASM_KIND_FUNC)c->declared[e->index]=1;}
        for(uint32_t i=0;i<n&&n<5000;i++)for(uint32_t j=0;j<i;j++)if(m->exports[i].name.n==m->exports[j].name.n&&!memcmp(m->exports[i].name.v,m->exports[j].name.v,m->exports[i].name.n))bad(c,"two exports have one name");
        break;
    }
    case 8:m->start=u32(c);if(m->start>=m->func_count)bad(c,"there is no function to start");if(m->funcs[m->start]->params||m->funcs[m->start]->results)bad(c,"the function to start has parameters");break;
    case 9:elements(c);break;
    case 12:c->has_data_count=1;c->data_count=u32(c);break;
    case 10:*code=c->p;c->p=c->end;break; /* after the rest is known */
    case 11:{uint32_t n=count_of(c,2);m->datas=LIST(m->datas,n);for(;m->data_count<n;m->data_count++){wasm_data_t *d=&m->datas[m->data_count];uint32_t f=u32(c);if(f>2)bad(c,"not a kind of data");d->passive=f==1;if(f==2&&u32(c))bad(c,"only one memory is supported");if(f!=1){if(!m->memory_count)bad(c,"there is no memory");d->offset=expr(c,WASM_I32,m->global_count);}wasm_name_t b=bytes_of(c);d->v=b.v;d->n=b.n;}break;}
    default:bad(c,"the section %u is not known",id);
    }
}
static void module(ctx_t *c){
    static const uint8_t head[]={0,'a','s','m',1,0,0,0},order[]={0,1,2,3,4,5,7,8,9,10,12,13,11};wasm_module_t *m=c->m;const uint8_t *end=c->end,*code=NULL,*code_end=NULL;int last=0;
    if(c->end-c->p<8||memcmp(c->p,head,8))bad(c,"this is not a WebAssembly module");
    c->p+=8;
    while(c->p<end){
        uint8_t id=byte(c);uint32_t n=u32(c);if(n>(size_t)(end-c->p))bad(c,"a section is longer than the module");const uint8_t *next=c->p+n;c->end=next;
        if(!id){wasm_name_t k=name_of(c);m->custom=need(c,realloc(m->custom,(m->custom_count+1)*sizeof(*m->custom)));m->custom[m->custom_count].name=k;m->custom[m->custom_count++].body=(wasm_name_t){c->p,(uint32_t)(next-c->p)};c->p=next;}
        else{
            if(id>12)bad(c,"the section %u is not known",id);if(order[id]<=last)bad(c,"the sections are in the wrong order");last=order[id];
            if(last>5&&!c->declared)c->declared=need(c,calloc(m->func_count+1,1));
            section(c,id,&code);if(id==10)code_end=next;if(c->p!=next)bad(c,"a section has another length");
        }
        c->end=end;
    }
    if(!c->declared)c->declared=need(c,calloc(m->func_count+1,1));
    if(c->has_data_count&&c->data_count!=m->data_count)bad(c,"the count of the data is wrong");
    uint32_t own=m->func_count-m->func_imports,n=0;if(code){c->p=code;c->end=code_end;n=count_of(c,2);}
    if(n!=own)bad(c,"the functions have no code");
    m->code=LIST(m->code,own);
    for(uint32_t i=0;i<own;i++){uint32_t k=u32(c);if(k>(size_t)(code_end-c->p))bad(c,"a function is longer than the module");c->end=c->p+k;function(c,m->funcs[m->func_imports+i],&m->code[i]);if(c->p!=c->end)bad(c,"a function has another length");c->end=code_end;}
    if(c->p!=c->end&&code)bad(c,"a section has another length");
}
wasm_module_t *wasm_compile(const void *b,size_t n,char *error,size_t size){
    wasm_module_t *m=calloc(1,sizeof(*m));ctx_t *c=calloc(1,sizeof(*c));if(m)m->bytes=malloc(n+1);
    if(!m||!c||!m->bytes){snprintf(error,size,"no memory");if(m)free(m->bytes);free(m);free(c);return NULL;}
    m->refs=1;m->start=-1;memcpy(m->bytes,b,n);m->size=n;c->m=m;c->p=c->start=m->bytes;c->end=c->p+n;c->error=error;c->error_size=size;
    int failed=setjmp(c->out);if(!failed)module(c);
    free(c->declared);free(c->locals);free(c->uses);free(c->stack);free(c->blocks);free(c->fixes);free(c->code);free(c);if(failed){wasm_module_free(m);return NULL;}
    return m;
}
void wasm_module_free(wasm_module_t *m){
    if(!m||__atomic_sub_fetch(&m->refs,1,__ATOMIC_ACQ_REL))return;
    if(m->code)for(uint32_t i=0;i<m->func_count-m->func_imports;i++)free(m->code[i].code);
    for(uint32_t i=0;i<m->elem_count;i++){free(m->elems[i].funcs);free(m->elems[i].exprs);}
    free(m->types);free(m->funcs);free(m->imports);free(m->exports);free(m->tables);free(m->globals);free(m->elems);free(m->datas);free(m->code);free(m->custom);free(m->bytes);free(m);
}
