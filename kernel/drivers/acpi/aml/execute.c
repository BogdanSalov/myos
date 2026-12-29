#include "internal.h"

enum flow { FLOW_NEXT, FLOW_RETURN, FLOW_BREAK, FLOW_CONTINUE };
static int run(struct aml_exec *e, struct aml_frame *f, struct aml_cursor *c,
               unsigned loops, enum flow *flow, struct aml_value *v);

static int enter(struct aml_exec *e) {
    if(e->depth >= AML_EXEC_DEPTH || !e->budget)
        return AML_LIMIT;
    ++e->depth;
    --e->budget;
    return AML_OK;
}

static int resolve_alias(struct aml_node **node);

static int target(struct aml_exec *e, struct aml_frame *f, struct aml_cursor *c,
                  const struct aml_value *v) {
    if(c->p == c->end)
        return AML_BAD_CODE;
    uint8_t op = *c->p++;
    if(!op)
        return AML_OK;
    if(op >= 0x60 && op <= 0x67) {
        struct aml_value copy=*v;
        int rc=copy.type==AML_BUFFER ? aml_materialize_buffer(e,f,&copy) : AML_OK;
        if(!rc) f->locals[op-0x60]=copy;
        return rc;
    }
    if(op >= 0x68 && op <= 0x6e) {
        struct aml_value copy=*v;
        int rc=copy.type==AML_BUFFER ? aml_materialize_buffer(e,f,&copy) : AML_OK;
        if(!rc) f->args[op-0x68]=copy;
        return rc;
    }
    if(op==0x88) {
        --c->p;
        struct aml_value ref;
        int rc=aml_term(e,f,c,&ref);
        if(rc) return rc;
        return aml_ref_write(&ref,v);
    }
    if(aml_is_name(op)) {
        char path[AML_PATH];
        --c->p;
        struct aml_value *local=aml_local_find(f,c);
        if(local) {
            if(local->type==AML_BUFFER_REFERENCE) return aml_ref_write(local,v);
            struct aml_value copy=*v;
            int rc=copy.type==AML_BUFFER ? aml_materialize_buffer(e,f,&copy) : AML_OK;
            if(!rc) *local=copy;
            return rc;
        }
        int rc = aml_name(c, f->scope, path, 1);
        if(rc)
            return rc;
        struct aml_node *n = aml_find_node(path);
        if((rc = resolve_alias(&n)))
            return rc;
        if(n->kind == AML_DATA && e->io && e->io->allow_integer_store) {
            if(n->value.type != AML_INTEGER || v->type != AML_INTEGER)
                return AML_TYPE;
            /* Publish a whole aligned integer; type and lifetime are immutable. */
            __atomic_store_n(&n->value.integer,v->integer & aml_mask,__ATOMIC_RELEASE);
            return AML_OK;
        }
        if(n->kind == AML_FIELD) {
            struct aml_value copy = *v;
            return aml_field_access(e, n, 1, &copy);
        }
    }
    return AML_UNSUPPORTED; /* global data mutation not enabled */
}

static int integer_term(struct aml_exec *e, struct aml_frame *f,
                        struct aml_cursor *c, uint64_t *x) {
    struct aml_value v;
    int rc = aml_term(e, f, c, &v);
    if(rc)
        return rc;
    if(v.type != AML_INTEGER)
        return AML_TYPE;
    *x = v.integer;
    return AML_OK;
}

static int resolve_alias(struct aml_node **node) {
    for(unsigned i = 0; i < AML_DEPTH; ++i) {
        if(!*node)
            return AML_NOT_FOUND;
        if((*node)->kind != AML_ALIAS)
            return AML_OK;
        *node = aml_find_node((*node)->alias);
    }
    return AML_LIMIT;
}

static int term_inner(struct aml_exec *e, struct aml_frame *f,
                      struct aml_cursor *c, struct aml_value *v) {
    if(c->p == c->end)
        return AML_BAD_CODE;
    int rc = aml_literal(c, v);
    if(rc != AML_UNSUPPORTED) {
        if(!rc)
            v->scope = f->scope;
        return rc;
    }
    uint8_t op = *c->p++;
    if(op >= 0x60 && op <= 0x67) {
        *v = f->locals[op-0x60];
        return v->type == AML_UNINITIALIZED ? AML_TYPE : AML_OK;
    }
    if(op >= 0x68 && op <= 0x6e) {
        *v = f->args[op-0x68];
        return v->type == AML_UNINITIALIZED ? AML_TYPE : AML_OK;
    }
    if(aml_is_name(op)) {
        char path[AML_PATH];
        --c->p;
        struct aml_value *local=aml_local_find(f,c);
        if(local) {
            if(local->type==AML_BUFFER_REFERENCE) return aml_ref_read(local,v);
            *v=*local;
            return v->type==AML_UNINITIALIZED ? AML_TYPE : AML_OK;
        }
        if((rc = aml_name(c, f->scope, path, 1)))
            return rc;
        if(!strcmp(path, "\\_OSI")) {
            struct aml_value query;
            if((rc = aml_term(e, f, c, &query)))
                return rc;
            if(query.type != AML_STRING)
                return AML_TYPE;
            /* Do not claim Windows or optional ACPI feature compatibility. */
            *v = aml_int(0);
            return AML_OK;
        }
        if(!strcmp(path, "\\_REV")) {
            *v = aml_int(2);
            return AML_OK;
        }
        if(!strcmp(path, "\\_OS_")) {
            static const uint8_t os[] = "MyOS";
            *v = (struct aml_value){ .type = AML_STRING, .data = os, .length = 4 };
            return AML_OK;
        }
        struct aml_node *n = aml_find_node(path);
        if((rc = resolve_alias(&n)))
            return rc;
        unsigned nargs = n->kind == AML_METHOD ? n->flags & 7 : 0;
        struct aml_value *args=NULL;
        if(nargs) {
            args=kmalloc(nargs*sizeof(*args));
            if(!args) return AML_NO_MEMORY;
        }
        for(unsigned i=0;i<nargs;++i) {
            rc=aml_term(e,f,c,&args[i]);
            if(rc) {
                kfree(args);
                return rc;
            }
        }
        rc=aml_eval_node(e,n,args,nargs,v);
        if(args) kfree(args);
        return rc;
    }
    if(op==0x08) { /* Method-local Name; simple NameSeg only. */
        if(c->end-c->p<4 || f->named_count>=AML_LOCAL_NAMES)
            return AML_LIMIT;
        const uint8_t *name=c->p;
        char path[AML_PATH];
        if(!aml_is_name(*name) || *name=='\\' || *name=='^' ||
           *name==0x2e || *name==0x2f)
            return AML_UNSUPPORTED;
        struct aml_cursor probe=*c;
        if((rc=aml_name(c,f->scope,path,0))) return rc;
        if(c->p-name!=4) return AML_BAD_CODE;
        if(aml_local_find(f,&probe)) return AML_DUPLICATE;
        struct aml_value init;
        if((rc=aml_term(e,f,c,&init))) return rc;
        if(init.type==AML_PACKAGE && (rc=aml_materialize_package(e,f,&init)))
            return rc;
        if(init.type==AML_BUFFER && (rc=aml_materialize_buffer(e,f,&init)))
            return rc;
        if(init.type!=AML_RUNTIME_BUFFER && init.type!=AML_RUNTIME_PACKAGE && init.type!=AML_INTEGER &&
           init.type!=AML_STRING) return AML_UNSUPPORTED;
        struct aml_local_name *slot=&f->named[f->named_count++];
        memcpy(slot->name,name,4);
        slot->name[4]=0;
        slot->value=init;
        *v=(struct aml_value){.type=AML_VOID};
        return AML_OK;
    }
    unsigned create=op;
    if(op==0x5b && c->p<c->end && *c->p==0x13) {
        ++c->p;
        create=0x5b13;
    }
    if(create==0x8a || create==0x8b || create==0x8c || create==0x8d ||
       create==0x8f || create==0x5b13) {
        struct aml_value source,ref;
        uint64_t offset,count;
        if((rc=aml_term(e,f,c,&source)) || (rc=integer_term(e,f,c,&offset)))
            return rc;
        switch(create) {
        case 0x8a: count=32; break;
        case 0x8b: count=16; break;
        case 0x8c: count=8; break;
        case 0x8d: count=1; break;
        case 0x8f: count=64; break;
        default:
            if((rc=integer_term(e,f,c,&count))) return rc;
        }
        if(create!=0x8d && create!=0x5b13) {
            if(offset>~0ULL/8) return AML_BOUNDS;
            offset*=8;
        }
        /* Borrowed firmware buffers are not writable. A buffer must already
         * belong to this evaluation (e.g. a method-local Name or LocalX). */
        if(source.type!=AML_RUNTIME_BUFFER) return AML_UNSUPPORTED;
        if((rc=aml_buffer_ref(&source,offset,count,&ref))) return rc;
        if(c->end-c->p<4) return AML_BAD_CODE;
        if(f->named_count>=AML_LOCAL_NAMES) return AML_LIMIT;
        const uint8_t *name=c->p;
        if(!aml_is_name(*name) || *name=='\\' || *name=='^' ||
           *name==0x2e || *name==0x2f) return AML_UNSUPPORTED;
        struct aml_cursor probe=*c;
        char path[AML_PATH];
        if((rc=aml_name(c,f->scope,path,0))) return rc;
        if(c->p-name!=4) return AML_BAD_CODE;
        if(aml_local_find(f,&probe)) return AML_DUPLICATE;
        struct aml_local_name *slot=&f->named[f->named_count++];
        memcpy(slot->name,name,4);
        slot->name[4]=0;
        slot->value=ref;
        *v=(struct aml_value){.type=AML_VOID};
        return AML_OK;
    }
    if(op==0x96 || op==0x97 || op==0x98 || op==0x99 || op==0x9c) {
        struct aml_value source;
        uint64_t limit=0;
        if((rc=aml_term(e,f,c,&source))) return rc;
        if(op==0x9c && (rc=integer_term(e,f,c,&limit))) return rc;
        if((rc=aml_convert(e,f,op,&source,limit,v))) return rc;
        return target(e,f,c,v);
    }
    if(op==0x13) { /* VarPackage: runtime element count. */
        struct aml_cursor body;
        uint64_t count;
        if((rc=aml_pkg(c,&body)) || (rc=integer_term(e,f,&body,&count)))
            return rc;
        if(count>255) return AML_LIMIT;
        if((rc=aml_package_new(e,(unsigned)count,v))) return rc;
        struct aml_package_object *p=v->object;
        for(unsigned i=0;i<count && body.p<body.end;++i)
            if((rc=aml_term(e,f,&body,&p->items[i]))) return rc;
        return body.p==body.end ? AML_OK : AML_BAD_CODE;
    }
    if(op==0x88) { /* Index into a materialized evaluation-local package. */
        struct aml_value source;
        uint64_t index;
        if((rc=aml_term(e,f,c,&source)) || (rc=integer_term(e,f,c,&index)))
            return rc;
        /* Do not pretend writes to a borrowed global package persist. */
        if(source.type==AML_RUNTIME_BUFFER) {
            if(index>~0ULL/8) return AML_BOUNDS;
            rc=aml_buffer_ref(&source,index*8,8,v);
        } else if(source.type==AML_RUNTIME_PACKAGE)
            rc=aml_package_ref(&source,index,v);
        else return AML_UNSUPPORTED;
        if(rc) return rc;
        return target(e,f,c,v);
    }
    if(op==0x83) { /* DerefOf */
        struct aml_value ref;
        if((rc=aml_term(e,f,c,&ref))) return rc;
        return aml_ref_read(&ref,v);
    }
    if(op == 0x86) { /* Notify */
        char path[AML_PATH];
        if((rc = aml_name(c, f->scope, path, 1)))
            return rc;
        struct aml_node *n = aml_find_node(path);
        if((rc = resolve_alias(&n)))
            return rc;
        if(n->kind != AML_DEVICE)
            return AML_TYPE;
        uint64_t code;
        if((rc = integer_term(e, f, c, &code)))
            return rc;
        if(!e->io || !e->io->notify)
            return AML_UNSUPPORTED;
        e->io->notify(e->io->context, n->path, code);
        *v = (struct aml_value){ .type = AML_VOID };
        return AML_OK;
    }
    if(op == 0x70) { /* Store */
        if((rc = aml_term(e, f, c, v)))
            return rc;
        return target(e, f, c, v);
    }
    uint64_t a, b, x;
    if(op == 0x78) { /* Divide: remainder target, then quotient target */
        if((rc = integer_term(e, f, c, &a)) ||
           (rc = integer_term(e, f, c, &b)))
            return rc;
        if(!b)
            return AML_BAD_CODE;
        struct aml_value rem = aml_int(a % b);
        if((rc = target(e, f, c, &rem)))
            return rc;
        *v = aml_int(a / b);
        return target(e, f, c, v);
    }
    if(op == 0x75 || op == 0x76) { /* Increment/Decrement, local/arg only */
        if(c->p == c->end)
            return AML_BAD_CODE;
        uint8_t slot = *c->p++;
        struct aml_value *dst;
        if(slot >= 0x60 && slot <= 0x67)
            dst = &f->locals[slot-0x60];
        else if(slot >= 0x68 && slot <= 0x6e)
            dst = &f->args[slot-0x68];
        else
            return AML_UNSUPPORTED;
        if(dst->type != AML_INTEGER)
            return AML_TYPE;
        *dst = aml_int(dst->integer + (op == 0x75 ? 1ULL : ~0ULL));
        *v = *dst;
        return AML_OK;
    }
    if(op == 0x87) { /* SizeOf: constant Buffer, String or Package */
        struct aml_value obj;
        if((rc = aml_term(e, f, c, &obj)))
            return rc;
        size_t length;
        if(obj.type == AML_STRING)
            length = obj.length;
        else if(obj.type == AML_RUNTIME_BUFFER || obj.type == AML_RUNTIME_PACKAGE)
            length = obj.length;
        else if(obj.type == AML_PACKAGE && obj.length)
            length = obj.data[0];
        else if(obj.type == AML_BUFFER) {
            if((rc=aml_materialize_buffer(e,f,&obj))) return rc;
            length=obj.length;
        } else
            return AML_TYPE;
        *v = aml_int(length);
        return AML_OK;
    }
    int has_target = 0;
    switch(op) {
    case 0x80: case 0x92: /* Not, LNot */
        if((rc = integer_term(e, f, c, &a)))
            return rc;
        *v = aml_int(op == 0x80 ? ~a : (a ? 0 : aml_mask));
        return op == 0x80 ? target(e, f, c, v) : AML_OK;
    case 0x72: case 0x74: case 0x77: case 0x79: case 0x7a:
    case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f:
    case 0x85:
        has_target = 1;
        break;
    case 0x90: case 0x91: case 0x93: case 0x94: case 0x95:
        break;
    default:
        return AML_UNSUPPORTED;
    }
    if((rc = integer_term(e, f, c, &a)) ||
       (rc = integer_term(e, f, c, &b)))
        return rc;
    switch(op) {
    case 0x72: x = a + b; break;
    case 0x74: x = a - b; break;
    case 0x77: x = a * b; break;
    case 0x79: x = b >= 64 ? 0 : a << b; break;
    case 0x7a: x = b >= 64 ? 0 : a >> b; break;
    case 0x7b: x = a & b; break;
    case 0x7c: x = ~(a & b); break;
    case 0x7d: x = a | b; break;
    case 0x7e: x = ~(a | b); break;
    case 0x7f: x = a ^ b; break;
    case 0x85: if(!b) return AML_BAD_CODE; x = a % b; break;
    case 0x90: x = a && b ? aml_mask : 0; break;
    case 0x91: x = a || b ? aml_mask : 0; break;
    case 0x93: x = a == b ? aml_mask : 0; break;
    case 0x94: x = a > b ? aml_mask : 0; break;
    case 0x95: x = a < b ? aml_mask : 0; break;
    default: return AML_UNSUPPORTED;
    }
    *v = aml_int(x);
    return has_target ? target(e, f, c, v) : AML_OK;
}

int aml_term(struct aml_exec *e, struct aml_frame *f, struct aml_cursor *c,
             struct aml_value *v) {
    int rc = enter(e);
    if(rc)
        return rc;
    rc = term_inner(e, f, c, v);
    --e->depth;
    return rc;
}

static int run_inner(struct aml_exec *e, struct aml_frame *f,
                     struct aml_cursor *c, unsigned loops,
                     enum flow *flow, struct aml_value *v) {
    *flow = FLOW_NEXT;
    while(c->p < c->end) {
        if(!e->budget)
            return AML_LIMIT;
        --e->budget;
        int rc;
        uint8_t op = *c->p;
        if(op == 0xa4) {
            ++c->p;
            *flow = FLOW_RETURN;
            return aml_term(e, f, c, v);
        }
        if(op == 0xa5 || op == 0x9f) {
            if(!loops)
                return AML_BAD_CODE;
            ++c->p;
            *flow = op == 0xa5 ? FLOW_BREAK : FLOW_CONTINUE;
            return AML_OK;
        }
        if(op == 0xa3) {
            ++c->p;
            continue;
        }
        if(op == 0xa0 || op == 0xa2) {
            struct aml_cursor body;
            ++c->p;
            if((rc = aml_pkg(c, &body)))
                return rc;
            if(op == 0xa0) {
                uint64_t predicate;
                if((rc = integer_term(e, f, &body, &predicate)))
                    return rc;
                struct aml_cursor alternate = {c->p, c->p};
                if(c->p < c->end && *c->p == 0xa1) {
                    ++c->p;
                    if((rc = aml_pkg(c, &alternate)))
                        return rc;
                }
                rc = run(e, f, predicate ? &body : &alternate, loops, flow, v);
                if(rc || *flow != FLOW_NEXT)
                    return rc;
            } else {
                for(;;) {
                    struct aml_cursor iteration = body;
                    uint64_t predicate;
                    if((rc = integer_term(e, f, &iteration, &predicate)))
                        return rc;
                    if(!predicate)
                        break;
                    rc = run(e, f, &iteration, loops + 1, flow, v);
                    if(rc || *flow == FLOW_RETURN)
                        return rc;
                    if(*flow == FLOW_BREAK)
                        break;
                    *flow = FLOW_NEXT;
                }
                *flow = FLOW_NEXT;
            }
            continue;
        }
        struct aml_value discard;
        if((rc = aml_term(e, f, c, &discard)))
            return rc;
    }
    return AML_OK;
}

static int run(struct aml_exec *e, struct aml_frame *f, struct aml_cursor *c,
               unsigned loops, enum flow *flow, struct aml_value *v) {
    int rc = enter(e);
    if(rc)
        return rc;
    rc = run_inner(e, f, c, loops, flow, v);
    --e->depth;
    return rc;
}

int aml_eval_node(struct aml_exec *e, struct aml_node *n,
                  const struct aml_value *args, unsigned nargs,
                  struct aml_value *v) {
    int rc = resolve_alias(&n);
    if(rc)
        return rc;
    if(n->kind == AML_DATA) {
        if(nargs)
            return AML_TYPE;
        if(n->value.type == AML_INTEGER)
            *v = aml_int(__atomic_load_n(&n->value.integer,__ATOMIC_ACQUIRE));
        else
            *v = n->value;
        return AML_OK;
    }
    if(n->kind == AML_FIELD)
        return nargs ? AML_TYPE : aml_field_access(e, n, 0, v);
    if(n->kind != AML_METHOD)
        return AML_UNSUPPORTED;
    if(nargs != (unsigned)(n->flags & 7))
        return AML_TYPE;
    if((rc = enter(e)))
        return rc;
    /* Frames live in heap memory rather than consuming the kernel stack. */
    struct aml_frame *f = kmalloc(sizeof(*f));
    if(!f) {
        --e->depth;
        return AML_NO_MEMORY;
    }
    memset(f, 0, sizeof(*f));
    f->scope = n->path;
    for(unsigned i = 0; i < 8; ++i)
        f->locals[i].type = AML_UNINITIALIZED;
    for(unsigned i = 0; i < 7; ++i)
        f->args[i].type = AML_UNINITIALIZED;
    for(unsigned i = 0; i < nargs; ++i)
        f->args[i] = args[i];
    struct aml_cursor c = {n->code, n->code + n->length};
    enum flow flow;
    rc = run(e, f, &c, 0, &flow, v);
    if(!rc && flow != FLOW_RETURN)
        *v = (struct aml_value){ .type = AML_VOID };
    if(!rc && v->type==AML_BUFFER && v->scope==f->scope) {
        const uint8_t *data;
        size_t initialized,declared;
        if(aml_buffer_view(v,&data,&initialized,&declared))
            rc=aml_materialize_buffer(e,f,v);
    }
    kfree(f);
    --e->depth;
    return rc;
}

int aml_evaluate_io(const char *path, const uint64_t *args, unsigned nargs,
                    const struct aml_region_io *io, struct aml_value *result) {
    if(!path || path[0] != '\\' || !result || nargs > 7 || (nargs && !args))
        return AML_BAD_CODE;
    struct aml_exec e = { .budget = AML_BUDGET, .io = io };
    struct aml_value av[7];
    for(unsigned i = 0; i < nargs; ++i)
        av[i] = aml_int(args[i]);
    int rc=aml_eval_node(&e,aml_find_node(path),av,nargs,result);
    if(!rc && result->object)
        rc=AML_UNSUPPORTED; /* use the copy-out API */
    if(rc) *result=(struct aml_value){.type=AML_UNINITIALIZED};
    aml_exec_release(&e);
    return rc;
}

int aml_evaluate_bytes(const char *path,const uint64_t *args,unsigned nargs,
                       const struct aml_region_io *io,enum aml_type type,
                       uint8_t *out,size_t capacity,size_t *actual) {
    if(!path || path[0]!='\\' || nargs>7 || (nargs && !args) ||
       !actual || (capacity && !out) || (type!=AML_BUFFER && type!=AML_STRING))
        return AML_BAD_CODE;
    *actual=0;
    struct aml_exec e={.budget=AML_BUDGET,.io=io};
    struct aml_value av[7],v;
    for(unsigned i=0;i<nargs;++i) av[i]=aml_int(args[i]);
    int rc=aml_eval_node(&e,aml_find_node(path),av,nargs,&v);
    if(!rc && type==AML_BUFFER && v.type==AML_BUFFER)
        rc=aml_materialize_buffer(&e,NULL,&v);
    if(!rc && v.type!=(type==AML_BUFFER ? AML_RUNTIME_BUFFER : AML_STRING))
        rc=AML_TYPE;
    if(!rc) {
        *actual=v.length;
        if(capacity<v.length) rc=AML_BOUNDS;
        else if(v.length) memcpy(out,v.data,v.length);
    }
    aml_exec_release(&e);
    return rc;
}

int aml_evaluate_integer_package(const char *path, const uint64_t *args,
                                 unsigned nargs, const struct aml_region_io *io,
                                 unsigned count, uint64_t *out) {
    if(!path || path[0]!='\\' || nargs>7 || (nargs && !args) ||
       !count || count>255 || !out) return AML_BAD_CODE;
    struct aml_exec e={.budget=AML_BUDGET,.io=io};
    struct aml_value av[7], v;
    for(unsigned i=0;i<nargs;++i) av[i]=aml_int(args[i]);
    int rc=aml_eval_node(&e,aml_find_node(path),av,nargs,&v);
    if(!rc && v.type==AML_PACKAGE) {
        /* Read only the requested prefix: package tails may be references
         * to devices or other types irrelevant to the integer consumer. */
        if(!v.data || !v.length || count>v.data[0] || !v.scope) rc=AML_TYPE;
        else {
            struct aml_frame *f=kmalloc(sizeof(*f));
            if(!f) rc=AML_NO_MEMORY;
            else {
                memset(f,0,sizeof(*f));
                f->scope=v.scope;
                for(unsigned i=0;i<8;++i) f->locals[i].type=AML_UNINITIALIZED;
                for(unsigned i=0;i<7;++i) f->args[i].type=AML_UNINITIALIZED;
                struct aml_cursor c={v.data+1,v.data+v.length};
                for(unsigned i=0;i<count && !rc;++i) {
                    struct aml_value item;
                    rc=aml_term(&e,f,&c,&item);
                    if(!rc && item.type!=AML_INTEGER) rc=AML_TYPE;
                    if(!rc) out[i]=item.integer;
                }
                kfree(f);
            }
        }
    } else if(!rc && v.type==AML_RUNTIME_PACKAGE) {
        struct aml_package_object *p=v.object;
        if(count>p->count) rc=AML_NOT_FOUND;
        for(unsigned i=0;i<count && !rc;++i) {
            if(p->items[i].type!=AML_INTEGER) rc=AML_TYPE;
            else out[i]=p->items[i].integer;
        }
    } else if(!rc) rc=AML_TYPE;
    aml_exec_release(&e);
    if(rc) memset(out,0,count*sizeof(*out));
    return rc;
}

int aml_evaluate(const char *path, const uint64_t *args, unsigned nargs,
                 struct aml_value *result) {
    return aml_evaluate_io(path, args, nargs, NULL, result);
}

static int package_read(const struct aml_value *package, unsigned count,
                        const struct aml_region_io *io, struct aml_value *result,
                        int last_only) {
    if(!package || !result || package->type != AML_PACKAGE ||
       !package->data || !package->length || !package->scope)
        return AML_TYPE;
    struct aml_cursor c = {package->data, package->data + package->length};
    unsigned elements = *c.p++;
    if(!count || count > elements)
        return AML_NOT_FOUND;
    struct aml_exec e = { .budget = AML_BUDGET, .io = io };
    struct aml_frame *f = kmalloc(sizeof(*f));
    if(!f)
        return AML_NO_MEMORY;
    memset(f, 0, sizeof(*f));
    f->scope = package->scope;
    for(unsigned i = 0; i < 8; ++i)
        f->locals[i].type = AML_UNINITIALIZED;
    for(unsigned i = 0; i < 7; ++i)
        f->args[i].type = AML_UNINITIALIZED;
    int rc = AML_OK;
    for(unsigned i = 0; i < count; ++i) {
        if(c.p == c.end) {
            rc = AML_NOT_FOUND;
            break;
        }
        struct aml_value *item=result+(last_only ? 0 : i);
        rc = aml_term(&e, f, &c, item);
        if(!rc && item->object) {
            *item=(struct aml_value){.type=AML_UNINITIALIZED};
            rc=AML_UNSUPPORTED;
        }
        if(rc)
            break;
    }
    kfree(f);
    aml_exec_release(&e);
    return rc;
}
int aml_package_values(const struct aml_value *package, unsigned count,
                       const struct aml_region_io *io, struct aml_value *out) {
    return package_read(package,count,io,out,0);
}
int aml_package_element(const struct aml_value *package, unsigned index,
                        const struct aml_region_io *io, struct aml_value *result) {
    if(index >= 255)
        return AML_NOT_FOUND;
    return package_read(package,index+1,io,result,1);
}
int aml_package_integer(const struct aml_value *package, unsigned index,
                        uint64_t *result) {
    if(!result)
        return AML_BAD_CODE;
    struct aml_value v;
    int rc = aml_package_element(package, index, NULL, &v);
    if(rc)
        return rc;
    if(v.type != AML_INTEGER)
        return AML_TYPE;
    *result = v.integer;
    return AML_OK;
}
