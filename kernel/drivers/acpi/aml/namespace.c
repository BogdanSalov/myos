#include "internal.h"

struct aml_node *aml_nodes;
uint64_t aml_mask = ~0ULL;
static unsigned count;

unsigned aml_node_count(void) { return count; }
struct aml_node *aml_find_node(const char *path) {
    for(struct aml_node *n = aml_nodes; n; n = n->next)
        if(!strcmp(n->path, path))
            return n;
    return NULL;
}
int aml_add(const char *path, enum aml_kind kind, struct aml_node **out) {
    if(aml_find_node(path))
        return AML_DUPLICATE;
    if(count == AML_NODES)
        return AML_LIMIT;
    struct aml_node *n = kmalloc(sizeof(*n));
    if(!n)
        return AML_NO_MEMORY;
    memset(n, 0, sizeof(*n));
    strcpy(n->path, path);
    n->kind = kind;
    n->next = aml_nodes;
    aml_nodes = n;
    ++count;
    *out = n;
    return AML_OK;
}
void aml_rollback(struct aml_node *mark) {
    while(aml_nodes != mark) {
        struct aml_node *n = aml_nodes;
        aml_nodes = n->next;
        kfree(n);
        --count;
    }
}
void aml_reset(unsigned revision) {
    aml_rollback(NULL);
    aml_mask = revision < 2 ? 0xffffffffULL : ~0ULL;
}

int aml_has_object(const char *path) {
    return path && aml_find_node(path) != NULL;
}
int aml_child_path(const char *device, const char *name, char *out) {
    if(!device || !name || !out || device[0] != '\\' || strlen(name) != 4)
        return AML_BAD_CODE;
    size_t n = strlen(device);
    if(n + (n > 1) + 4 >= AML_PATH)
        return AML_LIMIT;
    memcpy(out, device, n);
    if(n > 1)
        out[n++] = '.';
    memcpy(out+n, name, 5);
    return AML_OK;
}
int aml_walk_devices(aml_device_fn fn, void *context) {
    if(!fn)
        return AML_BAD_CODE;
    for(struct aml_node *n = aml_nodes; n; n = n->next) {
        if(n->kind != AML_DEVICE)
            continue;
        int rc = fn(n->path, context);
        if(rc)
            return rc;
    }
    return AML_OK;
}
