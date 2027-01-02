#ifndef WEB_GL_SHADER_H
#define WEB_GL_SHADER_H
/* Shaders of WebGL: GLSL ES 1.00 and 3.00 to a code that works on GL_LANES
 * vertices or pixels at once. lex.c: the preprocessor; compile.c: text to
 * code; run.c: the code. Every component of a value has a register of its
 * own, calls are put in place, so the code knows only loops and branches,
 * which work with a mask of the lanes that take part. */
#include "../base/arena.h"
#include <stddef.h>
#include <stdint.h>

#define GL_LANES 32 /* a block of 8 x 4 pixels: whole quads, for the derivatives */
typedef union { float f[GL_LANES]; int32_t i[GL_LANES]; uint32_t u[GL_LANES]; } __attribute__((aligned(64))) gl_lane_t;

enum { GL_T_VOID, GL_T_FLOAT, GL_T_INT, GL_T_UINT, GL_T_BOOL, GL_T_SAMPLER, GL_T_STRUCT };
enum { GL_S_2D, GL_S_CUBE, GL_S_3D, GL_S_ARRAY, GL_S_SHADOW=4, GL_S_INT=8, GL_S_UINT=16 }; /* of a sampler: form and flags */
struct gl_struct;
typedef struct { uint8_t base,cols,rows,sampler; int array,more; const struct gl_struct *s; } gl_type_t; /* a matrix has cols>1; array: -1 none, 0 not said yet; more: the length of the arrays in the array, -1 none */
typedef struct { const char *name; gl_type_t type; int at; } gl_field_t;
typedef struct gl_struct { const char *name; gl_field_t *fields; int count,size; } gl_struct_t;

/* n: how many registers in a row; flat: bit 0..2: a, b, c is one register for all of them. */
typedef struct { uint16_t op; uint8_t n,flat; int32_t d,a,b,c,x; } gl_ins_t;
enum { GL_NOP, GL_MOV, GL_MOVM /* masked */, GL_LOADX /* d[n] = a[b+..], x: registers that may be read */, GL_STOREX /* d[c+..] = a, masked */,
    GL_ADD, GL_SUB, GL_MUL, GL_DIV, GL_MOD, GL_MIN, GL_MAX, GL_POW, GL_ATAN2, GL_STEP, GL_MAD,
    GL_NEG, GL_ABS, GL_SIGN, GL_FLOOR, GL_CEIL, GL_TRUNC, GL_ROUND, GL_FRACT, GL_SQRT, GL_RSQRT, GL_SIN, GL_COS, GL_TAN, GL_ASIN, GL_ACOS, GL_ATAN, GL_SINH, GL_COSH, GL_TANH, GL_ASINH, GL_ACOSH, GL_ATANH, GL_EXP, GL_LOG, GL_EXP2, GL_LOG2,
    GL_CLAMP, GL_MIX, GL_SMOOTH, GL_DOT, GL_LENGTH, GL_NORMALIZE, GL_CROSS, GL_MATMUL /* x: columns of d, rows of d, common, from the low bytes */, GL_DET, GL_INVERSE /* x: size */,
    GL_LT, GL_LE, GL_EQ, GL_NE, GL_ILT, GL_ILE, GL_IEQ, GL_INE, GL_ULT, GL_ULE, GL_ANY, GL_ALL, GL_ISNAN, GL_ISINF,
    GL_IADD, GL_ISUB, GL_IMUL, GL_IDIV, GL_IMOD, GL_UDIV, GL_UMOD, GL_INEG, GL_IABS, GL_ISIGN, GL_IMIN, GL_IMAX, GL_UMIN, GL_UMAX, GL_AND, GL_OR, GL_XOR, GL_NOT, GL_SHL, GL_SHR, GL_USHR,
    GL_F2I, GL_F2U, GL_I2F, GL_U2F, GL_B2F, GL_B2I, GL_F2B, GL_I2B, GL_SELECT /* d = c ? a : b */,
    GL_DDX, GL_DDY, GL_TEX /* d[4]; a: coordinates; b: the sampler; c: bias, lod or gradients; x: GL_TEX_ flags, n: coordinates */, GL_TEXSIZE, GL_PACK /* x: kind */,
    GL_IF /* a; x: where the lanes that are left go on */, GL_ELSE, GL_END, GL_LOOP, GL_AGAIN /* x: to the start */, GL_BREAK, GL_CONTINUE, GL_NEXT /* those that continued come back */, GL_BREAKIF /* not a; x: after the loop */, GL_CALL, GL_RETURN, GL_CALLED, GL_DISCARD, GL_STOP };
enum { GL_TEX_BIAS=1, GL_TEX_LOD=2, GL_TEX_GRAD=4, GL_TEX_FETCH=8, GL_TEX_OFFSET=16, GL_TEX_FORM=8 /* shift: GL_S_* of the sampler */, GL_TEX_OX=16, GL_TEX_OY=20, GL_TEX_OZ=24 /* shifts: 4 bits each, signed */ };

enum { GL_V_UNIFORM, GL_V_IN, GL_V_OUT };
typedef struct { const char *name; gl_type_t type; int reg,location; uint8_t flat,used,centroid,precision; int block; } gl_var_t; /* of the interface; block: index of a uniform block or -1 */
typedef struct { const char *name,*instance; int first,count,array; } gl_block_t; /* its members are uniforms; array: how many of it, -1: none (then name is the whole block) */
typedef struct {
    web_arena_t arena; int fragment,version; char *log; /* log: NULL after success */
    gl_ins_t *code; size_t count;
    int regs,consts; gl_lane_t *values; /* consts registers from regs-consts on have these values */
    gl_var_t *uniforms,*ins,*outs; int uniform_count,in_count,out_count; gl_block_t *blocks; int block_count;
    /* registers of the built-in variables; -1: not used */
    int position,point_size,vertex_id,instance_id,coord,facing,point,color,depth; int colors; /* colors: how many of gl_FragData */
    uint8_t discards,derivatives;
} gl_shader_t;
gl_shader_t *gl_shader_compile(const char *text,int fragment,unsigned extensions,int max_outputs); /* NULL only without memory; look at log */
enum { GL_X_DERIVATIVES=1, GL_X_DEPTH=2, GL_X_LOD=4, GL_X_BUFFERS=8 };
void gl_shader_free(gl_shader_t *);
int gl_type_size(gl_type_t); /* registers */

struct gl_sampler_view; /* texture.c */
typedef struct {
    gl_lane_t *r; const struct gl_sampler_view *units; uint32_t alive[GL_LANES]; /* the lanes that take part (all bits) and, after discard, those left */
    void *stack; size_t stack_room;
} gl_run_t;
void gl_run(const gl_ins_t *,gl_run_t *);
void gl_sample(const struct gl_sampler_view *,const gl_ins_t *,gl_run_t *); /* GL_TEX */
void gl_sample_size(const struct gl_sampler_view *,const gl_ins_t *,gl_run_t *);

/* ---- lex.c ---- */
enum { TK_END, TK_NAME, TK_INT, TK_UINT, TK_FLOAT, TK_OP };
typedef struct { uint8_t type,space; int op,line; const char *s; uint32_t n; union { double f; uint32_t u; } v; } gl_token_t; /* op: the characters, the first in the low byte; space: one before it */
typedef struct { gl_token_t *v; size_t count,room; int version; char error[200]; unsigned extensions; } gl_tokens_t;
int gl_lex(const char *text,web_arena_t *,unsigned extensions,int fragment,gl_tokens_t *); /* 0: see error; free v */
#endif
