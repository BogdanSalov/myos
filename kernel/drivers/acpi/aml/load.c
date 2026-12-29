#include "internal.h"

/* Definition blocks are parsed structurally, not scanned for opcode bytes.
 * Known but unavailable objects are opaque. Unframed unknown opcodes fail
 * the entire block so subsequent bytes cannot be misinterpreted. */
struct load_context {
    const uint8_t *start;
    struct aml_load_error *error;
};

static int load_terms(struct load_context *ctx, struct aml_cursor *c,
                      const char *scope, unsigned depth) {
    if(depth == AML_DEPTH)
        return AML_LIMIT;
    while(c->p < c->end) {
        if(ctx->error) {
            ctx->error->offset = c->p - ctx->start;
            ctx->error->opcode = *c->p;
            if(*c->p == 0x5b && c->end - c->p >= 2)
                ctx->error->opcode = 0x5b00u | c->p[1];
            strcpy(ctx->error->scope, scope);
        }
        uint8_t op = *c->p++;
        uint8_t ext = 0;
        int rc;
        char path[AML_PATH];
        struct aml_node *n;
        if(op == 0x5b) {
            if(c->p == c->end)
                return AML_BAD_CODE;
            ext = *c->p++;
        }
        if(op == 0x10 || op == 0x14 ||
           (op == 0x5b && (ext >= 0x82 && ext <= 0x85))) {
            struct aml_cursor body;
            if((rc = aml_pkg(c, &body)) ||
               (rc = aml_name(&body, scope, path, op == 0x10)))
                return rc;
            if(op == 0x14) {
                if(body.p == body.end)
                    return AML_BAD_CODE;
                if((rc = aml_add(path, AML_METHOD, &n)))
                    return rc;
                strcpy(n->scope, scope);
                n->flags = *body.p++;
                n->code = body.p;
                n->length = body.end - body.p;
                continue;
            }
            if(op == 0x5b && ext == 0x83) {
                if(body.end - body.p < 6)
                    return AML_BAD_CODE;
                body.p += 6;
            }
            if(op == 0x5b && ext == 0x84) {
                if(body.end - body.p < 3)
                    return AML_BAD_CODE;
                body.p += 3;
            }
            n = aml_find_node(path);
            if(n) {
                if(op != 0x10 || (n->kind != AML_SCOPE && n->kind != AML_DEVICE))
                    return AML_DUPLICATE;
            } else if((rc = aml_add(path, op == 0x5b && ext == 0x82 ? AML_DEVICE : AML_SCOPE, &n)))
                return rc;
            if((rc = load_terms(ctx, &body, n->path, depth + 1)))
                return rc;
            continue;
        }
        /* Module-level If/Else with a constant predicate. Do not skip
         * unknown branches or execute arbitrary firmware during discovery. */
        if(op == 0xa0) {
            struct aml_cursor body, alternate = {0};
            struct aml_value predicate;
            if((rc = aml_pkg(c, &body)) ||
               (rc = aml_literal(&body, &predicate)))
                return rc;
            if(predicate.type != AML_INTEGER)
                return AML_TYPE;
            if(c->p < c->end && *c->p == 0xa1) {
                ++c->p;
                if((rc = aml_pkg(c, &alternate)))
                    return rc;
            }
            if(predicate.integer) {
                if((rc = load_terms(ctx, &body, scope, depth + 1)))
                    return rc;
            } else if(alternate.p) {
                if((rc = load_terms(ctx, &alternate, scope, depth + 1)))
                    return rc;
            }
            continue;
        }
        if(op == 0x08) {
            struct aml_value v;
            if((rc = aml_name(c, scope, path, 0)) ||
               (rc = aml_literal(c, &v)) ||
               (rc = aml_add(path, AML_DATA, &n)))
                return rc;
            strcpy(n->scope, scope);
            v.scope = n->scope;
            n->value = v;
            continue;
        }
        if(op == 0x06) {
            char source[AML_PATH];
            if((rc = aml_name(c, scope, source, 1)) ||
               (rc = aml_name(c, scope, path, 0)) ||
               (rc = aml_add(path, AML_ALIAS, &n)))
                return rc;
            if(!aml_find_node(source))
                return AML_UNSUPPORTED;
            strcpy(n->alias, source);
            continue;
        }
        if(op == 0x15) { /* External: declaration, no executable object */
            uint64_t ignored;
            if((rc = aml_name(c, scope, path, 0)) ||
               (rc = aml_read(c, 2, &ignored)))
                return rc;
            continue;
        }
        if(op == 0x5b && ext == 0x80) {
            if((rc = aml_region_load(c, scope)))
                return rc;
            continue;
        }
        if(op == 0x5b && ext == 0x81) {
            if((rc = aml_field_load(c, scope)))
                return rc;
            continue;
        }
        if(op == 0x5b && (ext == 0x86 || ext == 0x87)) {
            struct aml_cursor body;
            if((rc = aml_pkg(c, &body)))
                return rc;
            continue; /* IndexField and BankField not implemented yet */
        }
        if(op == 0x5b && (ext == 0x01 || ext == 0x02)) {
            if((rc = aml_name(c, scope, path, 0)))
                return rc;
            if(ext != 0x02) {
                uint64_t ignored;
                if((rc = aml_read(c, 1, &ignored)))
                    return rc;
            }
            if((rc = aml_add(path, AML_OPAQUE, &n)))
                return rc;
            continue;
        }
        if(op == 0xa3) /* Noop */
            continue;
        return AML_UNSUPPORTED;
    }
    return AML_OK;
}

int aml_load_diagnostic(const uint8_t *code, size_t length,
                        struct aml_load_error *error) {
    if(error) {
        memset(error, 0, sizeof(*error));
        strcpy(error->scope, "\\");
    }
    if(!code || length > 16u * 1024 * 1024) {
        if(error) error->status = AML_BAD_CODE;
        return AML_BAD_CODE;
    }
    struct aml_node *mark = aml_nodes;
    struct aml_cursor c = {code, code + length};
    struct load_context ctx = {code,error};
    int rc = load_terms(&ctx, &c, "\\", 0);
    if(rc)
        aml_rollback(mark);
    if(error) {
        if(!rc)
            memset(error, 0, sizeof(*error));
        error->status = rc;
    }
    return rc;
}

int aml_load(const uint8_t *code, size_t length) {
    return aml_load_diagnostic(code,length,NULL);
}
