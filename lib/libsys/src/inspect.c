/*
 * libsys: what the kernel tells about its objects (object_info.h)
 */

#include "sys.h"

mx_status_t mx_object_query(mx_handle_t h, uint32_t topic, void *buf, uint64_t size,
                            uint32_t *actual, uint32_t *avail) {
    uint32_t counts[2] = {0, 0};
    mx_status_t st = mx_st(mx_syscall5(MX_SYS_OBJECT_QUERY, h, topic, buf, size, counts));
    if(actual)
        *actual = counts[0];
    if(avail)
        *avail = counts[1];
    return st;
}

mx_status_t mx_query_one(mx_handle_t h, uint32_t topic, void *out, uint32_t size) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    for(uint32_t i = 0; i < size; i++)
        ((char *) out)[i] = 0;
    return mx_object_query(h, topic, out, size, 0, 0);
}

mx_status_t mx_system_open(mx_handle_t *out) {
    return mx_out_handle(mx_syscall0(MX_SYS_SYSTEM_OPEN), out);
}

mx_status_t mx_process_open(mx_handle_t system, int32_t pid, mx_handle_t *out) {
    return mx_out_handle(mx_syscall2(MX_SYS_PROCESS_OPEN, system, pid), out);
}

static const char *type_names[MX_OBJ_TYPE_COUNT] = {
    "none", "event", "timer", "channel", "vmo", "fd", "process", "thread",
    "surface", "subject", "device", "irq", "dma", "port", "counter", "aspace", "system",
};

const char *mx_obj_type_name(mx_obj_type_t type) {
    return type < MX_OBJ_TYPE_COUNT ? type_names[type] : "?";
}

static int str_eq(const char *a, const char *b) {
    while(*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

mx_status_t mx_obj_type_from_name(const char *name, mx_obj_type_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_OBJ_TYPE_NONE;
    if(name == 0)
        return MX_ERR_INVALID_ARGS;
    for(uint32_t i = 1; i < MX_OBJ_TYPE_COUNT; i++)
        if(str_eq(name, type_names[i])) {
            *out = i;
            return MX_OK;
        }
    return MX_ERR_INVALID_ARGS;
}
