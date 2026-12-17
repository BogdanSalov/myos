/*
 * The fd <-> handle bridge (kernel/include/proc/handle_fd.h, kernel/include/shared/handle.h):
 * an object of type H_TYPE_FD holds a reference to an open file (vfile_t),
 * so a pipe, terminal, pty or socket can be waited on with h_wait_many next
 * to events, channels and timers.
 *
 * The file is shared, not copied: the fd and the handle are two references
 * to one open file (like dup). The signals come from vfs_poll() when someone
 * asks (get_signals); the drivers already call poll_notify() whenever their
 * poll answer changes, and poll_notify() wakes the h_wait_* callers watching
 * such objects (kobj_poll_notify), so the drivers need nothing new.
 */

#include <proc/handle_fd.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/fd.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/poll.h>
#include <shared/fcntl.h>
#include <shared/errno.h>

typedef struct fd_obj {
    kobject_t obj;              // first: the handle code sees a kobject_t
    vfile_t *file;              // one reference of its own
} fd_obj_t;

static void fd_obj_destroy(kobject_t *o) {
    fd_obj_t *fo = (fd_obj_t *) o;
    vfs_close(fo->file);        // may sleep: destroy runs in thread context
    kfree(fo);
}

/*
 * poll bits -> signals, one to one. As with poll, a pipe whose reader is gone
 * shows ERROR on the write end (and PEER_CLOSED only on the read end)
 */
static uint32_t fd_obj_signals(kobject_t *o) {
    int ev = vfs_poll(((fd_obj_t *) o)->file);
    uint32_t s = 0;
    if(ev & POLLIN)
        s |= H_SIGNAL_READABLE;
    if(ev & POLLOUT)
        s |= H_SIGNAL_WRITABLE;
    if(ev & POLLHUP)
        s |= H_SIGNAL_PEER_CLOSED;
    if(ev & (POLLERR | POLLNVAL))
        s |= H_SIGNAL_ERROR;
    return s;
}

// The file like /proc/<pid>/fd shows it: access, filesystem, inode
static void fd_obj_describe(kobject_t *o, kobj_desc_t *d) {
    vfile_t *f = ((fd_obj_t *) o)->file;
    snprintf(d->info, sizeof(d->info), "file=%s:%lu %s%s", f->vn->mnt ? f->vn->mnt->fsname : "?",
             (unsigned long) f->vn->ino, (f->mode & VFS_READ) ? "r" : "-", (f->mode & VFS_WRITE) ? "w" : "-");
}

static const kobject_ops_t fd_obj_ops = {
    .name = "fd",
    .destroy = fd_obj_destroy,
    .get_signals = fd_obj_signals,
    .describe = fd_obj_describe,
};

// What a handle to f may have at most: READ / WRITE as the file was opened
static uint32_t fd_rights_max(vfile_t *f) {
    uint32_t r = H_RIGHTS_FD;
    if(f->mode & VFS_READ)
        r |= H_RIGHT_READ;
    if(f->mode & VFS_WRITE)
        r |= H_RIGHT_WRITE;
    return r;
}

uint64_t sys_h_from_fd(uint64_t fd, uint64_t rights) {
    process_t *p = get_cur_proc();
    vfile_t *f = fd_get(p, (int) fd);
    if(f == NULL)
        return (uint64_t) -EBADF;
    uint32_t max = fd_rights_max(f), r = (uint32_t) rights;
    if(r == H_RIGHT_SAME_RIGHTS)
        r = max;
    else if(r & ~max) {
        fd_put(f);
        return (uint64_t) -EINVAL;
    }
    fd_obj_t *fo = kmalloc(sizeof(fd_obj_t));
    if(fo == NULL) {
        fd_put(f);
        return (uint64_t) -ENOMEM;
    }
    fo->file = f;               // fd_get's reference is now the object's
    kobj_init(&fo->obj, H_TYPE_FD, &fd_obj_ops, 0);
    int h = handle_create(p, &fo->obj, r);
    kobj_put(&fo->obj);         // on error this destroys it and closes f
    return (uint64_t) (int64_t) h;
}

uint64_t sys_fd_from_h(uint64_t h, uint64_t flags) {
    if(flags & ~(uint64_t) O_CLOEXEC)
        return (uint64_t) -EINVAL;
    process_t *p = get_cur_proc();
    kobject_t *o;
    uint32_t rights;
    /*
     * First identify an FD handle without asking for rights. Otherwise a valid
     * FD handle missing DUPLICATE would return EACCES here, then be mistaken
     * for a VMO below and lose that error as EINVAL.
     */
    int err = handle_get(p, (int) h, H_TYPE_FD, 0, &o, &rights);
    if(err == 0) {
        if(!(rights & H_RIGHT_DUPLICATE)) {
            kobj_put(o);
            return (uint64_t) -EACCES;
        }
        vfile_t *f = ((fd_obj_t *) o)->file;
        uint32_t need = fd_rights_max(f) & (H_RIGHT_READ | H_RIGHT_WRITE);
        if(need & ~rights) {
            kobj_put(o);
            return (uint64_t) -EACCES;
        }
        vfs_dup(f);
        int fd = fd_install(p, 0, f, (flags & O_CLOEXEC) != 0);
        if(fd < 0)
            vfs_close(f);
        kobj_put(o);
        return (uint64_t) (int64_t) fd;
    }
    if(err != -EINVAL)
        return (uint64_t) (int64_t) err;

    /* VMO -> fd: the descriptor refers to the same vmofs vnode, not a copy. */
    err = handle_get(p, (int) h, H_TYPE_VMO, H_RIGHT_DUPLICATE, &o, &rights);
    if(err < 0)
        return (uint64_t) (int64_t) err;
    int ferr = 0;
    vfile_t *f = vmo_file_open(o, rights, &ferr);
    kobj_put(o);
    if(f == NULL)
        return (uint64_t) (int64_t) ferr;
    int fd = fd_install(p, 0, f, (flags & O_CLOEXEC) != 0);
    if(fd < 0)
        vfs_close(f);
    return (uint64_t) (int64_t) fd;
}
