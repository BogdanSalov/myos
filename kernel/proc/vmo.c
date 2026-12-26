/*
 * Memory objects, VMO (kernel/include/shared/handle.h): zeroed memory of a fixed size,
 * pages allocated on first use, read/written by system calls and mapped
 * shared into any number of processes.
 *
 * The pages live in a file of "vmofs", a mount without a path (like the pipes):
 * h_vmo_map is mmap(MAP_SHARED) of that file, so kernel/mm/mmap.c maps the object's
 * own pages (file_ops_t mmap_page, VMA_PAGES) and does the rest as for tmpfs
 * and memfd: fork shares them, munmap and exit drop them, /proc/<pid>/maps
 * shows them. The object holds two open files of the vnode, one read-write
 * and one read-only: a handle without WRITE maps the read-only one, so
 * mprotect can't make that mapping writable. Mappings hold the vnode, so the
 * pages stay until the last mapping and the last handle are gone.
 */

#include <proc/kobject.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/fd.h>
#include <proc/mutex.h>
#include <fs/vfs.h>
#include <mm/mm.h>
#include <mm/mmap.h>
#include <mm/paging.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/sys/mman.h>

#define VMO_RESERVE     4096    // pages (16 MB) never taken from the system (like tmpfs)

// The pages (vnode priv): phys addresses, 0 = not used yet. Set once by
// compare-and-swap, freed only with the vnode, so readers need no lock
typedef struct {
    uint64_t size;
    uint64_t npages;
    uint64_t *pages;            // NULL for device memory
    // Device memory (vmo_new_device): registers, only mapped, never read or written here
    uint64_t phys;
    int wc;                     // write combining, else uncached
    kobject_t *owner;           // the device, referenced: it stays while its memory is mapped
} vmo_data_t;

typedef struct vmo {
    kobject_t obj;
    vfile_t *rw, *ro;
    vmo_data_t *d;
} vmo_t;

static mount_t *vmo_mnt;
static mutex_t vmo_mnt_lock = MUTEX_INIT;
static uint64_t next_ino = 1;

/**
 * The page index of d (allocated and zeroed when alloc is set): its physical
 * address, 0 if there is none (not used yet, or no memory)
 */
static uint64_t page_get(vmo_data_t *d, uint64_t index, int alloc) {
    uint64_t phys = __atomic_load_n(&d->pages[index], __ATOMIC_ACQUIRE);
    if(phys || !alloc)
        return phys;
    if(get_max_blocks() - get_used_blocks() < VMO_RESERVE)
        return 0;
    void *frame = pmm_malloc();
    if(frame == NULL)
        return 0;
    memset(PHYS_TO_VIRT(frame), 0, PAGE_SIZE);
    uint64_t expected = 0;
    if(!__atomic_compare_exchange_n(&d->pages[index], &expected, (uint64_t) frame, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        pmm_free(frame);        // another thread was first
        return expected;
    }
    return (uint64_t) frame;
}

/**
 * Copies between buf and the object at off (n bytes inside it): to the
 * object if write. buf may be the program's memory, already checked. Bytes
 * copied (short only when a page can't be allocated)
 */
static uint64_t vmo_copy(vmo_data_t *d, void *buf, uint64_t off, uint64_t n, int write) {
    uint64_t done = 0;
    while(done < n) {
        uint64_t pos = off + done;
        uint64_t k = PAGE_SIZE - pos % PAGE_SIZE;
        if(k > n - done)
            k = n - done;
        uint64_t phys = page_get(d, pos / PAGE_SIZE, write);
        uint8_t *page = phys ? (uint8_t *) PHYS_TO_VIRT(phys) + pos % PAGE_SIZE : NULL;
        if(write) {
            if(page == NULL)
                break;
            memcpy(page, (uint8_t *) buf + done, k);
        } else if(page) {
            memcpy((uint8_t *) buf + done, page, k);
        } else {
            memset((uint8_t *) buf + done, 0, k);   // never written
        }
        done += k;
    }
    return done;
}

// n clamped to the object's end
static uint64_t clamp(vmo_data_t *d, uint64_t off, uint64_t n) {
    if(off >= d->size)
        return 0;
    return n > d->size - off ? d->size - off : n;
}

static int64_t vmofs_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    vmo_data_t *d = f->vn->priv;
    return (int64_t) vmo_copy(d, buf, off, clamp(d, off, n), 0);
}

static int64_t vmofs_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    vmo_data_t *d = f->vn->priv;
    n = clamp(d, off, n);
    if(n == 0)
        return off >= d->size ? -EFBIG : 0;
    uint64_t done = vmo_copy(d, (void *) buf, off, n, 1);
    return done ? (int64_t) done : -ENOMEM;
}

static uint64_t vmofs_size(vfile_t *f) {
    return ((vmo_data_t *) f->vn->priv)->size;
}

static int vmofs_mmap_page(vfile_t *f, uint64_t off, uint64_t *phys) {
    vmo_data_t *d = f->vn->priv;
    if(off / PAGE_SIZE >= d->npages)
        return -ENXIO;
    *phys = page_get(d, off / PAGE_SIZE, 1);
    return *phys ? 0 : -ENOMEM;
}

static void vmofs_release(vnode_t *vn) {
    vmo_data_t *d = vn->priv;
    if(d == NULL)
        return;
    for(uint64_t i = 0; d->pages && i < d->npages; i++)
        if(d->pages[i])
            pmm_free((void *) d->pages[i]);
    kfree(d->pages);
    kobj_put(d->owner);
    kfree(d);
    vn->priv = NULL;
}

static int vmofs_mmap_device(vfile_t *f, uint64_t off, uint64_t len, uint64_t *phys, int *wc) {
    vmo_data_t *d = f->vn->priv;
    if(off > d->size || len > d->size - off)
        return -EINVAL;
    *phys = d->phys + off;
    *wc = d->wc;
    return 0;
}

static const vnode_ops_t vmofs_vnode_ops = { .release = vmofs_release };
static const file_ops_t vmofs_file_ops = {
    .read = vmofs_read,
    .write = vmofs_write,
    .size = vmofs_size,
    .mmap_page = vmofs_mmap_page,
};
static const file_ops_t vmofs_device_fops = {
    .size = vmofs_size,
    .mmap = vmofs_mmap_device,
};
static const vnode_ops_t vmofs_root_ops = { 0 };
static const file_ops_t vmofs_root_fops = { 0 };

static int vmofs_mount(mount_t *m, void *data) {
    (void) data;
    m->root = vnode_new(m, 0, FS_DIR, &vmofs_root_ops, &vmofs_root_fops, NULL);
    return m->root ? VFS_OK : VFS_ENOMEM;
}

static fs_type_t vmofs_type = {
    .name = "vmofs",
    .mount = vmofs_mount,
    .flags = FS_IO_UNLOCKED,
};

static void vmo_destroy(kobject_t *o) {
    vmo_t *v = (vmo_t *) o;
    vfs_close(v->rw);
    vfs_close(v->ro);
    kfree(v);
}

// Size and the pages in use (set once each, read without a lock)
static void vmo_describe(kobject_t *o, kobj_desc_t *d) {
    vmo_data_t *v = ((vmo_t *) o)->d;
    uint64_t used = 0;
    if(v->owner) {
        d->peer = v->owner->koid;
        snprintf(d->info, sizeof(d->info), "size=%lu device=0x%lx%s", (unsigned long) v->size,
                 (unsigned long) v->phys, v->wc ? " wc" : "");
        return;
    }
    for(uint64_t i = 0; i < v->npages; i++)
        if(__atomic_load_n(&v->pages[i], __ATOMIC_RELAXED))
            used++;
    snprintf(d->info, sizeof(d->info), "size=%lu pages=%lu/%lu", (unsigned long) v->size, (unsigned long) used,
             (unsigned long) v->npages);
}

static const kobject_ops_t vmo_ops = {
    .name = "vmo",
    .destroy = vmo_destroy,
    .describe = vmo_describe,
};

/**
 * The vnode of d (which goes with it, also on an error) and both open files in v.
 * 0 or -errno
 */
static int vmo_make_file(vmo_t *v, vmo_data_t *d) {
    int err = -ENOMEM;
    vnode_t *vn = NULL;
    mutex_lock(&vmo_mnt_lock);
    if(vmo_mnt == NULL)
        vmo_mnt = vfs_kern_mount(&vmofs_type, "vmo", NULL);
    mutex_unlock(&vmo_mnt_lock);
    if(vmo_mnt) {
        mutex_lock(vmo_mnt->lock);
        vn = vnode_new(vmo_mnt, next_ino++, FS_FILE, &vmofs_vnode_ops,
                       d->owner ? &vmofs_device_fops : &vmofs_file_ops, d);
        mutex_unlock(vmo_mnt->lock);
    }
    if(vn == NULL) {
        vnode_t gone = { .priv = d };
        vmofs_release(&gone);
        return err;
    }
    vn->size = d->size;
    v->rw = vfs_open_vnode(vn, VFS_READ | VFS_WRITE, &err);
    v->ro = v->rw ? vfs_open_vnode(vn, VFS_READ, &err) : NULL;
    v->d = d;
    // The open files hold the vnode now (with none, this frees d)
    mutex_lock(vmo_mnt->lock);
    vnode_put(vn);
    mutex_unlock(vmo_mnt->lock);
    if(v->ro == NULL) {
        vfs_close(v->rw);
        return err < 0 ? err : -ENOMEM;
    }
    return 0;
}

// The data of an object of size bytes, no pages yet. NULL: no memory
static vmo_data_t *new_data(uint64_t size, int with_pages) {
    vmo_data_t *d = kmalloc(sizeof(vmo_data_t));
    if(d == NULL)
        return NULL;
    memset(d, 0, sizeof(*d));
    d->size = size;
    d->npages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    if(d->npages && with_pages) {
        d->pages = kmalloc(d->npages * sizeof(uint64_t));
        if(d->pages == NULL) {
            kfree(d);
            return NULL;
        }
        memset(d->pages, 0, d->npages * sizeof(uint64_t));
    }
    return d;
}

// A handle of the caller to a new object with d (NULL: no memory), or -errno
static int64_t new_vmo(vmo_data_t *d, uint32_t rights) {
    if(d == NULL)
        return -ENOMEM;
    vmo_t *v = kmalloc(sizeof(vmo_t));
    if(v == NULL) {
        vnode_t gone = { .priv = d };
        vmofs_release(&gone);
        return -ENOMEM;
    }
    memset(v, 0, sizeof(*v));
    int r = vmo_make_file(v, d);
    if(r < 0) {
        kfree(v);
        return r;
    }
    kobj_init(&v->obj, H_TYPE_VMO, &vmo_ops, 0);
    r = handle_create(get_cur_proc(), &v->obj, rights);
    kobj_put(&v->obj);
    return r;
}

uint64_t sys_vmo_create(uint64_t size, uint64_t flags) {
    if(flags)
        return (uint64_t) -EINVAL;
    if(size > H_VMO_MAX_SIZE)
        return (uint64_t) -EFBIG;
    return (uint64_t) new_vmo(new_data(size, 1), H_RIGHTS_VMO);
}

int64_t vmo_new_device(uint64_t phys, uint64_t size, int wc, kobject_t *owner, uint32_t rights) {
    vmo_data_t *d = new_data(size, 0);
    if(d) {
        d->phys = phys;
        d->wc = wc;
        d->owner = kobj_get(owner);
    }
    return new_vmo(d, rights);
}

int64_t vmo_new_contiguous(uint64_t size, uint64_t max_addr) {
    if(size == 0)
        return -EINVAL;
    if(size > H_VMO_MAX_SIZE)
        return -EFBIG;
    vmo_data_t *d = new_data(size, 1);
    if(d == NULL)
        return -ENOMEM;
    uint64_t frames = 0;
    if(get_max_blocks() - get_used_blocks() >= VMO_RESERVE + d->npages)
        frames = (uint64_t) pmm_malloc_contiguous_below((uint32_t) d->npages, max_addr);
    if(frames == 0) {
        kfree(d->pages);
        kfree(d);
        return -ENOMEM;
    }
    memset(PHYS_TO_VIRT(frames), 0, d->npages * PAGE_SIZE);
    for(uint64_t i = 0; i < d->npages; i++)
        d->pages[i] = frames + i * PAGE_SIZE;
    return new_vmo(d, H_RIGHTS_VMO);
}

vfile_t *vmo_hold_pages(kobject_t *o) {
    vmo_t *v = (vmo_t *) o;
    if(v->d->owner)
        return NULL;
    vfs_dup(v->rw);
    return v->rw;
}

uint64_t vmo_page(vfile_t *f, uint64_t index) {
    vmo_data_t *d = f->vn->priv;
    return index < d->npages ? page_get(d, index, 1) : 0;
}

static int get_vmo(uint64_t h, uint32_t need, vmo_t **v, uint32_t *rights) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_VMO, need, &o, rights);
    if(r == 0)
        *v = (vmo_t *) o;
    return r;
}

static uint64_t vmo_rw(uint64_t h, uint64_t buf, uint64_t off, uint64_t len, int write) {
    vmo_t *v;
    int r = get_vmo(h, write ? H_RIGHT_WRITE : H_RIGHT_READ, &v, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    int64_t done;
    uint64_t n = clamp(v->d, off, len);
    if(v->d->owner)
        done = -EINVAL;         // registers: only mapped
    else if(n == 0)
        done = (write && len && off >= v->d->size) ? -EFBIG : 0;
    else if(!vmm_user_ok(get_cur_proc()->pdir, buf, n, !write))
        done = -EFAULT;
    else {
        done = (int64_t) vmo_copy(v->d, (void *) buf, off, n, write);
        if(done == 0)
            done = -ENOMEM;
    }
    kobj_put(&v->obj);
    return (uint64_t) done;
}

uint64_t sys_vmo_read(uint64_t h, uint64_t buf, uint64_t off, uint64_t len) {
    return vmo_rw(h, buf, off, len, 0);
}

uint64_t sys_vmo_write(uint64_t h, uint64_t buf, uint64_t off, uint64_t len) {
    return vmo_rw(h, buf, off, len, 1);
}

uint64_t sys_vmo_get_size(uint64_t h, uint64_t usize) {
    vmo_t *v;
    int r = get_vmo(h, 0, &v, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    uint64_t size = v->d->size;
    kobj_put(&v->obj);
    if(!vmm_user_ok(get_cur_proc()->pdir, usize, sizeof(size), 1))
        return (uint64_t) -EFAULT;
    memcpy((void *) usize, &size, sizeof(size));
    return 0;
}

uint64_t sys_vmo_map(uint64_t h, uint64_t addr, uint64_t len, uint64_t prot, uint64_t flags, uint64_t off) {
    if((flags & ~(uint64_t) MAP_FIXED) || (prot & ~(uint64_t) (PROT_READ | PROT_WRITE | PROT_EXEC)))
        return (uint64_t) -EINVAL;
    uint32_t need = H_RIGHT_MAP;
    if(prot & (PROT_READ | PROT_EXEC))
        need |= H_RIGHT_READ;
    if(prot & PROT_WRITE)
        need |= H_RIGHT_WRITE;
    vmo_t *v;
    uint32_t rights;
    int r = get_vmo(h, need, &v, &rights);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    uint64_t span = v->d->npages * PAGE_SIZE;
    int64_t res;
    if(len == 0 || (off & (PAGE_SIZE - 1)) || off > span || len > span - off)
        res = -EINVAL;
    else
        res = mmap_map(addr, len, (int) prot, MAP_SHARED | (int) (flags & MAP_FIXED),
                       (rights & H_RIGHT_WRITE) ? v->rw : v->ro, off);
    kobj_put(&v->obj);
    return (uint64_t) res;
}


/* Internal size query for resource objects that retain a VMO reference. */
uint64_t vmo_object_size(kobject_t *o) {
    if(o == NULL || o->type != H_TYPE_VMO)
        return 0;
    return ((vmo_t *) o)->d->size;
}


/*
 * Recreate a VMO handle for an fd that refers to this VMO's vmofs vnode.
 * The new object has its own koid but shares the exact same page storage:
 * the vnode is the storage identity and is retained by its open files.
 */
uint64_t sys_vmo_from_fd(uint64_t fd) {
    process_t *p = get_cur_proc();
    vfile_t *f = fd_get(p, (int) fd);
    if(f == NULL)
        return (uint64_t) -EBADF;
    if(vmo_mnt == NULL || f->vn->mnt != vmo_mnt ||
       (f->mode & (VFS_READ | VFS_WRITE)) != (VFS_READ | VFS_WRITE)) {
        fd_put(f);
        return (uint64_t) -EINVAL;
    }

    vmo_t *v = kmalloc(sizeof(*v));
    if(v == NULL) {
        fd_put(f);
        return (uint64_t) -ENOMEM;
    }
    memset(v, 0, sizeof(*v));
    int err = 0;
    v->rw = vfs_open_vnode(f->vn, VFS_READ | VFS_WRITE, &err);
    v->ro = v->rw ? vfs_open_vnode(f->vn, VFS_READ, &err) : NULL;
    v->d = (vmo_data_t *) f->vn->priv;
    fd_put(f);
    if(v->rw == NULL || v->ro == NULL) {
        if(v->rw) vfs_close(v->rw);
        if(v->ro) vfs_close(v->ro);
        kfree(v);
        return (uint64_t) (int64_t) (err < 0 ? err : -ENOMEM);
    }

    kobj_init(&v->obj, H_TYPE_VMO, &vmo_ops, 0);
    int h = handle_create(p, &v->obj, H_RIGHTS_VMO);
    kobj_put(&v->obj);
    return (uint64_t) (int64_t) h;
}

/* A VMO handle becomes an ordinary fd backed by the same vmofs vnode. */
vfile_t *vmo_file_open(kobject_t *o, uint32_t rights, int *err) {
    if(o == NULL || o->type != H_TYPE_VMO) {
        *err = -EINVAL;
        return NULL;
    }
    int mode = 0;
    if(rights & H_RIGHT_READ) mode |= VFS_READ;
    if(rights & H_RIGHT_WRITE) mode |= VFS_WRITE;
    if(mode == 0) {
        *err = -EACCES;
        return NULL;
    }
    return vfs_open_vnode(((vmo_t *) o)->rw->vn, mode, err);
}
