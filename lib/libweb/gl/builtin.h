/* The functions of GLSL; a part of compile.c. */
enum { B_1, B_2, B_3, B_DOT, B_LENGTH, B_DISTANCE, B_NORMALIZE, B_CROSS, B_FACE, B_REFLECT, B_REFRACT, B_RELATION, B_ANY, B_COMPMULT, B_TRANSPOSE, B_INVERSE, B_DET, B_OUTER, B_RADIANS, B_DEGREES, B_FWIDTH, B_BITS, B_MODF, B_PACK, B_SIZE, B_TEX, B_FETCH };
typedef struct { const char *name; uint8_t how,from,args; int f,i,u; } builtin_t; /* from: version; operation for float, int, uint; 0: there is none */
static const builtin_t builtins[]={
    {"radians",B_RADIANS,100,1,0,0,0},{"degrees",B_DEGREES,100,1,0,0,0},{"sin",B_1,100,1,GL_SIN,0,0},{"cos",B_1,100,1,GL_COS,0,0},{"tan",B_1,100,1,GL_TAN,0,0},{"asin",B_1,100,1,GL_ASIN,0,0},{"acos",B_1,100,1,GL_ACOS,0,0},{"atan",B_1,100,1,GL_ATAN,0,0},{"atan",B_2,100,2,GL_ATAN2,0,0},
    {"sinh",B_1,200,1,GL_SINH,0,0},{"cosh",B_1,200,1,GL_COSH,0,0},{"tanh",B_1,200,1,GL_TANH,0,0},{"asinh",B_1,200,1,GL_ASINH,0,0},{"acosh",B_1,200,1,GL_ACOSH,0,0},{"atanh",B_1,200,1,GL_ATANH,0,0},
    {"pow",B_2,100,2,GL_POW,0,0},{"exp",B_1,100,1,GL_EXP,0,0},{"log",B_1,100,1,GL_LOG,0,0},{"exp2",B_1,100,1,GL_EXP2,0,0},{"log2",B_1,100,1,GL_LOG2,0,0},{"sqrt",B_1,100,1,GL_SQRT,0,0},{"inversesqrt",B_1,100,1,GL_RSQRT,0,0},
    {"abs",B_1,100,1,GL_ABS,GL_IABS,0},{"sign",B_1,100,1,GL_SIGN,GL_ISIGN,0},{"floor",B_1,100,1,GL_FLOOR,0,0},{"ceil",B_1,100,1,GL_CEIL,0,0},{"fract",B_1,100,1,GL_FRACT,0,0},{"trunc",B_1,200,1,GL_TRUNC,0,0},{"round",B_1,200,1,GL_ROUND,0,0},{"roundEven",B_1,200,1,GL_ROUND,0,0},
    {"mod",B_2,100,2,GL_MOD,0,0},{"min",B_2,100,2,GL_MIN,GL_IMIN,GL_UMIN},{"max",B_2,100,2,GL_MAX,GL_IMAX,GL_UMAX},{"clamp",B_3,100,3,GL_CLAMP,GL_IMAX,GL_UMAX},{"mix",B_3,100,3,GL_MIX,0,0},{"step",B_2,100,2,GL_STEP,0,0},{"smoothstep",B_3,100,3,GL_SMOOTH,0,0},
    {"isnan",B_1,200,1,GL_ISNAN,0,0},{"isinf",B_1,200,1,GL_ISINF,0,0},{"dFdx",B_1,100,1,GL_DDX,0,0},{"dFdy",B_1,100,1,GL_DDY,0,0},{"fwidth",B_FWIDTH,100,1,0,0,0},
    {"floatBitsToInt",B_BITS,200,1,GL_T_INT,0,0},{"floatBitsToUint",B_BITS,200,1,GL_T_UINT,0,0},{"intBitsToFloat",B_BITS,200,1,GL_T_FLOAT,0,0},{"uintBitsToFloat",B_BITS,200,1,GL_T_FLOAT,0,0},{"modf",B_MODF,200,2,0,0,0},
    {"length",B_LENGTH,100,1,0,0,0},{"distance",B_DISTANCE,100,2,0,0,0},{"dot",B_DOT,100,2,0,0,0},{"cross",B_CROSS,100,2,0,0,0},{"normalize",B_NORMALIZE,100,1,0,0,0},{"faceforward",B_FACE,100,3,0,0,0},{"reflect",B_REFLECT,100,2,0,0,0},{"refract",B_REFRACT,100,3,0,0,0},
    {"matrixCompMult",B_COMPMULT,100,2,0,0,0},{"transpose",B_TRANSPOSE,200,1,0,0,0},{"inverse",B_INVERSE,200,1,0,0,0},{"determinant",B_DET,200,1,0,0,0},{"outerProduct",B_OUTER,200,2,0,0,0},
    {"lessThan",B_RELATION,100,2,GL_LT,GL_ILT,GL_ULT},{"lessThanEqual",B_RELATION,100,2,GL_LE,GL_ILE,GL_ULE},{"greaterThan",B_RELATION,100,2,-GL_LT,-GL_ILT,-GL_ULT},{"greaterThanEqual",B_RELATION,100,2,-GL_LE,-GL_ILE,-GL_ULE},{"equal",B_RELATION,100,2,GL_EQ,GL_IEQ,GL_IEQ},{"notEqual",B_RELATION,100,2,GL_NE,GL_INE,GL_INE},
    {"any",B_ANY,100,1,GL_ANY,0,0},{"all",B_ANY,100,1,GL_ALL,0,0},{"not",B_ANY,100,1,GL_NOT,0,0},
    {"packSnorm2x16",B_PACK,200,1,0,0,0},{"unpackSnorm2x16",B_PACK,200,1,1,0,0},{"packUnorm2x16",B_PACK,200,1,2,0,0},{"unpackUnorm2x16",B_PACK,200,1,3,0,0},{"packHalf2x16",B_PACK,200,1,4,0,0},{"unpackHalf2x16",B_PACK,200,1,5,0,0},
    {"textureSize",B_SIZE,200,2,0,0,0}};
/* texture functions: from the version, to which, flags, divided by the last coordinate, the form for the old ones, the extension they need */
static const struct { const char *name; uint16_t from,to; uint8_t flags,proj,form; uint8_t x; } lookups[]={
    {"texture2D",100,299,0,0,GL_S_2D,0},{"texture2DProj",100,299,0,1,GL_S_2D,0},{"textureCube",100,299,0,0,GL_S_CUBE,0},{"texture2DLod",100,299,GL_TEX_LOD,0,GL_S_2D,128},{"texture2DProjLod",100,299,GL_TEX_LOD,1,GL_S_2D,128},{"textureCubeLod",100,299,GL_TEX_LOD,0,GL_S_CUBE,128},
    {"texture2DLodEXT",100,299,GL_TEX_LOD,0,GL_S_2D,GL_X_LOD},{"texture2DProjLodEXT",100,299,GL_TEX_LOD,1,GL_S_2D,GL_X_LOD},{"textureCubeLodEXT",100,299,GL_TEX_LOD,0,GL_S_CUBE,GL_X_LOD},{"texture2DGradEXT",100,299,GL_TEX_GRAD,0,GL_S_2D,GL_X_LOD},{"texture2DProjGradEXT",100,299,GL_TEX_GRAD,1,GL_S_2D,GL_X_LOD},{"textureCubeGradEXT",100,299,GL_TEX_GRAD,0,GL_S_CUBE,GL_X_LOD},
    {"texture",300,999,0,0,9,0},{"textureProj",300,999,0,1,9,0},{"textureLod",300,999,GL_TEX_LOD,0,9,0},{"textureProjLod",300,999,GL_TEX_LOD,1,9,0},{"textureGrad",300,999,GL_TEX_GRAD,0,9,0},{"textureProjGrad",300,999,GL_TEX_GRAD,1,9,0},
    {"textureOffset",300,999,GL_TEX_OFFSET,0,9,0},{"textureProjOffset",300,999,GL_TEX_OFFSET,1,9,0},{"textureLodOffset",300,999,GL_TEX_LOD|GL_TEX_OFFSET,0,9,0},{"textureProjLodOffset",300,999,GL_TEX_LOD|GL_TEX_OFFSET,1,9,0},{"textureGradOffset",300,999,GL_TEX_GRAD|GL_TEX_OFFSET,0,9,0},{"textureProjGradOffset",300,999,GL_TEX_GRAD|GL_TEX_OFFSET,1,9,0},
    {"texelFetch",300,999,GL_TEX_FETCH|GL_TEX_LOD,0,9,0},{"texelFetchOffset",300,999,GL_TEX_FETCH|GL_TEX_LOD|GL_TEX_OFFSET,0,9,0}};

static int lookup(comp_t *c,const gl_token_t *name,val_t *v,int n,val_t *o){
    for(size_t i=0;i<sizeof(lookups)/sizeof(*lookups);i++){
        if(!is(name,lookups[i].name)||c->t.version<lookups[i].from||c->t.version>lookups[i].to)continue;
        if(n<2||v[0].t.base!=GL_T_SAMPLER||v[0].t.array>=0)return 0;
        int flags=lookups[i].flags,form=v[0].t.sampler&3,shadow=v[0].t.sampler&GL_S_SHADOW,x=lookups[i].x,at=2;if(lookups[i].form!=9&&form!=lookups[i].form)return 0;
        if(x&&!(x==128&&!c->s->fragment)&&!(c->t.extensions&(unsigned)(x&127)))bad(c,"'%s' needs an extension",lookups[i].name);
        int dims=form==GL_S_2D?2:3,need=dims+(shadow?1:0),grad=form==GL_S_ARRAY?2:dims,have=v[1].t.rows,p=load(c,&v[1]);if(form==GL_S_2D&&shadow)need=3;
        if(!plain(v[1].t)||v[1].t.cols>1||v[1].t.base!=(flags&GL_TEX_FETCH?GL_T_INT:GL_T_FLOAT))return 0;
        if(lookups[i].proj){if(have<=need&&!(have==need+1))return 0;if(have!=need+1&&!(have==4&&need==2))return 0;p=op2(c,GL_DIV,need,p,p+have-1,2);}else if(have!=need)return 0;
        int extra=0;
        if(flags&GL_TEX_LOD){if(at>=n||!scalar(v[at].t))return 0;extra=load(c,&v[at++]);}
        if(flags&GL_TEX_GRAD){if(at+1>=n||gl_type_size(v[at].t)!=grad||gl_type_size(v[at+1].t)!=grad)return 0;int a=load(c,&v[at]),b=load(c,&v[at+1]),from[6];for(int k=0;k<grad;k++){from[k]=a+k;from[grad+k]=b+k;}extra=alloc(c,6);for(int k=0;k<2*grad;k++)copy(c,extra+(k>=grad&&grad==2?k+(need>3||form==GL_S_ARRAY?1:0):k),from[k],1,0);at+=2;}
        int word_=flags|v[0].t.sampler<<GL_TEX_FORM;
        if(flags&GL_TEX_OFFSET){if(at>=n)return 0;int k=load(c,&v[at]),m=gl_type_size(v[at].t);if(!(k&K)||v[at].t.base!=GL_T_INT)bad(c,"the offset must be constant");for(int q=0;q<m;q++)word_|=((int)known(c,k,q)&15)<<(GL_TEX_OX+4*q);at++;}
        if(at<n){if(flags&(GL_TEX_LOD|GL_TEX_GRAD)||!scalar(v[at].t)||v[at].t.base!=GL_T_FLOAT||!c->s->fragment)return 0;extra=load(c,&v[at++]);word_|=GL_TEX_BIAS;}
        else if(!(flags&(GL_TEX_LOD|GL_TEX_GRAD))&&!c->s->fragment){extra=kf(c,0);word_|=GL_TEX_LOD;}
        if(at!=n)return 0;
        if(p&K){int d=alloc(c,need);copy(c,d,p,need,0);p=d;}
        val_t s=v[0];int unit=load(c,&s);c->s->derivatives=1;
        int r=result(c,(gl_ins_t){.op=GL_TEX,.n=(uint8_t)need,.a=p,.b=unit,.c=extra,.x=word_});
        *o=rvalue(shadow?FLOAT:vec(v[0].t.sampler&GL_S_INT?GL_T_INT:v[0].t.sampler&GL_S_UINT?GL_T_UINT:GL_T_FLOAT,4),r);return 1;
    }
    return 0;
}
static int builtin(comp_t *c,const gl_token_t *name,val_t *v,int n,val_t *o){
    if(lookup(c,name,v,n,o))return 1;
    for(size_t i=0;i<sizeof(builtins)/sizeof(*builtins);i++){
        const builtin_t *b=&builtins[i];if(b->args!=n||!is(name,b->name)||(b->from>100&&c->t.version<300))continue;
        if(b->how==B_SIZE){
            if(v[0].t.base!=GL_T_SAMPLER||!scalar(v[1].t)||v[1].t.base!=GL_T_INT)return 0;
            int form=v[0].t.sampler&3,k=form==GL_S_2D||form==GL_S_CUBE?2:3;val_t s=v[0];*o=rvalue(vec(GL_T_INT,k),alloc(c,3));put(c,(gl_ins_t){.op=GL_TEXSIZE,.n=(uint8_t)k,.d=o->reg,.a=load(c,&v[1]),.b=load(c,&s)});return 1;
        }
        int r[3]={0},size[3]={0},most=0;val_t out=v[n-1];
        for(int k=0;k<n;k++){if(!plain(v[k].t))return 0;size[k]=v[k].t.cols*v[k].t.rows;if(b->how==B_MODF&&k==1){if(!v[1].var)return 0;continue;}r[k]=load(c,&v[k]);if(size[k]>size[most])most=k;}
        gl_type_t t=v[most].t;int m=size[most],flat=0,base=t.base;for(int k=0;k<n;k++){if(size[k]==1&&m>1)flat|=1<<k;}
        int f=base==GL_T_FLOAT,op=base==GL_T_FLOAT?b->f:base==GL_T_INT?b->i:base==GL_T_UINT?b->u:0;
        int alike=1;for(int k=0;k<n;k++)if(size[k]!=m||v[k].t.base!=base||v[k].t.cols>1)alike=0;
        switch(b->how){
        case B_1:if(!op||t.cols>1)return 0;if(op==GL_DDX||op==GL_DDY){if(!c->s->fragment||(c->t.version<300&&!(c->t.extensions&GL_X_DERIVATIVES)))bad(c,"derivatives need an extension");c->s->derivatives=1;}
            *o=rvalue(op==GL_ISNAN||op==GL_ISINF?vec(GL_T_BOOL,t.rows):t,op1(c,op,m,r[0]));return 1;
        case B_2:if(!op||v[0].t.base!=base||v[1].t.base!=base||(size[0]!=m&&size[0]!=1)||(size[1]!=m&&size[1]!=1)||(size[0]!=size[1]&&size[b->f==GL_STEP?1:0]!=m))return 0;*o=rvalue(t,op2(c,op,m,r[0],r[1],flat));return 1;
        case B_3:
            if(b->f==GL_MIX&&v[2].t.base==GL_T_BOOL){if(c->t.version<300||size[0]!=size[1]||size[0]!=size[2]||v[0].t.base!=v[1].t.base)return 0;*o=rvalue(v[0].t,op3(c,GL_SELECT,m,r[1],r[0],r[2],0));return 1;}
            for(int k=0;k<3;k++)if(v[k].t.base!=base||(size[k]!=m&&size[k]!=1))return 0;
            if(!op||(b->f==GL_SMOOTH?size[2]!=m||size[0]!=size[1]:b->f==GL_MIX?size[0]!=m||size[1]!=m:size[0]!=m||size[1]!=size[2]))return 0;
            if(!f){int q=op2(c,op,m,r[0],r[1],flat);*o=rvalue(t,op2(c,base==GL_T_INT?GL_IMIN:GL_UMIN,m,q,r[2],flat>>1&2));return 1;}
            *o=rvalue(t,op3(c,op,m,r[0],r[1],r[2],flat));return 1;
        case B_DOT:if(!alike||!f)return 0;*o=rvalue(FLOAT,op2(c,GL_DOT,m,r[0],r[1],0));return 1;
        case B_LENGTH:if(!f||t.cols>1)return 0;*o=rvalue(FLOAT,op1(c,GL_LENGTH,m,r[0]));return 1;
        case B_DISTANCE:if(!alike||!f)return 0;*o=rvalue(FLOAT,op1(c,GL_LENGTH,m,op2(c,GL_SUB,m,r[0],r[1],0)));return 1;
        case B_NORMALIZE:if(!f||t.cols>1)return 0;*o=rvalue(t,op1(c,GL_NORMALIZE,m,r[0]));return 1;
        case B_CROSS:if(!alike||!f||m!=3)return 0;*o=rvalue(t,op2(c,GL_CROSS,3,r[0],r[1],0));return 1;
        case B_FACE:{if(!alike||!f)return 0;int k=op2(c,GL_LT,1,op2(c,GL_DOT,m,r[2],r[1],0),kf(c,0),0);*o=rvalue(t,op3(c,GL_SELECT,m,r[0],op1(c,GL_NEG,m,r[0]),k,4));return 1;}
        case B_REFLECT:{if(!alike||!f)return 0;int k=op2(c,GL_MUL,1,op2(c,GL_DOT,m,r[1],r[0],0),kf(c,-2),0);*o=rvalue(t,op3(c,GL_MAD,m,r[1],k,r[0],m>1?2:0));return 1;}
        case B_REFRACT:{
            if(!f||size[0]!=size[1]||size[2]!=1)return 0;
            int d=op2(c,GL_DOT,m,r[1],r[0],0),one=kf(c,1),k=op2(c,GL_SUB,1,one,op2(c,GL_MUL,1,op2(c,GL_MUL,1,r[2],r[2],0),op2(c,GL_SUB,1,one,op2(c,GL_MUL,1,d,d,0),0),0),0),w=m>1?2:0;
            int e=op2(c,GL_ADD,1,op2(c,GL_MUL,1,r[2],d,0),op1(c,GL_SQRT,1,op2(c,GL_MAX,1,k,kf(c,0),0)),0),q=op2(c,GL_SUB,m,op2(c,GL_MUL,m,r[0],r[2],w),op2(c,GL_MUL,m,r[1],e,w),0);
            *o=rvalue(v[0].t,op3(c,GL_SELECT,m,kf(c,0),q,op2(c,GL_LT,1,k,kf(c,0),0),m>1?5:0));return 1;}
        case B_RELATION:{if(base==GL_T_BOOL)op=b->i==GL_IEQ||b->i==GL_INE?b->i:0;if(!alike||!op||m<2)return 0;*o=rvalue(vec(GL_T_BOOL,m),op<0?op2(c,-op,m,r[1],r[0],0):op2(c,op,m,r[0],r[1],0));return 1;}
        case B_ANY:if(base!=GL_T_BOOL)return 0;*o=rvalue(b->f==GL_NOT?t:BOOL,op1(c,b->f,m,r[0]));return 1;
        case B_COMPMULT:if(!same_type(v[0].t,v[1].t)||!f)return 0;*o=rvalue(t,op2(c,GL_MUL,m,r[0],r[1],0));return 1;
        case B_TRANSPOSE:{if(t.cols<2)return 0;int from[16];for(int q=0;q<t.rows;q++)for(int k=0;k<t.cols;k++)from[q*t.cols+k]=r[0]+k*t.rows+q;gl_type_t w=t;w.cols=t.rows;w.rows=t.cols;*o=rvalue(w,gather(c,m,from));return 1;}
        case B_INVERSE:if(t.cols<2||t.cols!=t.rows)return 0;*o=rvalue(t,result(c,(gl_ins_t){.op=GL_INVERSE,.n=(uint8_t)m,.a=r[0],.x=t.cols}));return 1;
        case B_DET:if(t.cols<2||t.cols!=t.rows)return 0;*o=rvalue(FLOAT,result(c,(gl_ins_t){.op=GL_DET,.n=1,.a=r[0],.x=t.cols}));return 1;
        case B_OUTER:{if(!f||v[0].t.cols>1||v[1].t.cols>1)return 0;gl_type_t w=v[0].t;w.cols=v[1].t.rows;*o=rvalue(w,result(c,(gl_ins_t){.op=GL_MATMUL,.n=(uint8_t)(w.cols*w.rows),.a=r[0],.b=r[1],.x=w.cols|w.rows<<4|1<<8}));return 1;}
        case B_RADIANS:case B_DEGREES:if(!f)return 0;*o=rvalue(t,op2(c,GL_MUL,m,r[0],kf(c,b->how==B_RADIANS?0.01745329252f:57.295779513f),m>1?2:0));return 1;
        case B_FWIDTH:if(!f||!c->s->fragment||(c->t.version<300&&!(c->t.extensions&GL_X_DERIVATIVES)))return 0;c->s->derivatives=1;*o=rvalue(t,op2(c,GL_ADD,m,op1(c,GL_ABS,m,op1(c,GL_DDX,m,r[0])),op1(c,GL_ABS,m,op1(c,GL_DDY,m,r[0])),0));return 1;
        case B_BITS:if((b->f==GL_T_FLOAT)==f)return 0;t.base=(uint8_t)b->f;*o=rvalue(t,r[0]);return 1;
        case B_MODF:{if(!f||!same_type(v[0].t,out.t))return 0;int k=op1(c,GL_TRUNC,m,r[0]),q=op2(c,GL_SUB,m,r[0],k,0);assign(c,&out,k);*o=rvalue(v[0].t,q);return 1;}
        case B_PACK:{int un=b->f&1;if(un?!scalar(t)||base!=GL_T_UINT:!f||m!=2)return 0;*o=rvalue(un?vec(GL_T_FLOAT,2):UINT,result(c,(gl_ins_t){.op=GL_PACK,.n=1,.a=r[0],.x=b->f}));return 1;}
        }
        return 0;
    }
    return 0;
}
