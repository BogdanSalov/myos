#ifndef AML_INTERNAL_H
#define AML_INTERNAL_H
#include <drivers/aml.h>
#include <shared/string.h>
#include <mm/kheap.h>

#define AML_PATH 96
#define AML_NODES 8192
#define AML_DEPTH 8
#define AML_BUDGET 10000
struct aml_cursor { const uint8_t *p, *end; };
enum aml_kind { AML_SCOPE, AML_DATA, AML_METHOD, AML_ALIAS, AML_OPAQUE };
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
};
struct aml_exec { unsigned budget, depth; };
struct aml_frame {
    struct aml_value locals[8], args[7];
    const char *scope;
};
extern uint64_t aml_mask;
int aml_read(struct aml_cursor *c, unsigned bytes, uint64_t *v);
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
static inline struct aml_value aml_int(uint64_t x) {
    struct aml_value v = { .type = AML_INTEGER, .integer = x & aml_mask };
    return v;
}
#endif
