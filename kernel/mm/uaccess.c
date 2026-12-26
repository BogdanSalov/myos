#include <mm/uaccess.h>
#include <mm/paging.h>
#include <mm/arch_memory.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <shared/errno.h>

static int uaccess_copy(void *kernel, void *user, size_t len, int to_user) {
    if(len == 0)
        return 0;
    if(kernel == NULL || user == NULL)
        return -EFAULT;

    page_dir_t *pdir = get_cur_proc() ? proc_pdir(get_cur_proc()) : NULL;
    if(!vmm_user_ok(pdir, (uint64_t) user, len, to_user))
        return -EFAULT;

    return arch_uaccess_copy(kernel, user, len, to_user);
}

int copy_from_user(void *dst, const void *src, size_t len) {
    return uaccess_copy(dst, (void *) src, len, 0);
}

int copy_to_user(void *dst, const void *src, size_t len) {
    return uaccess_copy((void *) src, dst, len, 1);
}

int copy_from_user_u64(uint64_t *dst, const uint64_t *src) {
    return copy_from_user(dst, src, sizeof(*dst));
}

int copy_to_user_u64(uint64_t *dst, uint64_t value) {
    return copy_to_user(dst, &value, sizeof(value));
}

int copy_from_user_int(int *dst, const int *src) {
    return copy_from_user(dst, src, sizeof(*dst));
}

int copy_to_user_int(int *dst, int value) {
    return copy_to_user(dst, &value, sizeof(value));
}

/*
 * Copy a bounded NUL-terminated string. Small strings are copied bytewise so
 * the operation never probes memory beyond the first NUL terminator.
 */
size_t copy_from_user_string(char *dst, const char *src, size_t max) {
    if(dst == NULL || src == NULL || max == 0)
        return 0;
    for(size_t i = 0; i < max; i++) {
        if(copy_from_user(&dst[i], &src[i], 1) < 0)
            return 0;
        if(dst[i] == 0)
            return i + 1;
    }
    dst[0] = 0;
    return 0;
}
