#ifndef WEB_WASM_H
#define WEB_WASM_H
/* WebAssembly: compile.c checks a module and turns it into code for the
 * interpreter of run.c. The objects of JavaScript are script/wasm.c.
 *
 * The code is a list of 32-bit words: an instruction, then the numbers of
 * slots of the frame it works on. A frame has the locals first, then the
 * stack of the function; the arguments of a call are where the frame of the
 * callee begins, so nothing is copied. Values of locals and constants are
 * used where they are instead of going over the stack. */
#include <stddef.h>
#include <stdint.h>

typedef union { uint32_t i; int32_t s; uint64_t l; int64_t sl; float f; double d; void *p; } wasm_slot_t;
enum { WASM_I32=0x7f, WASM_I64=0x7e, WASM_F32=0x7d, WASM_F64=0x7c, WASM_FUNC=0x70, WASM_EXTERN=0x6f };
enum { WASM_KIND_FUNC, WASM_KIND_TABLE, WASM_KIND_MEMORY, WASM_KIND_GLOBAL };
#define WASM_PAGE 65536u
#define WASM_MOST_PAGES 32768u /* what a memory may grow to here */
#define WASM_NO_MAX UINT64_MAX
typedef struct { uint32_t params,results; uint8_t *t; } wasm_type_t; /* t: the types of the parameters, then of the results; equal types are one object */
typedef struct { int32_t *code; uint32_t params,locals,slots; } wasm_code_t; /* locals: with the parameters */
typedef struct { uint8_t type; uint64_t min,max; } wasm_limits_t;
typedef struct { const uint8_t *v; uint32_t n; } wasm_name_t;
typedef struct { const uint8_t *at; } wasm_expr_t; /* checked already */
typedef struct { wasm_name_t module,name; uint8_t kind; uint32_t index; } wasm_import_t;
typedef struct { wasm_name_t name; uint8_t kind; uint32_t index; } wasm_export_t;
typedef struct { uint8_t type,mutable_; wasm_expr_t init; } wasm_global_type_t;
typedef struct { uint8_t mode,type; uint32_t table,count; wasm_expr_t offset; uint32_t *funcs; wasm_expr_t *exprs; } wasm_elem_t; /* mode: 0 into a table at the start, 1 for table.init, 2 only declared; funcs or exprs */
typedef struct { uint8_t passive; wasm_expr_t offset; const uint8_t *v; uint32_t n; } wasm_data_t;
typedef struct {
    int refs; uint8_t *bytes; size_t size;
    const wasm_type_t **types,**funcs; uint32_t type_count,func_count,func_imports; /* funcs: the types of all functions, imported ones first */
    wasm_import_t *imports; uint32_t import_count; wasm_export_t *exports; uint32_t export_count;
    wasm_limits_t *tables; uint32_t table_count,table_imports; wasm_limits_t memory; uint32_t memory_count,memory_imports;
    wasm_global_type_t *globals; uint32_t global_count,global_imports; int64_t start;
    wasm_elem_t *elems; uint32_t elem_count; wasm_data_t *datas; uint32_t data_count; wasm_code_t *code; /* of the functions that aren't imported */
    struct { wasm_name_t name,body; } *custom; uint32_t custom_count;
} wasm_module_t;
wasm_module_t *wasm_compile(const void *,size_t,char *error,size_t n); /* copies the bytes; NULL: not valid, why is in error */
void wasm_module_free(wasm_module_t *); /* counts refs */
const wasm_type_t *wasm_type(const uint8_t *t,uint32_t params,uint32_t results); /* the one object for it; never freed */

/* ---- running ---- */
typedef struct wasm_instance wasm_instance_t;
typedef struct wasm_func { const wasm_type_t *type; wasm_instance_t *inst; const wasm_code_t *code; void *host,*object; } wasm_func_t; /* code NULL: a function of JavaScript; object: its value there */
typedef struct { uint8_t *v; uint64_t pages,max; void *owner; } wasm_memory_t;
typedef struct { uint8_t type; wasm_slot_t *v; uint64_t count,max; void *owner; } wasm_table_t;
typedef struct { uint8_t type,mutable_; wasm_slot_t v; void *owner; } wasm_global_t;
struct wasm_instance { wasm_module_t *module; wasm_func_t **funcs,*own; wasm_table_t **tables; wasm_memory_t *memory; wasm_global_t **globals; uint8_t *dropped_elems,*dropped_datas; void *owner; };
typedef struct wasm_machine { /* one for each thread with scripts */
    wasm_slot_t *stack,*end; uint64_t size; int depth; void *ctx;
    int (*call)(struct wasm_machine *,wasm_func_t *,wasm_slot_t *at); /* a function of JavaScript: the results come where the arguments were; not 0: it threw */
    void (*moved)(struct wasm_machine *,wasm_memory_t *); /* it grew: old addresses are not valid */
    int (*stop)(struct wasm_machine *); /* asked now and then */
    void (*table_get)(struct wasm_machine *,wasm_table_t *,uint64_t i,wasm_slot_t *); void (*table_set)(struct wasm_machine *,wasm_table_t *,uint64_t i,wasm_slot_t); /* references are kept by who holds them */
    void (*global_get)(struct wasm_machine *,wasm_global_t *,wasm_slot_t *); void (*global_set)(struct wasm_machine *,wasm_global_t *,wasm_slot_t);
} wasm_machine_t;
/* What a run ends with; WASM_THREW: the exception is set already. */
enum { WASM_OK, WASM_THREW, WASM_UNREACHABLE, WASM_MEMORY_BOUNDS, WASM_TABLE_BOUNDS, WASM_NULL_CALL, WASM_TYPE_CALL, WASM_DIVIDE, WASM_OVERFLOW, WASM_CONVERT, WASM_STACK, WASM_STOPPED };
const char *wasm_trap_text(int);
int wasm_run(wasm_machine_t *,wasm_func_t *,wasm_slot_t *at); /* arguments and results at `at`, a place in the stack of the machine */
int64_t wasm_memory_grow(wasm_machine_t *,wasm_memory_t *,uint64_t pages); int64_t wasm_table_grow(wasm_machine_t *,wasm_table_t *,uint64_t n,wasm_slot_t); /* the size before; -1: it can't */
int wasm_memory_init(wasm_instance_t *,uint32_t data,uint32_t to,uint32_t from,uint32_t n); int wasm_table_init(wasm_machine_t *,wasm_instance_t *,uint32_t table,uint32_t elem,uint32_t to,uint32_t from,uint32_t n);
wasm_slot_t wasm_eval(wasm_machine_t *,wasm_instance_t *,wasm_expr_t);

/* ---- instructions ----
 * 0x45..0xc4 are the numbers of WebAssembly: to, a[, b]. Of whole numbers
 * there are more forms: +0x100 b is a constant in the code; comparisons
 * +0x200 a, b, distance: jumps when it is true; +0x300 the same with a
 * constant. Distances are from the start of the instruction. */
enum { OP_K=0x100, OP_JUMP=0x200, OP_COUNT=0x400,
    OP_TRAP=0, OP_CONST32, OP_CONST64, OP_COPY, OP_GO, OP_GO_IF, OP_GO_NOT, OP_TABLE, OP_RETURN, OP_RETURN1, OP_RETURNS, OP_CALL, OP_CALL_REF, OP_TAIL, OP_TAIL_REF, OP_SELECT,
    OP_GLOBAL_GET, OP_GLOBAL_SET, OP_GLOBAL_GET_REF, OP_GLOBAL_SET_REF, OP_TABLE_GET, OP_TABLE_SET, OP_TABLE_SIZE, OP_TABLE_GROW, OP_TABLE_FILL, OP_TABLE_COPY, OP_TABLE_INIT, OP_ELEM_DROP,
    OP_MEMORY_SIZE, OP_MEMORY_GROW, OP_MEMORY_FILL, OP_MEMORY_COPY, OP_MEMORY_INIT, OP_DATA_DROP, OP_REF_NULL, OP_REF_IS_NULL, OP_REF_FUNC,
    OP_SAT=0xc8, /* 8 forms */ OP_LOAD=0xd0, /* as 0x28..0x3e of WebAssembly */ };
#endif
