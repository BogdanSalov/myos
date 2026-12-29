#ifndef AML_INTERNAL_H
#define AML_INTERNAL_H
#include <drivers/aml.h>
#include <shared/string.h>
#include <mm/kheap.h>

#define AML_PATH AML_NAME_MAX
#define AML_NODES 8192
#define AML_DEPTH 8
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
struct aml_exec { unsigned budget, depth; const struct aml_region_io *io; };
struct aml_frame {
    struct aml_value locals[8], args[7];
    const char *scope;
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
