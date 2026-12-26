/*
 * libsys: memory objects (VMO)
 */

#include "sys.h"

mx_status_t mx_vmo_create(uint64_t size, uint32_t options, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall2(MX_SYS_VMO_CREATE, size, options), out);
}

static mx_status_t vmo_io(long nr, mx_handle_t h, const void *buf, uint64_t offset, uint64_t len,
                          uint64_t *actual) {
    if(actual)
        *actual = 0;
    long r = mx_syscall4(nr, h, buf, offset, len);
    if(r < 0)
        return (mx_status_t) r;
    if(actual)
        *actual = (uint64_t) r;
    return MX_OK;
}

mx_status_t mx_vmo_read(mx_handle_t h, void *buf, uint64_t offset, uint64_t len, uint64_t *actual) {
    return vmo_io(MX_SYS_VMO_READ, h, buf, offset, len, actual);
}

mx_status_t mx_vmo_write(mx_handle_t h, const void *buf, uint64_t offset, uint64_t len, uint64_t *actual) {
    return vmo_io(MX_SYS_VMO_WRITE, h, buf, offset, len, actual);
}

mx_status_t mx_vmo_get_size(mx_handle_t h, uint64_t *size) {
    if(size == 0)
        return MX_ERR_INVALID_ARGS;
    *size = 0;
    return mx_st(mx_syscall2(MX_SYS_VMO_GET_SIZE, h, size));
}

mx_status_t mx_vmo_create_child(mx_handle_t h, uint32_t options, uint64_t offset, uint64_t len,
                                mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall4(MX_SYS_VMO_CREATE_CHILD, h, options, offset, len), out);
}

mx_status_t mx_vmo_map(mx_handle_t h, void *addr, uint64_t offset, uint64_t len, uint32_t options,
                       void **out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = 0;
    const uint32_t perms = MX_VM_PERM_READ | MX_VM_PERM_WRITE | MX_VM_PERM_EXECUTE;
    if(options & ~(perms | MX_VM_SPECIFIC))
        return MX_ERR_INVALID_ARGS;
    // The kernel call is mmap's: prot (the same bits) and flags (MAP_FIXED = MX_VM_SPECIFIC)
    long r = mx_syscall6(MX_SYS_VMO_MAP, h, (long) addr, (long) len, options & perms,
                         options & MX_VM_SPECIFIC, (long) offset);
    // An address, or -errno (the top 4095 values)
    if((unsigned long) r > -4096UL)
        return (mx_status_t) r;
    *out = (void *) r;
    return MX_OK;
}
