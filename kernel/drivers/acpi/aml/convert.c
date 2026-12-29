#include "internal.h"

/* Explicit conversion subset; malformed or overflowing numbers fail rather
 * than silently manufacturing a value. */
static int parse_integer(const struct aml_value *s, uint64_t *out) {
    unsigned base=10;
    size_t i=0;
    uint64_t x=0;
    if(s->length>=2 && s->data[0]=='0' && (s->data[1]=='x'||s->data[1]=='X')) {
        base=16; i=2;
    }
    if(!s->length) { *out=0; return AML_OK; }
    if(i==s->length) return AML_TYPE;
    for(;i<s->length;++i) {
        unsigned c=s->data[i], d;
        if(c>='0' && c<='9') d=c-'0';
        else if(c>='a' && c<='f') d=c-'a'+10;
        else if(c>='A' && c<='F') d=c-'A'+10;
        else return AML_TYPE;
        if(d>=base) return AML_TYPE;
        if(x>(aml_mask-d)/base) return AML_BOUNDS;
        x=x*base+d;
    }
    *out=x;
    return AML_OK;
}
static int text_result(struct aml_exec *e,const uint8_t *data,size_t n,struct aml_value *v) {
    if(n>=64u*1024u) return AML_LIMIT;
    int rc=aml_buffer_new(e,n+1,v);
    if(rc) return rc;
    struct aml_buffer_object *b=v->object;
    memcpy(b->bytes,data,n);
    v->type=AML_STRING;
    v->length=n;
    return AML_OK;
}
int aml_convert(struct aml_exec *e, struct aml_frame *f, unsigned op,
                struct aml_value *s, uint64_t limit, struct aml_value *v) {
    int rc;
    if(s->type==AML_BUFFER && (rc=aml_materialize_buffer(e,f,s))) return rc;
    unsigned width=aml_mask==~0ULL ? 8 : 4;
    if(op==0x99) { /* ToInteger */
        uint64_t x=0;
        if(s->type==AML_INTEGER) x=s->integer;
        else if(s->type==AML_STRING) {
            if((rc=parse_integer(s,&x))) return rc;
        } else if(s->type==AML_RUNTIME_BUFFER) {
            for(unsigned i=0;i<width && i<s->length;++i)
                x|=(uint64_t)s->data[i]<<(8*i);
        } else return AML_TYPE;
        *v=aml_int(x);
        return AML_OK;
    }
    if(op==0x96) { /* ToBuffer */
        if(s->type==AML_RUNTIME_BUFFER) { *v=*s; return AML_OK; }
        if(s->type!=AML_INTEGER && s->type!=AML_STRING) return AML_TYPE;
        if(s->type==AML_STRING && s->length>=64u*1024u) return AML_LIMIT;
        size_t n=s->type==AML_INTEGER ? width : s->length+1;
        if((rc=aml_buffer_new(e,n,v))) return rc;
        struct aml_buffer_object *b=v->object;
        if(s->type==AML_INTEGER) {
            for(unsigned i=0;i<width;++i) b->bytes[i]=(uint8_t)(s->integer>>(8*i));
        } else memcpy(b->bytes,s->data,s->length);
        return AML_OK;
    }
    if(op==0x9c) { /* ToString: copy until NUL or Length. */
        if(s->type!=AML_RUNTIME_BUFFER) return AML_TYPE;
        size_t n=0;
        while(n<s->length && n<limit && s->data[n]) ++n;
        return text_result(e,s->data,n,v);
    }
    if(op==0x97 || op==0x98) {
        if(s->type==AML_STRING) { *v=*s; return AML_OK; }
        /* Buffer-to-delimited-text conversion is not implemented here. */
        if(s->type!=AML_INTEGER) return AML_UNSUPPORTED;
        uint8_t text[20];
        size_t n=0;
        uint64_t x=s->integer;
        unsigned base=op==0x97 ? 10 : 16;
        static const char digits[]="0123456789ABCDEF";
        do { text[sizeof(text)-1-n++]=digits[x%base]; x/=base; } while(x);
        if(base==16) {
            text[sizeof(text)-1-n++]='x';
            text[sizeof(text)-1-n++]='0';
        }
        return text_result(e,text+sizeof(text)-n,n,v);
    }
    return AML_UNSUPPORTED;
}
