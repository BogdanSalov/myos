#include "internal.h"

/* The buffer encoding begins with a BufferSize TermArg. Only constant sizes
 * are exposed; implicit zero fill is represented by declared > initialized. */
int aml_buffer_view(const struct aml_value *v, const uint8_t **data,
                    size_t *initialized, size_t *declared) {
    if(!v || v->type != AML_BUFFER || !v->data || !data ||
       !initialized || !declared)
        return AML_TYPE;
    struct aml_cursor c = {v->data, v->data + v->length};
    struct aml_value size;
    int rc = aml_literal(&c, &size);
    if(rc)
        return rc;
    if(size.type != AML_INTEGER || size.integer > 16u * 1024 * 1024)
        return AML_LIMIT;
    *data = c.p;
    *initialized = c.end - c.p;
    *declared = size.integer > *initialized ? (size_t)size.integer : *initialized;
    return AML_OK;
}

/* ResourceTemplate descriptor iterator. No hardware configuration is
 * performed; callers interpret the typed payload or reject unknown tags. */
int aml_resource_next(const uint8_t *data, size_t length, size_t *offset,
                      struct aml_resource *r) {
    if(!data || !offset || !r || *offset > length)
        return AML_BAD_CODE;
    size_t pos = *offset;
    if(pos == length)
        return AML_NOT_FOUND;
    uint8_t tag = data[pos++];
    size_t n;
    r->large = !!(tag & 0x80);
    if(r->large) {
        if(length - pos < 2)
            return AML_BAD_CODE;
        n = data[pos] | ((size_t)data[pos+1] << 8);
        pos += 2;
        r->type = tag & 0x7f;
    } else {
        n = tag & 7;
        r->type = (tag >> 3) & 15;
    }
    if(n > length - pos)
        return AML_BAD_CODE;
    if(!r->large && r->type == 15 && n != 1)
        return AML_BAD_CODE;
    r->data = data + pos;
    r->length = n;
    r->end = !r->large && r->type == 15;
    if(r->end && r->data[0]) {
        uint8_t sum = 0;
        for(size_t i = 0; i < pos + n; ++i)
            sum += data[i];
        if(sum)
            return AML_BAD_CODE;
    }
    *offset = pos + n;
    return AML_OK;
}
