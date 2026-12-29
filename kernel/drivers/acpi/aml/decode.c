#include "internal.h"

int aml_read(struct aml_cursor *c, unsigned bytes, uint64_t *v) {
    if(bytes > 8 || (size_t)(c->end - c->p) < bytes)
        return AML_BAD_CODE;
    *v = 0;
    for(unsigned i = 0; i < bytes; ++i)
        *v |= (uint64_t)*c->p++ << (8 * i);
    return AML_OK;
}

int aml_pkg_length(struct aml_cursor *c, size_t *out) {
    uint64_t lead, byte;
    if(aml_read(c, 1, &lead))
        return AML_BAD_CODE;
    unsigned follow = lead >> 6;
    if(follow && (lead & 0x30))
        return AML_BAD_CODE;
    size_t length = lead & (follow ? 15 : 63);
    for(unsigned i = 0; i < follow; ++i) {
        if(aml_read(c, 1, &byte))
            return AML_BAD_CODE;
        length |= (size_t)byte << (4 + 8 * i);
    }
    *out = length;
    return AML_OK;
}
int aml_pkg(struct aml_cursor *c, struct aml_cursor *body) {
    const uint8_t *start = c->p;
    size_t length;
    int rc = aml_pkg_length(c, &length);
    if(rc)
        return rc;
    if(length < (size_t)(c->p - start) || length > (size_t)(c->end - start))
        return AML_BAD_CODE;
    body->p = c->p;
    body->end = start + length;
    c->p = body->end;
    return AML_OK;
}

static int lead_char(uint8_t x) {
    return x == '_' || (x >= 'A' && x <= 'Z');
}
int aml_is_name(uint8_t x) {
    return lead_char(x) || x == '\\' || x == '^' || x == 0x2e || x == 0x2f;
}
void aml_parent(char *path) {
    size_t n = strlen(path);
    while(n > 1 && path[n-1] != '.')
        --n;
    path[n > 1 ? n-1 : 1] = 0;
}
static int append(char *path, const uint8_t *seg) {
    size_t n = strlen(path);
    if(n + (n > 1) + 4 >= AML_PATH)
        return AML_LIMIT;
    if(n > 1)
        path[n++] = '.';
    memcpy(path + n, seg, 4);
    path[n + 4] = 0;
    return AML_OK;
}
int aml_name(struct aml_cursor *c, const char *scope, char *path, int lookup) {
    if(c->p == c->end)
        return AML_BAD_CODE;
    strcpy(path, scope);
    int anchored = 0;
    if(*c->p == '\\') {
        ++c->p;
        strcpy(path, "\\");
        anchored = 1;
    } else {
        while(c->p < c->end && *c->p == '^') {
            if(path[1] == 0)
                return AML_BAD_CODE;
            ++c->p;
            aml_parent(path);
            anchored = 1;
        }
    }
    if(c->p == c->end)
        return AML_BAD_CODE;
    unsigned count = 1;
    if(*c->p == 0) {
        ++c->p;
        return AML_OK;
    }
    if(*c->p == 0x2e) {
        ++c->p;
        count = 2;
    } else if(*c->p == 0x2f) {
        ++c->p;
        if(c->p == c->end || !(count = *c->p++))
            return AML_BAD_CODE;
    }
    const uint8_t *first = c->p;
    for(unsigned i = 0; i < count; ++i) {
        if(c->end - c->p < 4 || !lead_char(c->p[0]))
            return AML_BAD_CODE;
        for(unsigned j = 1; j < 4; ++j)
            if(!lead_char(c->p[j]) && !(c->p[j] >= '0' && c->p[j] <= '9'))
                return AML_BAD_CODE;
        int rc = append(path, c->p);
        if(rc)
            return rc;
        c->p += 4;
    }
    if(lookup && !anchored && count == 1 && !aml_find_node(path)) {
        strcpy(path, scope);
        while(path[1]) {
            aml_parent(path);
            char candidate[AML_PATH];
            strcpy(candidate, path);
            int rc = append(candidate, first);
            if(rc)
                return rc;
            if(aml_find_node(candidate) || !strcmp(candidate, "\\_OSI") ||
               !strcmp(candidate, "\\_REV") || !strcmp(candidate, "\\_OS_")) {
                strcpy(path, candidate);
                return AML_OK;
            }
        }
        strcpy(path, scope);
        return append(path, first);
    }
    return AML_OK;
}

int aml_literal(struct aml_cursor *c, struct aml_value *v) {
    if(c->p == c->end)
        return AML_BAD_CODE;
    uint8_t op = *c->p;
    unsigned n = 0;
    uint64_t x = 0;
    switch(op) {
    case 0: case 1: x = op; break;
    case 0xff: x = aml_mask; break;
    case 0x0a: n = 1; break;
    case 0x0b: n = 2; break;
    case 0x0c: n = 4; break;
    case 0x0e: n = 8; break;
    case 0x0d:
        ++c->p;
        *v = (struct aml_value){ .type = AML_STRING, .data = c->p };
        while(c->p < c->end && *c->p)
            ++c->p;
        if(c->p == c->end)
            return AML_BAD_CODE;
        v->length = c->p++ - v->data;
        return AML_OK;
    case 0x11: case 0x12: {
        struct aml_cursor body;
        ++c->p;
        int rc = aml_pkg(c, &body);
        if(rc || body.p == body.end)
            return AML_BAD_CODE;
        *v = (struct aml_value){
            .type = op == 0x11 ? AML_BUFFER : AML_PACKAGE,
            .data = body.p, .length = body.end - body.p
        };
        return AML_OK;
    }
    default: return AML_UNSUPPORTED;
    }
    ++c->p;
    if(n && aml_read(c, n, &x))
        return AML_BAD_CODE;
    *v = aml_int(x);
    return AML_OK;
}
