#include "internal.h"

int aml_field_load(struct aml_cursor *c, const char *scope, unsigned ext,
                   unsigned *opaque_count) {
    struct aml_cursor body;
    char region[AML_PATH];
    uint64_t flags, x, y, z;
    int rc = aml_pkg(c, &body);
    if(rc || (rc = aml_name(&body, scope, region, 1)))
        return rc;
    if(ext != 0x81) {
        char other[AML_PATH];
        if((rc=aml_name(&body,scope,other,1)))
            return rc;
        if(ext==0x87) {
            int dynamic=0;
            if((rc=aml_scan_term(&body,scope,0,&dynamic)))
                return rc;
        }
    }
    if((rc=aml_read(&body,1,&flags)))
        return rc;
    unsigned access = flags & 15, attribute = 0, access_length = 0;
    int connected = 0;
    uint64_t bit = 0;
    if((flags & 0x80) || ((flags >> 5) & 3) == 3 || access > 5)
        return AML_BAD_CODE;
    while(body.p < body.end) {
        uint8_t op = *body.p;
        size_t bits;
        if(op == 1 || op == 3) { /* AccessField / ExtendedAccessField */
            ++body.p;
            if((rc = aml_read(&body, 1, &x)) ||
               (rc = aml_read(&body, 1, &y)))
                return rc;
            z = 0;
            if(op == 3 && (rc = aml_read(&body, 1, &z)))
                return rc;
            if(x > 5)
                return AML_BAD_CODE;
            access = x;
            attribute = y;
            access_length = z;
            continue;
        }
        if(op == 2) { /* ConnectField; connection-specific spaces disabled */
            ++body.p;
            if(body.p == body.end)
                return AML_BAD_CODE;
            if(*body.p == 0x11) {
                struct aml_value connection;
                rc = aml_literal(&body, &connection);
            } else {
                char path[AML_PATH];
                rc = aml_name(&body, scope, path, 1);
            }
            if(rc)
                return rc;
            connected = 1;
            continue;
        }
        if(op == 0) {
            ++body.p;
            if((rc = aml_pkg_length(&body, &bits)))
                return rc;
        } else {
            char path[AML_PATH];
            const uint8_t *start = body.p;
            if(!aml_is_name(op) || op == '\\' || op == '^' ||
               op == 0x2e || op == 0x2f)
                return AML_BAD_CODE;
            if((rc = aml_name(&body, scope, path, 0)) ||
               (rc = aml_pkg_length(&body, &bits)))
                return rc;
            if(body.p - start < 5 || !bits)
                return AML_BAD_CODE;
            struct aml_node *n;
            if((rc = aml_add(path, ext==0x81 ? AML_FIELD : AML_OPAQUE, &n)))
                return rc;
            if(ext != 0x81) ++*opaque_count;
            strcpy(n->alias, region);
            n->bit_offset = bit;
            n->bit_length = bits;
            n->flags = flags;
            n->access = connected ? 5 : access;
            n->attribute = attribute;
            n->access_length = access_length;
        }
        if(bit > ~0ULL - bits)
            return AML_BOUNDS;
        bit += bits;
    }
    return AML_OK;
}

static uint64_t low_mask(unsigned bits) {
    return bits == 64 ? ~0ULL : (1ULL << bits) - 1;
}

/* Integer-sized fields only. AnyAcc chooses byte transfers; BufferAcc,
 * LockRule and connection-specific protocols require future support.
 * Preflight every access unit before touching the handler. */
int aml_field_access(struct aml_exec *e, struct aml_node *n, int write,
                     struct aml_value *v) {
    if(!e->io || !e->io->access)
        return AML_UNSUPPORTED;
    if(n->flags & 0x10 || n->access > 4 || n->attribute ||
       n->access_length || n->bit_length > (aml_mask == ~0ULL ? 64u : 32u))
        return AML_UNSUPPORTED;
    if(write && v->type != AML_INTEGER)
        return AML_TYPE;
    if(!n->bit_length || n->bit_offset > ~0ULL - n->bit_length)
        return AML_BOUNDS;
    struct aml_node *region = aml_find_node(n->alias);
    if(!region || region->kind != AML_REGION)
        return AML_NOT_FOUND;
    /* Only ordinary integer-addressed spaces; other protocols need distinct
     * transfer semantics, not a memory-like fallback. */
    if(region->space > 3)
        return AML_UNSUPPORTED;
    uint64_t base, length;
    int rc = aml_region_bounds(region, &base, &length);
    if(rc)
        return rc;
    unsigned width = n->access <= 1 ? 1u : 1u << (n->access - 1);
    if(region->space == 3 && width != 1)
        return AML_UNSUPPORTED;
    unsigned unit_bits = width * 8;
    uint64_t end = n->bit_offset + n->bit_length;
    uint64_t first = n->bit_offset / unit_bits * width;
    uint64_t last = (end - 1) / unit_bits * width;
    if(last > length || width > length - last ||
       (base & (width - 1)))
        return AML_BOUNDS;
    unsigned update = (n->flags >> 5) & 3;
    uint64_t result = 0;
    for(uint64_t off = first;; off += width) {
        uint64_t unit_start = off * 8;
        unsigned from = n->bit_offset > unit_start ?
                        (unsigned)(n->bit_offset - unit_start) : 0;
        unsigned to = end - unit_start < unit_bits ?
                      (unsigned)(end - unit_start) : unit_bits;
        unsigned count = to - from;
        unsigned shift = (unsigned)(unit_start + from - n->bit_offset);
        uint64_t mask = low_mask(count) << from;
        uint64_t unit = 0;
        if(!write || (update == 0 && count != unit_bits)) {
            rc = e->io->access(e->io->context, region->path, region->space,
                               base + off, width, 0, &unit);
            if(rc)
                return rc;
        } else if(update == 1) {
            unit = low_mask(unit_bits);
        }
        if(write) {
            unit = ((unit & ~mask) | (((v->integer >> shift) << from) & mask))
                   & low_mask(unit_bits);
            rc = e->io->access(e->io->context, region->path, region->space,
                               base + off, width, 1, &unit);
            if(rc)
                return rc;
        } else {
            result |= ((unit & mask) >> from) << shift;
        }
        if(off == last)
            break;
    }
    if(!write)
        *v = aml_int(result);
    return AML_OK;
}
