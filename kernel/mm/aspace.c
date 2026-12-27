/*
 * Address spaces as kernel objects (kernel/include/mm/aspace.h): their life, and
 * the calls that change one through its handle (kernel/include/shared/handle.h).
 * What is mapped in them: kernel/mm/mmap.c.
 */

#include <mm/aspace.h>
#include <mm/mmap.h>
#include <mm/kheap.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/sched.h>
#include <shared/string.h>
#include <shared/errno.h>

static void aspace_destroy(kobject_t *o) {
    aspace_t *as = (aspace_t *) o;
    aspace_clear(as);
    vmm_tables_free(as->pdir);
    if(as->start && __atomic_sub_fetch(&as->start->refs, 1, __ATOMIC_ACQ_REL) == 0)
        kfree(as->start);
    kfree(as);
}

static void aspace_describe(kobject_t *o, kobj_desc_t *d) {
    aspace_t *as = (aspace_t *) o;
    snprintf(d->info, sizeof(d->info), "areas=%u%s", __atomic_load_n(&as->count, __ATOMIC_RELAXED),
             __atomic_load_n(&as->dead, __ATOMIC_RELAXED) ? " ended" : "");
}

static const kobject_ops_t aspace_ops = {
    .name = "aspace",
    .destroy = aspace_destroy,
    .describe = aspace_describe,
};

aspace_t *aspace_new(void) {
    aspace_t *as = kmalloc(sizeof(aspace_t));
    page_dir_t *pdir = as ? vmm_tables_new() : NULL;
    if(pdir == NULL) {
        kfree(as);
        return NULL;
    }
    memset(as, 0, sizeof(*as));
    static const mutex_t lock_init = MUTEX_INIT;
    as->lock = lock_init;
    as->pdir = pdir;
    kobj_init(&as->obj, H_TYPE_ASPACE, &aspace_ops, 0);
    return as;
}

void aspace_put(aspace_t *as) {
    if(as)
        kobj_put(&as->obj);
}

/* ---- System calls ---- */

static int get_aspace(uint64_t h, aspace_t **as) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_ASPACE, H_RIGHT_WRITE, &o, NULL);
    if(r == 0)
        *as = (aspace_t *) o;
    return r;
}

uint64_t sys_aspace_map(uint64_t h, uint64_t vmo, uint64_t addr, uint64_t len, uint64_t options, uint64_t off) {
    aspace_t *as;
    int64_t r = get_aspace(h, &as);
    if(r < 0)
        return (uint64_t) r;
    r = vmo_map_into(as, vmo, addr, len, options, off, VMA_LOW);
    aspace_put(as);
    return (uint64_t) r;
}

uint64_t sys_aspace_unmap(uint64_t h, uint64_t addr, uint64_t len) {
    aspace_t *as;
    int r = get_aspace(h, &as);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    r = mmap_unmap(as, addr, len);
    aspace_put(as);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_aspace_protect(uint64_t h, uint64_t addr, uint64_t len, uint64_t prot) {
    aspace_t *as;
    int r = get_aspace(h, &as);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    r = prot & ~7ULL ? -EINVAL : mmap_protect(as, addr, len, (int) prot);
    aspace_put(as);
    return (uint64_t) (int64_t) r;
}
