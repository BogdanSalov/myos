#include "internal.h"

/* Parse a bounded side-effect-free integer expression, without evaluating
 * hardware or guessing the argument count of an unresolved method call.
 * Arithmetic operators with a Target require NullName. */
static int region_operand(struct aml_cursor *c, const char *scope,
                          unsigned depth) {
    if(depth >= AML_DEPTH)
        return AML_LIMIT;
    if(c->p == c->end)
        return AML_BAD_CODE;
    struct aml_value v;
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
    unsigned op = *c->p, operands, target;
    switch(op) {
    case 0x72: case 0x74: case 0x77: case 0x79: case 0x7a:
    case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f: case 0x85:
        operands = 2; target = 1; break;
    case 0x80: operands = 1; target = 1; break;
    case 0x90: case 0x91: case 0x93: case 0x94: case 0x95:
        operands = 2; target = 0; break;
    case 0x92: operands = 1; target = 0; break;
    default: {
        int rc = aml_literal(c,&v);
        return rc ? rc : (v.type == AML_INTEGER ? AML_OK : AML_TYPE);
    }
    }
    ++c->p;
    for(unsigned i=0;i<operands;++i) {
        int rc = region_operand(c,scope,depth+1);
        if(rc) return rc;
    }
    if(target) {
        if(c->p == c->end)
            return AML_BAD_CODE;
        if(*c->p != 0)
            return AML_UNSUPPORTED;
        ++c->p;
    }
    return AML_OK;
}

int aml_region_load(struct aml_cursor *c, const char *scope) {
    char path[AML_PATH];
    uint64_t space;
    int rc = aml_name(c, scope, path, 0);
    if(rc || (rc = aml_read(c, 1, &space)))
        return rc;
    const uint8_t *offset = c->p;
    if((rc = region_operand(c, scope, 0)))
        return rc;
    const uint8_t *length = c->p;
    if((rc = region_operand(c, scope, 0)))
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
    struct aml_exec e = { .budget = AML_BUDGET };
    struct aml_frame *f = kmalloc(sizeof(*f));
    if(!f)
        return AML_NO_MEMORY;
    memset(f,0,sizeof(*f));
    f->scope = scope;
    for(unsigned i=0;i<8;++i) f->locals[i].type = AML_UNINITIALIZED;
    for(unsigned i=0;i<7;++i) f->args[i].type = AML_UNINITIALIZED;
    struct aml_value v;
    int rc = aml_term(&e,f,c,&v);
    kfree(f);
    if(rc)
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
