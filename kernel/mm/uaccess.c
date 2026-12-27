#include <mm/uaccess.h>
#include <mm/paging.h>
#include <mm/arch_memory.h>
#include <mm/kheap.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <shared/errno.h>
#include <shared/string.h>

int user_ok(const void *addr, size_t len, int write) {
    process_t *p = get_cur_proc();
    return vmm_user_ok(p ? proc_pdir(p) : NULL, (uint64_t) addr, len, write);
}

static int uaccess_copy(void *kernel, void *user, size_t len, int to_user) {
    if(len == 0)
        return 0;
    if(kernel == NULL || !user_ok(user, len, to_user))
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

int64_t copy_from_user_string(char *dst, const char *src, size_t max) {
    size_t done = 0;
    while(done < max) {
        // In short pieces, never past the page: what follows the NUL may not be mapped
        size_t n = PAGE_SIZE - ((uintptr_t) src + done) % PAGE_SIZE;
        if(n > 64)
            n = 64;
        if(n > max - done)
            n = max - done;
        if(copy_from_user(dst + done, src + done, n) < 0)
            return -EFAULT;
        for(size_t i = 0; i < n; i++)
            if(dst[done + i] == 0)
                return (int64_t) (done + i + 1);
        done += n;
    }
    return -ENAMETOOLONG;
}

int ubuf_get(ubuf_t *b, uint64_t want) {
    b->size = want < UBUF_MAX ? want : UBUF_MAX;
    if(b->size <= sizeof(b->small)) {
        b->data = b->small;
        return 0;
    }
    b->data = kmalloc(b->size);
    if(b->data == NULL && b->size > PAGE_SIZE) {
        b->size = PAGE_SIZE;
        b->data = kmalloc(b->size);
    }
    return b->data ? 0 : -ENOMEM;
}

void ubuf_put(ubuf_t *b) {
    if(b->data != b->small)
        kfree(b->data);
}

static int check_iov(uiov_t *u, int write) {
    u->i = u->off = u->total = 0;
    for(uint64_t i = 0; i < u->n; i++) {
        uint64_t len = u->iov[i].iov_len;
        if((int64_t) len < 0 || (int64_t) (u->total + len) < 0)
            return -EINVAL;
        u->total += len;
        if(!user_ok(u->iov[i].iov_base, len, write))
            return -EFAULT;
    }
    return 0;
}

int uiov_init(uiov_t *u, uint64_t uiov, uint64_t cnt, int write) {
    if(cnt > UIO_MAXIOV)
        return -EINVAL;
    u->n = cnt;
    u->iov = cnt <= UIOV_SMALL ? u->small : kmalloc(cnt * sizeof(struct iovec));
    if(u->iov == NULL)
        return -ENOMEM;
    int r = copy_from_user(u->iov, (const void *) uiov, cnt * sizeof(struct iovec));
    if(r == 0)
        r = check_iov(u, write);
    if(r < 0)
        uiov_free(u);
    return r;
}

int uiov_init_one(uiov_t *u, uint64_t buf, uint64_t len, int write) {
    u->n = 1;
    u->iov = u->small;
    u->small[0] = (struct iovec) { (void *) buf, len };
    return check_iov(u, write);
}

void uiov_free(uiov_t *u) {
    if(u->iov != u->small)
        kfree(u->iov);
}

int uiov_copy(uiov_t *u, void *kernel, uint64_t len, int to_user) {
    uint8_t *k = kernel;
    while(len > 0 && u->i < u->n) {
        const struct iovec *v = &u->iov[u->i];
        uint64_t n = v->iov_len - u->off < len ? v->iov_len - u->off : len;
        if(uaccess_copy(k, (uint8_t *) v->iov_base + u->off, n, to_user) < 0)
            return -EFAULT;
        k += n;
        len -= n;
        u->off += n;
        if(u->off == v->iov_len) {
            u->i++;
            u->off = 0;
        }
    }
    return 0;
}
