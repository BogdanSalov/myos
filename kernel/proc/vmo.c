/*
 * Memory objects, VMO (kernel/include/shared/handle.h): zeroed memory of a fixed size,
 * read/written by system calls, mapped shared into any number of processes and
 * copied copy-on-write.
 *
 * A VMO is a handle to a memobj_t (kernel/mm/memobj.c), which has the pages and
 * outlives the VMO while something maps it. A handle without WRITE gives
 * VMA_READONLY mappings, so mprotect can't make them writable. Device registers
 * (vmo_new_device) are a memobj_t too, one without pages.
 *
 * A VMO can also be a file descriptor (vmo_file_open): a file of "vmofs", a
 * mount without a path (like the pipes), whose vnode holds the memobj_t.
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
#include <mm/memobj.h>
#include <mm/mmap.h>
#include <mm/paging.h>
#include <mm/kheap.h>
#include <mm/uaccess.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/sys/mman.h>

typedef struct vmo {
    kobject_t obj;
    memobj_t *m;
} vmo_t;

// n clamped to the object's end
static uint64_t clamp(memobj_t *m, uint64_t off, uint64_t n) {
    if(off >= m->size)
        return 0;
    return n > m->size - off ? m->size - off : n;
}

/* ---- vmofs: a VMO as a file ---- */

static mount_t *vmo_mnt;
static mutex_t vmo_mnt_lock = MUTEX_INIT;

static int64_t vmofs_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    memobj_t *m = f->vn->priv;
    return (int64_t) memobj_read(m, buf, off, clamp(m, off, n));
}

static int64_t vmofs_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    memobj_t *m = f->vn->priv;
    n = clamp(m, off, n);
    if(n == 0)
        return off >= m->size ? -EFBIG : 0;
    uint64_t done = memobj_write(m, buf, off, n);
    return done ? (int64_t) done : -ENOMEM;
}

static uint64_t vmofs_size(vfile_t *f) {
    return ((memobj_t *) f->vn->priv)->size;
}

static memobj_t *vmofs_memobj(vfile_t *f) {
    return f->vn->priv;
}

static void vmofs_release(vnode_t *vn) {
    memobj_put(vn->priv);
    vn->priv = NULL;
}

static int vmofs_mmap_device(vfile_t *f, uint64_t off, uint64_t len, uint64_t *phys, int *wc) {
    memobj_t *m = f->vn->priv;
    if(off > m->size || len > m->size - off)
        return -EINVAL;
    *phys = m->phys + off;
    *wc = m->wc;
    return 0;
}

static const vnode_ops_t vmofs_vnode_ops = { .release = vmofs_release };
static const file_ops_t vmofs_file_ops = {
    .read = vmofs_read,
    .write = vmofs_write,
    .size = vmofs_size,
    .memobj = vmofs_memobj,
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

/* A VMO handle becomes an ordinary fd: a file with the same memory. */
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
    *err = -ENOMEM;
    mutex_lock(&vmo_mnt_lock);
    if(vmo_mnt == NULL)
        vmo_mnt = vfs_kern_mount(&vmofs_type, "vmo", NULL);
    mutex_unlock(&vmo_mnt_lock);
    if(vmo_mnt == NULL)
        return NULL;
    memobj_t *m = memobj_get(((vmo_t *) o)->m);
    mutex_lock(vmo_mnt->lock);
    vnode_t *vn = vnode_new(vmo_mnt, m->id, FS_FILE, &vmofs_vnode_ops,
                            m->phys ? &vmofs_device_fops : &vmofs_file_ops, m);
    mutex_unlock(vmo_mnt->lock);
    if(vn == NULL) {
        memobj_put(m);
        return NULL;
    }
    vn->size = m->size;
    vfile_t *f = vfs_open_vnode(vn, mode, err);
    // The open file holds the vnode now (with none, this lets go of the memory)
    mutex_lock(vmo_mnt->lock);
    vnode_put(vn);
    mutex_unlock(vmo_mnt->lock);
    return f;
}

/* ---- The object ---- */

static void vmo_destroy(kobject_t *o) {
    memobj_put(((vmo_t *) o)->m);
    kfree(o);
}

// Size and the pages in use (read without a lock)
static void vmo_describe(kobject_t *o, kobj_desc_t *d) {
    memobj_t *m = ((vmo_t *) o)->m;
    if(m->phys) {
        d->peer = ((kobject_t *) m->ctx)->koid;
        snprintf(d->info, sizeof(d->info), "size=%lu device=0x%lx%s", (unsigned long) m->size,
                 (unsigned long) m->phys, m->wc ? " wc" : "");
        return;
    }
    snprintf(d->info, sizeof(d->info), "size=%lu pages=%lu/%lu", (unsigned long) m->size,
             (unsigned long) __atomic_load_n(&m->used, __ATOMIC_RELAXED), (unsigned long) m->npages);
}

static const kobject_ops_t vmo_ops = {
    .name = "vmo",
    .destroy = vmo_destroy,
    .describe = vmo_describe,
};

// A handle of the caller to a new VMO with the memory m, whose reference is taken
// (NULL: there was no memory for it), or -errno
static int64_t new_vmo(memobj_t *m, uint32_t rights) {
    if(m == NULL)
        return -ENOMEM;
    vmo_t *v = kmalloc(sizeof(vmo_t));
    if(v == NULL) {
        memobj_put(m);
        return -ENOMEM;
    }
    memset(v, 0, sizeof(*v));
    v->m = m;
    kobj_init(&v->obj, H_TYPE_VMO, &vmo_ops, 0);
    int r = handle_create(get_cur_proc(), &v->obj, rights);
    kobj_put(&v->obj);
    return r;
}

uint64_t sys_vmo_create(uint64_t size, uint64_t flags) {
    if(flags)
        return (uint64_t) -EINVAL;
    if(size > H_VMO_MAX_SIZE)
        return (uint64_t) -EFBIG;
    return (uint64_t) new_vmo(memobj_new(size, MEMOBJ_RESERVE), H_RIGHTS_VMO);
}

static void put_owner(void *owner) {
    kobj_put(owner);
}

int64_t vmo_new_device(uint64_t phys, uint64_t size, int wc, kobject_t *owner, uint32_t rights) {
    // No pages, so no table for them either
    memobj_t *m = memobj_new(0, MEMOBJ_FIXED);
    if(m) {
        m->size = size;
        m->npages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
        m->phys = phys;
        m->wc = wc;
        m->release = put_owner;     // it stays while its memory is mapped
        m->ctx = kobj_get(owner);
    }
    return new_vmo(m, rights);
}

int64_t vmo_new_contiguous(uint64_t size, uint64_t max_addr) {
    if(size == 0)
        return -EINVAL;
    if(size > H_VMO_MAX_SIZE)
        return -EFBIG;
    memobj_t *m = memobj_new(size, MEMOBJ_FIXED);
    if(m == NULL)
        return -ENOMEM;
    uint64_t frames = 0;
    if(get_max_blocks() - get_used_blocks() >= MEMOBJ_KEEP + m->npages)
        frames = (uint64_t) pmm_malloc_contiguous_below((uint32_t) m->npages, max_addr);
    if(frames == 0) {
        memobj_put(m);
        return -ENOMEM;
    }
    memset(PHYS_TO_VIRT(frames), 0, m->npages * PAGE_SIZE);
    for(uint64_t i = 0; i < m->npages; i++) {
        if(memobj_set_page(m, i, frames + i * PAGE_SIZE, 0) < 0) {
            pmm_free_range((void *) (frames + i * PAGE_SIZE), (uint32_t) (m->npages - i));
            memobj_put(m);          // frees the ones it has
            return -ENOMEM;
        }
    }
    return new_vmo(m, H_RIGHTS_VMO);
}

memobj_t *vmo_pin(kobject_t *o) {
    memobj_t *m = ((vmo_t *) o)->m;
    if(m->phys)
        return NULL;
    memobj_pin(m);
    return memobj_get(m);
}

void vmo_unpin(memobj_t *m) {
    memobj_unpin(m);
    memobj_put(m);
}

int vmo_commit(kobject_t *o, uint64_t size) {
    memobj_t *m = ((vmo_t *) o)->m;
    return m->phys ? 0 : memobj_commit(m, size);
}

static int get_vmo(uint64_t h, uint32_t need, vmo_t **v, uint32_t *rights) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_VMO, need, &o, rights);
    if(r == 0)
        *v = (vmo_t *) o;
    return r;
}

// [off, off + n) of the object from or to the program: how many bytes, or -errno
static int64_t copy_pages(memobj_t *m, uint64_t buf, uint64_t off, uint64_t n, int write) {
    ubuf_t b;
    if(ubuf_get(&b, n) < 0)
        return -ENOMEM;
    uint64_t done = 0;
    int64_t r = 0;
    while(done < n) {
        uint64_t k = n - done < b.size ? n - done : b.size;
        if(write && (r = copy_from_user(b.data, (void *) (buf + done), k)) < 0)
            break;
        uint64_t got = write ? memobj_write(m, b.data, off + done, k) : memobj_read(m, b.data, off + done, k);
        if(!write && (r = copy_to_user((void *) (buf + done), b.data, got)) < 0)
            break;
        done += got;
        if(got < k) {
            r = -ENOMEM;
            break;
        }
    }
    ubuf_put(&b);
    return done ? (int64_t) done : r;
}

static uint64_t vmo_rw(uint64_t h, uint64_t buf, uint64_t off, uint64_t len, int write) {
    vmo_t *v;
    int r = get_vmo(h, write ? H_RIGHT_WRITE : H_RIGHT_READ, &v, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    int64_t done;
    uint64_t n = clamp(v->m, off, len);
    if(v->m->phys)
        done = -EINVAL;         // registers: only mapped
    else if(n == 0)
        done = (write && len && off >= v->m->size) ? -EFBIG : 0;
    else if(!user_ok((void *) buf, n, !write))
        done = -EFAULT;
    else
        done = copy_pages(v->m, buf, off, n, write);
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
    uint64_t size = v->m->size;
    kobj_put(&v->obj);
    return (uint64_t) (int64_t) copy_to_user_u64((uint64_t *) usize, size);
}

uint64_t sys_vmo_create_child(uint64_t h, uint64_t options, uint64_t off, uint64_t len) {
    if(options != H_VMO_CHILD_SNAPSHOT)
        return (uint64_t) -EINVAL;
    vmo_t *v;
    int r = get_vmo(h, H_RIGHT_READ | H_RIGHT_DUPLICATE, &v, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    memobj_t *copy = NULL;
    uint64_t size = v->m->size;
    // Whole pages, or up to the end: no bytes that weren't asked for in the last one
    if((off & (PAGE_SIZE - 1)) || len == 0 || off > size || len > size - off ||
       ((len & (PAGE_SIZE - 1)) && len != size - off))
        r = -EINVAL;
    else
        r = memobj_clone(v->m, off / PAGE_SIZE, len, &copy);
    kobj_put(&v->obj);
    return (uint64_t) (r < 0 ? r : new_vmo(copy, H_RIGHTS_VMO));
}

int64_t vmo_map_into(aspace_t *as, uint64_t h, uint64_t addr, uint64_t len, uint64_t options, uint64_t off,
                     int vma_flags) {
    uint64_t prot = options & (PROT_READ | PROT_WRITE | PROT_EXEC), flags = options & ~prot;
    if(flags & ~(uint64_t) MAP_FIXED)
        return -EINVAL;
    uint32_t need = H_RIGHT_MAP;
    if(prot & (PROT_READ | PROT_EXEC))
        need |= H_RIGHT_READ;
    if(prot & PROT_WRITE)
        need |= H_RIGHT_WRITE;
    vmo_t *v;
    uint32_t rights;
    int r = get_vmo(h, need, &v, &rights);
    if(r < 0)
        return r;
    uint64_t span = v->m->npages * PAGE_SIZE;
    int64_t res;
    if(len == 0 || (off & (PAGE_SIZE - 1)) || off > span || len > span - off)
        res = -EINVAL;
    else
        res = mmap_map_object(as, addr, len, (int) prot, (int) flags | vma_flags |
                              ((rights & H_RIGHT_WRITE) ? 0 : VMA_READONLY), v->m, off);
    kobj_put(&v->obj);
    return res;
}

uint64_t sys_vmo_map(uint64_t h, uint64_t addr, uint64_t len, uint64_t prot, uint64_t flags, uint64_t off) {
    if((flags & ~(uint64_t) MAP_FIXED) || (prot & ~(uint64_t) (PROT_READ | PROT_WRITE | PROT_EXEC)))
        return (uint64_t) -EINVAL;
    return (uint64_t) vmo_map_into(get_cur_proc()->as, h, addr, len, prot | flags, off, 0);
}


/* Internal size query for resource objects that retain a VMO reference. */
uint64_t vmo_object_size(kobject_t *o) {
    if(o == NULL || o->type != H_TYPE_VMO)
        return 0;
    return ((vmo_t *) o)->m->size;
}


/*
 * A VMO handle for an fd made from one (vmo_file_open). The new object has its
 * own koid but the same memory.
 */
uint64_t sys_vmo_from_fd(uint64_t fd) {
    vfile_t *f = fd_get(get_cur_proc(), (int) fd);
    if(f == NULL)
        return (uint64_t) -EBADF;
    memobj_t *m = NULL;
    if(vmo_mnt && f->vn->mnt == vmo_mnt && (f->mode & (VFS_READ | VFS_WRITE)) == (VFS_READ | VFS_WRITE))
        m = memobj_get(f->vn->priv);
    fd_put(f);
    return m ? (uint64_t) new_vmo(m, H_RIGHTS_VMO) : (uint64_t) -EINVAL;
}
