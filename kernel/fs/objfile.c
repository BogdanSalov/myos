/*
 * Files that stand for a kernel object (kernel/include/fs/objfile.h): vnodes of
 * "anon_inodefs", a mount without a path, like the pipes. The object is in
 * f->priv, the tag in the vnode.
 */

#include <fs/objfile.h>
#include <proc/handle.h>
#include <proc/fd.h>
#include <proc/mutex.h>
#include <proc/sched.h>
#include <shared/fcntl.h>
#include <shared/errno.h>

static mount_t *obj_mnt;
static mutex_t obj_mnt_lock = MUTEX_INIT;
static uint64_t next_ino = 1;

static const vnode_ops_t obj_vnode_ops = { 0 };
static const file_ops_t obj_root_fops = { 0 };

static int objfs_mount(mount_t *m, void *data) {
    (void) data;
    m->root = vnode_new(m, 0, FS_DIR, &obj_vnode_ops, &obj_root_fops, NULL);
    return m->root ? VFS_OK : VFS_ENOMEM;
}

static fs_type_t objfs_type = {
    .name = "anon_inodefs",
    .mount = objfs_mount,
    .flags = FS_IO_UNLOCKED,
};

int objfile_install(kobject_t *o, const file_ops_t *fops, int tag, int flags) {
    mutex_lock(&obj_mnt_lock);
    if(obj_mnt == NULL)
        obj_mnt = vfs_kern_mount(&objfs_type, "anon_inode", NULL);
    mutex_unlock(&obj_mnt_lock);
    if(obj_mnt == NULL)
        return -ENOMEM;
    mutex_lock(obj_mnt->lock);
    vnode_t *vn = vnode_new(obj_mnt, ++next_ino, FS_FILE, &obj_vnode_ops, fops, (void *) (uintptr_t) tag);
    mutex_unlock(obj_mnt->lock);
    if(vn == NULL)
        return -ENOMEM;
    int err;
    vfile_t *f = vfs_open_vnode(vn, VFS_READ | (fops->write ? VFS_WRITE : 0) |
                                ((flags & O_NONBLOCK) ? VFS_NONBLOCK : 0), &err);
    if(f)
        f->priv = handle_hold(o);
    // The open file holds the vnode now
    mutex_lock(obj_mnt->lock);
    vnode_put(vn);
    mutex_unlock(obj_mnt->lock);
    if(f == NULL)
        return err;
    int fd = fd_install(get_cur_proc(), 0, f, (flags & O_CLOEXEC) != 0);
    if(fd < 0)
        vfs_close(f);
    return fd;
}

kobject_t *objfile_object(vfile_t *f) {
    return f && f->vn->fops->released == objfile_released ? f->priv : NULL;
}

int objfile_tag(vfile_t *f) {
    return (int) (uintptr_t) f->vn->priv;
}

kobject_t *objfile_get(vfile_t *f, const file_ops_t *fops) {
    return f && f->vn->fops == fops ? f->priv : NULL;
}

int objfile_poll(vfile_t *f) {
    uint32_t s = kobj_signals(f->priv);
    // A timer that fired is a descriptor that can be read
    return signals_to_poll(s | ((s & H_SIGNAL_SIGNALED) ? H_SIGNAL_READABLE : 0));
}

sigsrc_t *objfile_source(vfile_t *f) {
    return &((kobject_t *) f->priv)->src;
}

void objfile_released(vfile_t *f) {
    handle_drop(f->priv);
}
