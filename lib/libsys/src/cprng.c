/*
 * libsys: random numbers from the kernel CRNG (kernel/drivers/random/random.c)
 */

#include "sys.h"

mx_status_t mx_cprng_draw(void *buf, uint64_t len) {
    if(buf == 0 && len)
        return MX_ERR_INVALID_ARGS;
    return mx_st(mx_syscall2(MX_SYS_CPRNG_DRAW, (long) buf, (long) len));
}

mx_status_t mx_cprng_add_entropy(const void *buf, uint64_t len) {
    if((buf == 0 && len) || len > MX_CPRNG_ADD_ENTROPY_MAX)
        return MX_ERR_INVALID_ARGS;
    return mx_st(mx_syscall2(MX_SYS_CPRNG_ADD_ENTROPY, (long) buf, (long) len));
}
