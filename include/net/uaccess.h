#ifndef NET_UACCESS_H
#define NET_UACCESS_H

#include <types.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <mm/paging.h>
#include <lib/string.h>
#include <lib/errno.h>

/*
 * Copies between the kernel and the calling program for the network code
 * (ioctl arguments, socket options): the pointer is checked against the
 * caller's page tables first. 0 or -EFAULT
 */
static inline int copy_from_user(void *dst, const void *usrc, size_t len) {
    if(!vmm_user_ok(get_cur_proc()->pdir, (uint64_t) usrc, len, 0))
        return -EFAULT;
    memcpy(dst, usrc, len);
    return 0;
}

static inline int copy_to_user(void *udst, const void *src, size_t len) {
    if(!vmm_user_ok(get_cur_proc()->pdir, (uint64_t) udst, len, 1))
        return -EFAULT;
    memcpy(udst, src, len);
    return 0;
}

static inline int copy_to_user_int(void *udst, int v) {
    return copy_to_user(udst, &v, sizeof(v));
}

#endif
