#include "internal.h"

/* Region operands: literals or simple references. Arbitrary TermArgs need a
 * separate declaration pass to distinguish names from method invocations. */
static int region_operand(struct aml_cursor *c, const char *scope) {
    struct aml_value v;
    if(c->p == c->end)
        return AML_BAD_CODE;
    if(aml_is_name(*c->p)) {
        char path[AML_PATH];
        int rc = aml_name(c, scope, path, 1);
        if(rc)
            return rc;
        struct aml_node *n = aml_find_node(path);
        if(n && n->kind == AML_DATA && n->value.type == AML_INTEGER)
            return AML_OK;
        return AML_UNSUPPORTED;
    }
    int rc = aml_literal(c, &v);
    return rc ? rc : (v.type == AML_INTEGER ? AML_OK : AML_TYPE);
}

int aml_region_load(struct aml_cursor *c, const char *scope) {
    char path[AML_PATH];
    uint64_t space;
    int rc = aml_name(c, scope, path, 0);
    if(rc || (rc = aml_read(c, 1, &space)))
        return rc;
    const uint8_t *offset = c->p;
    if((rc = region_operand(c, scope)))
        return rc;
    const uint8_t *length = c->p;
    if((rc = region_operand(c, scope)))
        return rc;
    struct aml_node *n;
    if((rc = aml_add(path, AML_REGION, &n)))
        return rc;
    strcpy(n->scope, scope);
    n->space = space;
    n->code = offset;
    n->length = length - offset;
    n->region_length_code = length;
    n->region_length_size = c->p - length;
    return AML_OK;
}

static int get_operand(struct aml_cursor *c, const char *scope, uint64_t *out) {
    struct aml_value v;
    int rc;
    if(c->p < c->end && aml_is_name(*c->p)) {
        char path[AML_PATH];
        if((rc = aml_name(c, scope, path, 1)))
            return rc;
        struct aml_node *n = aml_find_node(path);
        if(!n || n->kind != AML_DATA)
            return AML_NOT_FOUND;
        if(n->value.type != AML_INTEGER)
            return AML_TYPE;
        v = aml_int(__atomic_load_n(&n->value.integer,__ATOMIC_ACQUIRE));
    } else if((rc = aml_literal(c, &v)))
        return rc;
    if(v.type != AML_INTEGER || c->p != c->end)
        return AML_TYPE;
    *out = v.integer;
    return AML_OK;
}

int aml_region_bounds(struct aml_node *n, uint64_t *base, uint64_t *length) {
    struct aml_cursor a = {n->code, n->code + n->length};
    struct aml_cursor b = {n->region_length_code,
                           n->region_length_code + n->region_length_size};
    int rc = get_operand(&a, n->scope, base);
    if(rc)
        return rc;
    rc = get_operand(&b, n->scope, length);
    if(rc)
        return rc;
    if(*length && *base > ~0ULL - (*length - 1))
        return AML_BOUNDS;
    return AML_OK;
}
