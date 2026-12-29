#include "internal.h"

/* Structural scanner for definition operands. This does NOT execute AML.
 * Method calls are accepted only with a known argument count; an unresolved
 * name cannot safely be assumed to occupy just one NameString. */
int aml_scan_term(struct aml_cursor *c, const char *scope, unsigned depth,
                  int *dynamic) {
    if(depth >= AML_DEPTH)
        return AML_LIMIT;
    if(c->p == c->end)
        return AML_BAD_CODE;
    if(aml_is_name(*c->p)) {
        char path[AML_PATH];
        int rc = aml_name(c,scope,path,1);
        if(rc) return rc;
        struct aml_node *n = aml_find_node(path);
        if(!n) return AML_UNSUPPORTED;
        if(n->kind == AML_DATA && n->value.type == AML_INTEGER)
            return AML_OK;
        /* Aliases may denote methods. Resolve them before parsing arguments. */
        unsigned hops=0;
        while(n && n->kind == AML_ALIAS && hops++ < AML_DEPTH)
            n=aml_find_node(n->alias);
        if(!n || n->kind == AML_ALIAS)
            return AML_UNSUPPORTED;
        *dynamic=1;
        if(n->kind == AML_METHOD) {
            for(unsigned i=0;i<(n->flags&7u);++i)
                if((rc=aml_scan_term(c,scope,depth+1,dynamic)))
                    return rc;
        } else if(n->kind != AML_DATA && n->kind != AML_FIELD &&
                  n->kind != AML_OPAQUE)
            return AML_UNSUPPORTED;
        return AML_OK;
    }
    unsigned op=*c->p, operands, target;
    switch(op) {
    case 0x72: case 0x74: case 0x77: case 0x79: case 0x7a:
    case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f: case 0x85:
        operands=2; target=1; break;
    case 0x80: operands=1; target=1; break;
    case 0x90: case 0x91: case 0x93: case 0x94: case 0x95:
        operands=2; target=0; break;
    case 0x92: operands=1; target=0; break;
    case 0x83: /* DerefOf */
        *dynamic=1; operands=1; target=0; break;
    case 0x88: /* Index: Source, Index, Target */
        *dynamic=1; operands=2; target=1; break;
    default: {
        struct aml_value v;
        int rc=aml_literal(c,&v);
        if(rc) return rc;
        if(v.type != AML_INTEGER) *dynamic=1;
        return AML_OK;
    }
    }
    ++c->p;
    for(unsigned i=0;i<operands;++i) {
        int rc=aml_scan_term(c,scope,depth+1,dynamic);
        if(rc) return rc;
    }
    if(target) {
        if(c->p==c->end) return AML_BAD_CODE;
        /* Non-null targets are not supported at module definition time. */
        if(*c->p!=0) return AML_UNSUPPORTED;
        ++c->p;
    }
    return AML_OK;
}
