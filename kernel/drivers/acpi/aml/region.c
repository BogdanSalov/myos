#include "internal.h"

int aml_region_load(struct aml_cursor *c, const char *scope, int *deferred) {
    char path[AML_PATH];
    uint64_t space;
    int dynamic=0;
    int rc = aml_name(c, scope, path, 0);
    if(rc || (rc = aml_read(c, 1, &space)))
        return rc;
    const uint8_t *offset = c->p;
    if((rc = aml_scan_term(c,scope,0,&dynamic)))
        return rc;
    const uint8_t *length = c->p;
    if((rc = aml_scan_term(c,scope,0,&dynamic)))
        return rc;
    struct aml_node *n;
    if((rc = aml_add(path, AML_REGION, &n)))
        return rc;
    strcpy(n->scope, scope);
    n->space = space;
    n->flags = dynamic != 0;
    *deferred = dynamic;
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
    aml_exec_release(&e);
    if(rc)
        return rc;
    if(v.type != AML_INTEGER || c->p != c->end)
        return AML_TYPE;
    *out = v.integer;
    return AML_OK;
}

int aml_region_bounds(struct aml_node *n, uint64_t *base, uint64_t *length) {
    if(n->flags) /* parsed but not safe to evaluate yet */
        return AML_UNSUPPORTED;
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
