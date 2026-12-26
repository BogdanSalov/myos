/*
 * The fd <-> handle bridge (kernel/include/proc/handle_fd.h, kernel/include/shared/handle.h):
 * an open file (vfile_t, kernel/fs/vfs.c) is a kernel object of type H_TYPE_FD; a
 * descriptor and a handle are two names of that one object (like dup). So a
 * pipe, terminal, pty or socket can be waited on with h_wait_many or bound to a
 * port next to events, channels and timers.
 */

#include <proc/handle_fd.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/fd.h>
#include <fs/vfs.h>
#include <shared/fcntl.h>
#include <shared/errno.h>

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
    int h = handle_create(p, &f->obj, r);
    fd_put(f);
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
        vfile_t *f = (vfile_t *) o;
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
