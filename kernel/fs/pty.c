/*
 * Pseudo-terminals: /dev/ptmx and /dev/pts/N (kernel/include/shared/termios.h)
 *
 * A terminal emulator (a console window of the compositor) opens /dev/ptmx and
 * gets the master end of a new terminal; programs (a shell) use the slave end
 * /dev/pts/N like any terminal. What the master writes is what was typed, what
 * the programs write comes out of the master to be drawn.
 *
 * Between the two is the terminal core (kernel/fs/tty.c): line discipline, termios,
 * sessions. A pty is a terminal whose output the master reads and whose input
 * the master writes. When the master closes, the foreground group gets SIGHUP,
 * slave reads give 0 and writes EIO; when every slave is closed, master reads
 * give EIO (the emulator knows the shell ended).
 *
 * Writes of the master never wait: they take what fits in the input (4KB) and
 * return less or EAGAIN; the end of a line over 1KB is dropped. Slave writes wait
 * for room in the output (4KB) unless O_NONBLOCK.
 */

#include <fs/pty.h>
#include <fs/tty.h>
#include <fs/vfs.h>
#include <fs/devfs.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/termios.h>
#include <proc/subject.h>

static int master_open[PTY_MAX];    // tty lock held
// Whose terminal it is: who opened the master (NULL: the system). Changed with
// the tty lock held, one reference
static subject_t *master_subject[PTY_MAX];

static void pty_closed(tty_t *t);
static const tty_driver_t pty_driver = { .output = NULL, .closed = pty_closed };

// Both ends gone: the slot is free again
static void maybe_release(tty_t *t) {
    uint64_t flags;
    tty_lock_all(&flags);
    int gone = t->used && t->drv == &pty_driver && !master_open[t->index] && t->opens == 0;
    if(gone)
        t->drv = NULL;      // released once
    tty_unlock_all(flags);
    if(gone)
        tty_release(t);
}

static void pty_closed(tty_t *t) {
    maybe_release(t);
}

/* ------------------------------------------------------------------------- */
/* Master: /dev/ptmx                                                         */
/* ------------------------------------------------------------------------- */

static int ptmx_open(vfile_t *f) {
    tty_t *t = tty_create(TTY_PTY_FIRST, TTY_PTY_LAST, &pty_driver, NULL);
    if(t == NULL)
        return -ENOSPC;
    uint64_t flags;
    tty_lock_all(&flags);
    master_open[t->index] = 1;
    master_subject[t->index] = subject_get(subject_current());
    tty_unlock_all(flags);
    f->priv = t;
    return 0;
}

static void ptmx_close(vfile_t *f) {
    tty_t *t = f->priv;
    if(t == NULL)
        return;
    uint64_t flags;
    tty_lock_all(&flags);
    master_open[t->index] = 0;
    subject_t *s = master_subject[t->index];
    master_subject[t->index] = NULL;
    tty_unlock_all(flags);
    subject_put(s);
    f->priv = NULL;
    tty_hangup(t);
    maybe_release(t);
}

static int64_t ptmx_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) off;
    return tty_out_read(f->priv, f, buf, n);
}

static int64_t ptmx_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) off;
    // Never waits, so that a terminal emulator can't block against a program that
    // waits for its output to be read: the rest is the caller's to write again
    uint64_t done = tty_input_fit(f->priv, buf, n);
    return done || n == 0 ? (int64_t) done : -EAGAIN;
}

static int ptmx_poll(vfile_t *f) {
    return tty_out_poll(f->priv);
}

static sigsrc_t *ptmx_source(vfile_t *f) {
    return &((tty_t *) f->priv)->dev_src;
}

static int ptmx_ioctl(vfile_t *f, uint64_t req, void *arg) {
    tty_t *t = f->priv;
    if(req == TIOCGPTN) {
        process_t *me = get_cur_proc();
        if(me == NULL || !vmm_user_ok(proc_pdir(me), (vmm_addr_t) arg, sizeof(int), 1))
            return -EFAULT;
        *(int *) arg = t->index - TTY_PTY_FIRST;
        return 0;
    }
    // Linux locks a new slave until unlockpt(); here a slave can be opened as
    // soon as the master exists, so the lock is accepted and always reads 0.
    if(req == TIOCSPTLCK || req == TIOCGPTLCK) {
        process_t *me = get_cur_proc();
        if(me == NULL || !vmm_user_ok(proc_pdir(me), (vmm_addr_t) arg, sizeof(int), req == TIOCGPTLCK))
            return -EFAULT;
        if(req == TIOCGPTLCK)
            *(int *) arg = 0;
        return 0;
    }
    return tty_ioctl(t, 1, req, arg);
}

static const file_ops_t ptmx_ops = {
    .open = ptmx_open,
    .read = ptmx_read,
    .write = ptmx_write,
    .close = ptmx_close,
    .ioctl = ptmx_ioctl,
    .poll = ptmx_poll,
    .source = ptmx_source,
    .stream = 1,
};

/* ------------------------------------------------------------------------- */
/* Slaves: /dev/pts/N                                                        */
/* ------------------------------------------------------------------------- */

// The terminal of pty N if its master is open
static tty_t *pty_tty(int idx) {
    uint64_t flags;
    tty_lock_all(&flags);
    tty_t *t = tty_get(TTY_PTY_FIRST + idx);
    if(t && (t->drv != &pty_driver || !master_open[t->index]))
        t = NULL;
    tty_unlock_all(flags);
    return t;
}

// The terminals of other subjects are closed to a program, unless one is its
// own controlling terminal (a login shell on a pty of the system)
static int may_open(tty_t *t) {
    uint64_t flags;
    tty_lock_all(&flags);
    int ok = subject_within(master_subject[t->index], subject_current()) || tty_is_ctty(get_cur_proc(), t);
    tty_unlock_all(flags);
    return ok;
}

static int pts_open(vfile_t *f) {
    int idx = (int) (uintptr_t) f->vn->priv;
    tty_t *t = pty_tty(idx);
    if(t == NULL)
        return -EIO;
    if(!may_open(t))
        return -EACCES;
    int r = tty_open(t, f);
    if(r == 0)
        f->priv = t;
    return r;
}

static void pts_close(vfile_t *f) {
    tty_t *t = f->priv;
    if(t == NULL)
        return;
    f->priv = NULL;
    tty_close(t);
}

static int64_t pts_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) off;
    return tty_read(f->priv, f, buf, n);
}

static int64_t pts_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) off;
    return tty_write(f->priv, f, buf, n);
}

static int pts_poll(vfile_t *f) {
    return tty_poll(f->priv);
}

static sigsrc_t *pts_source(vfile_t *f) {
    return &((tty_t *) f->priv)->src;
}

static int pts_ioctl(vfile_t *f, uint64_t req, void *arg) {
    return tty_ioctl(f->priv, 0, req, arg);
}

static const file_ops_t pts_ops = {
    .open = pts_open,
    .read = pts_read,
    .write = pts_write,
    .close = pts_close,
    .ioctl = pts_ioctl,
    .poll = pts_poll,
    .source = pts_source,
    .stream = 1,
};
static const vnode_ops_t pts_vnode_ops = { 0 };

/* ------------------------------------------------------------------------- */
/* The /dev/pts directory                                                    */
/* ------------------------------------------------------------------------- */

static int parse_index(const char *name) {
    if(name[0] < '0' || name[0] > '9' || (name[0] == '0' && name[1]))
        return -1;
    int v = 0;
    for(const char *c = name; *c; c++) {
        if(*c < '0' || *c > '9' || v > PTY_MAX)
            return -1;
        v = v * 10 + (*c - '0');
    }
    return v < PTY_MAX ? v : -1;
}

static int alive(int i) {
    return pty_tty(i) != NULL;
}

static int ptsdir_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    int i = parse_index(name);
    if(i < 0 || !alive(i))
        return VFS_ENOENT;
    vnode_t *vn = vnode_find(dir->mnt, (uint64_t) i + 1);
    if(vn == NULL)
        vn = vnode_new(dir->mnt, (uint64_t) i + 1, FS_FILE, &pts_vnode_ops, &pts_ops, (void *) (uintptr_t) i);
    if(vn == NULL)
        return VFS_ENOMEM;
    *out = vn;
    return VFS_OK;
}

static int ptsdir_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    (void) dir;
    memset(out, 0, sizeof(*out));
    if(pos > 0x7FFFFFFF)
        return 0;
    int index = (int) pos;
    for(int i = 0; i < PTY_MAX; i++) {
        if(!alive(i))
            continue;
        if(index-- == 0) {
            if(i >= 10) {
                out->name[0] = '0' + i / 10;
                out->name[1] = '0' + i % 10;
            } else {
                out->name[0] = '0' + i;
            }
            return 1;
        }
    }
    return 0;
}

static const vnode_ops_t ptsdir_ops = { .lookup = ptsdir_lookup, .readdir = ptsdir_readdir };
static const file_ops_t ptsdir_fops = { 0 };

static int ptsfs_mount(mount_t *m, void *data) {
    (void) data;
    strcpy(m->fsname, "devpts");
    m->root = vnode_new(m, 0, FS_DIR, &ptsdir_ops, &ptsdir_fops, NULL);
    return m->root ? VFS_OK : VFS_ENOMEM;
}

static fs_type_t ptsfs_type = {
    .name = "devpts",
    .mount = ptsfs_mount,
    .flags = FS_IO_UNLOCKED,
};

int pty_slave_is(vfile_t *f) {
    return f && f->vn && f->vn->fops == &pts_ops;
}

int pty_is(vfile_t *f) {
    return f && f->vn && (f->vn->fops == &pts_ops || f->vn->fops == &ptmx_ops);
}

void pty_register() {
    devfs_register("ptmx", &ptmx_ops, 0, NULL);
}

void pty_init() {
    vfs_mount("/dev/pts", &ptsfs_type, "devpts", NULL);
}
