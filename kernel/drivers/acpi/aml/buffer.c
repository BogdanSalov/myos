#include "internal.h"

#define AML_BUFFER_LIMIT (64u*1024u)
/* Charge the header too, so zero-length objects cannot exhaust the heap. */
int aml_buffer_new(struct aml_exec *e, size_t size, struct aml_value *v) {
    if(size>AML_BUFFER_LIMIT || size+sizeof(struct aml_buffer_object)>
       AML_BUFFER_LIMIT-e->buffer_bytes)
        return AML_LIMIT;
    struct aml_buffer_object *b=kmalloc(sizeof(*b)+size);
    if(!b) return AML_NO_MEMORY;
    b->next=e->buffers;
    b->size=size;
    e->buffers=b;
    e->buffer_bytes+=sizeof(*b)+size;
    memset(b->bytes,0,size);
    *v=(struct aml_value){.type=AML_RUNTIME_BUFFER,.object=b,.data=b->bytes,.length=size};
    return AML_OK;
}

int aml_materialize_buffer(struct aml_exec *e, struct aml_frame *f, struct aml_value *v) {
    if(v->type==AML_RUNTIME_BUFFER) return AML_OK;
    if(v->type!=AML_BUFFER || !v->data || !v->length) return AML_TYPE;
    struct aml_cursor c={v->data,v->data+v->length};
    struct aml_value size;
    /* Borrowed namespace buffers must not resolve terms against a caller's
     * locals. Only constant size is supported outside their lexical frame. */
    int rc;
    if(v->scope && f && !strcmp(v->scope,f->scope))
        rc=aml_term(e,f,&c,&size);
    else
        rc=aml_literal(&c,&size);
    if(rc) return rc;
    if(size.type!=AML_INTEGER) return AML_TYPE;
    size_t initialized=c.end-c.p;
    if(size.integer>AML_BUFFER_LIMIT || initialized>AML_BUFFER_LIMIT) return AML_LIMIT;
    size_t length=(size_t)size.integer;
    if(length<initialized) length=initialized;
    struct aml_value result;
    if((rc=aml_buffer_new(e,length,&result))) return rc;
    struct aml_buffer_object *b=result.object;
    memcpy(b->bytes,c.p,initialized);
    *v=result;
    return AML_OK;
}
int aml_buffer_ref(const struct aml_value *v, uint64_t bit, uint64_t count,
                   struct aml_value *ref) {
    if(v->type!=AML_RUNTIME_BUFFER || !v->object) return AML_TYPE;
    const struct aml_buffer_object *b=v->object;
    if(!count || bit>b->size*8ULL || count>b->size*8ULL-bit)
        return AML_BOUNDS;
    if(count>(aml_mask==~0ULL ? 64u : 32u)) return AML_UNSUPPORTED;
    *ref=(struct aml_value){.type=AML_BUFFER_REFERENCE,.object=v->object,
                            .integer=bit,.length=(size_t)count};
    return AML_OK;
}
static int validate(const struct aml_value *ref) {
    if(ref->type!=AML_BUFFER_REFERENCE || !ref->object) return AML_TYPE;
    struct aml_buffer_object *b=ref->object;
    if(!ref->length || ref->length>(aml_mask==~0ULL ? 64u : 32u) ||
       ref->integer>b->size*8ULL || ref->length>b->size*8ULL-ref->integer)
        return AML_BOUNDS;
    return AML_OK;
}
int aml_buffer_ref_read(const struct aml_value *ref, struct aml_value *v) {
    int rc=validate(ref);
    if(rc) return rc;
    struct aml_buffer_object *b=ref->object;
    uint64_t x=0;
    for(unsigned i=0;i<ref->length;++i) {
        uint64_t bit=ref->integer+i;
        x|=(uint64_t)((b->bytes[bit/8]>>(bit%8))&1u)<<i;
    }
    *v=aml_int(x);
    return AML_OK;
}
int aml_buffer_ref_write(const struct aml_value *ref, const struct aml_value *v) {
    int rc=validate(ref);
    if(rc) return rc;
    if(v->type!=AML_INTEGER) return AML_TYPE;
    struct aml_buffer_object *b=ref->object;
    for(unsigned i=0;i<ref->length;++i) {
        uint64_t bit=ref->integer+i;
        unsigned mask=1u<<(bit%8);
        if((v->integer>>i)&1u) b->bytes[bit/8]|=mask;
        else b->bytes[bit/8]&=(uint8_t)~mask;
    }
    return AML_OK;
}
