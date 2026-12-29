#ifndef AML_INTERNAL_H
#define AML_INTERNAL_H
#include <drivers/aml.h>
#include <shared/string.h>
#include <mm/kheap.h>

#define AML_PATH AML_NAME_MAX
#define AML_NODES 8192
#define AML_DEPTH 8
/* Independent execution nesting budget; frames and method argument arrays
 * live in the heap. Definition parsing retains the smaller nesting bound. */
#define AML_EXEC_DEPTH 24
#define AML_BUDGET 10000
struct aml_cursor { const uint8_t *p, *end; };
enum aml_kind { AML_SCOPE, AML_DATA, AML_METHOD, AML_ALIAS, AML_OPAQUE, AML_REGION, AML_FIELD, AML_DEVICE };
struct aml_node {
    struct aml_node *next;
    char path[AML_PATH];
    char scope[AML_PATH];
    enum aml_kind kind;
    uint8_t flags;
    struct aml_value value;
    const uint8_t *code;
    size_t length;
    char alias[AML_PATH];
    uint64_t bit_offset, bit_length;
    uint8_t space, access, attribute, access_length;
    const uint8_t *region_length_code;
    size_t region_length_size;
};
struct aml_package_object {
    struct aml_package_object *next;
    unsigned count;
    struct aml_value items[];
};
struct aml_buffer_object {
    struct aml_buffer_object *next;
    size_t size;
    uint8_t bytes[];
};
struct aml_exec {
    unsigned budget, depth;
    const struct aml_region_io *io;
    struct aml_package_object *packages;
    unsigned package_cells;
    struct aml_buffer_object *buffers;
    size_t buffer_bytes;
};
#define AML_LOCAL_NAMES 16
struct aml_local_name {
    char name[5];
    struct aml_value value;
};
struct aml_frame {
    struct aml_value locals[8], args[7];
    const char *scope;
    unsigned named_count;
    struct aml_local_name named[AML_LOCAL_NAMES];
};
extern uint64_t aml_mask;
int aml_read(struct aml_cursor *c, unsigned bytes, uint64_t *v);
int aml_pkg_length(struct aml_cursor *c, size_t *length);
int aml_pkg(struct aml_cursor *c, struct aml_cursor *body);
int aml_name(struct aml_cursor *c, const char *scope, char *path,
             int lookup);
int aml_is_name(uint8_t op);
void aml_parent(char *path);
struct aml_node *aml_find_node(const char *path);
int aml_add(const char *path, enum aml_kind kind, struct aml_node **out);
void aml_rollback(struct aml_node *mark);
extern struct aml_node *aml_nodes;
int aml_literal(struct aml_cursor *c, struct aml_value *v);
int aml_term(struct aml_exec *e, struct aml_frame *f, struct aml_cursor *c,
             struct aml_value *v);
int aml_buffer_new(struct aml_exec *e, size_t size, struct aml_value *v);
int aml_materialize_buffer(struct aml_exec *e, struct aml_frame *f, struct aml_value *v);
int aml_buffer_ref(const struct aml_value *v, uint64_t bit, uint64_t count,
                   struct aml_value *ref);
int aml_buffer_ref_read(const struct aml_value *ref, struct aml_value *v);
int aml_buffer_ref_write(const struct aml_value *ref, const struct aml_value *v);
int aml_convert(struct aml_exec *e, struct aml_frame *f, unsigned op,
                struct aml_value *source, uint64_t limit, struct aml_value *v);
void aml_exec_release(struct aml_exec *e);
int aml_materialize_package(struct aml_exec *e, struct aml_frame *f,
                            struct aml_value *v);
int aml_package_new(struct aml_exec *e, unsigned count, struct aml_value *v);
int aml_package_ref(const struct aml_value *v, uint64_t index, struct aml_value *ref);
int aml_ref_read(const struct aml_value *ref, struct aml_value *v);
int aml_ref_write(const struct aml_value *ref, const struct aml_value *v);
struct aml_value *aml_local_find(struct aml_frame *f, struct aml_cursor *c);
int aml_eval_node(struct aml_exec *e, struct aml_node *n,
                  const struct aml_value *args, unsigned nargs,
                  struct aml_value *v);
/* Parse a TermArg without evaluating it. dynamic is set for any term
 * outside the side-effect-free integer subset. */
int aml_scan_term(struct aml_cursor *c, const char *scope, unsigned depth,
                  int *dynamic);
int aml_region_load(struct aml_cursor *c, const char *scope, int *deferred);
int aml_region_bounds(struct aml_node *n, uint64_t *base, uint64_t *length);
int aml_field_load(struct aml_cursor *c, const char *scope, unsigned ext,
                   unsigned *opaque_count);
int aml_field_access(struct aml_exec *e, struct aml_node *n, int write,
                     struct aml_value *v);
static inline struct aml_value aml_int(uint64_t x) {
    struct aml_value v = { .type = AML_INTEGER, .integer = x & aml_mask };
    return v;
}
#endif
