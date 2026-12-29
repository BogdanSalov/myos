#include "internal.h"

/* Temporary packages belong to one top-level evaluation, including nested
 * calls. A reference never points into a method frame or firmware bytes. */
#define AML_PACKAGE_CELLS 1024
void aml_exec_release(struct aml_exec *e) {
    while(e->packages) {
        struct aml_package_object *p=e->packages;
        e->packages=p->next;
        kfree(p);
    }
    e->package_cells=0;
    while(e->buffers) {
        struct aml_buffer_object *b=e->buffers;
        e->buffers=b->next;
        kfree(b);
    }
    e->buffer_bytes=0;
}
int aml_package_new(struct aml_exec *e, unsigned count, struct aml_value *v) {
    if(count>255 || count+1>AML_PACKAGE_CELLS-e->package_cells)
        return AML_LIMIT;
    struct aml_package_object *p=kmalloc(sizeof(*p)+count*sizeof(p->items[0]));
    if(!p) return AML_NO_MEMORY;
    p->next=e->packages;
    p->count=count;
    e->packages=p;
    e->package_cells+=count+1;
    memset(p->items,0,count*sizeof(p->items[0]));
    for(unsigned i=0;i<count;++i) p->items[i].type=AML_UNINITIALIZED;
    *v=(struct aml_value){.type=AML_RUNTIME_PACKAGE,.object=p,.length=count};
    return AML_OK;
}
int aml_materialize_package(struct aml_exec *e, struct aml_frame *f,
                            struct aml_value *v) {
    if(v->type==AML_RUNTIME_PACKAGE) return AML_OK;
    if(v->type!=AML_PACKAGE || !v->data || !v->length) return AML_TYPE;
    struct aml_cursor c={v->data+1,v->data+v->length};
    unsigned count=v->data[0];
    struct aml_frame *owner=f;
    /* For a namespace package, resolve initializer names in its own scope.
     * Local package definitions are materialized immediately in their frame. */
    if(v->scope && strcmp(v->scope,f->scope)) {
        owner=kmalloc(sizeof(*owner));
        if(!owner) return AML_NO_MEMORY;
        memset(owner,0,sizeof(*owner));
        owner->scope=v->scope;
        for(unsigned i=0;i<8;++i) owner->locals[i].type=AML_UNINITIALIZED;
        for(unsigned i=0;i<7;++i) owner->args[i].type=AML_UNINITIALIZED;
    }
    struct aml_value result;
    int rc=aml_package_new(e,count,&result);
    if(!rc) {
        struct aml_package_object *p=result.object;
        for(unsigned i=0;i<count && c.p<c.end;++i) {
            if((rc=aml_term(e,owner,&c,&p->items[i]))) break;
        }
        if(!rc && c.p!=c.end) rc=AML_BAD_CODE;
        if(!rc) *v=result;
    }
    if(owner!=f) kfree(owner);
    return rc;
}
int aml_package_ref(const struct aml_value *v, uint64_t index, struct aml_value *ref) {
    if(v->type!=AML_RUNTIME_PACKAGE || !v->object) return AML_TYPE;
    struct aml_package_object *p=v->object;
    if(index>=p->count) return AML_BOUNDS;
    *ref=(struct aml_value){.type=AML_REFERENCE,.object=p,.integer=index};
    return AML_OK;
}
int aml_ref_read(const struct aml_value *ref, struct aml_value *v) {
    if(ref->type==AML_BUFFER_REFERENCE) return aml_buffer_ref_read(ref,v);
    if(ref->type!=AML_REFERENCE || !ref->object) return AML_TYPE;
    struct aml_package_object *p=ref->object;
    if(ref->integer>=p->count) return AML_BOUNDS;
    *v=p->items[ref->integer];
    return v->type==AML_UNINITIALIZED ? AML_TYPE : AML_OK;
}
int aml_ref_write(const struct aml_value *ref, const struct aml_value *v) {
    if(ref->type==AML_BUFFER_REFERENCE) return aml_buffer_ref_write(ref,v);
    if(ref->type!=AML_REFERENCE || !ref->object) return AML_TYPE;
    struct aml_package_object *p=ref->object;
    if(ref->integer>=p->count) return AML_BOUNDS;
    /* Scalar writes only. No nested object cycles or escaped references. */
    if(v->type!=AML_INTEGER && v->type!=AML_STRING) return AML_UNSUPPORTED;
    p->items[ref->integer]=*v;
    return AML_OK;
}
struct aml_value *aml_local_find(struct aml_frame *f, struct aml_cursor *c) {
    if(c->end-c->p<4) return NULL;
    for(unsigned i=0;i<f->named_count;++i)
        if(!memcmp(c->p,f->named[i].name,4)) {
            c->p+=4;
            return &f->named[i].value;
        }
    return NULL;
}
