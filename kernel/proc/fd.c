#include <proc/fd.h>
#include <proc/sched.h>
#include <shared/errno.h>
#include <shared/fcntl.h>
#include <panic.h>

vfile_t *fd_get(process_t *p, int fd) {
    if(p == NULL || fd < 0 || fd >= PROC_MAX_FILES)
        return NULL;
    uint64_t f = spin_lock_irqsave(&p->fd_lock);
    vfile_t *file = vfs_dup((vfile_t *) p->files[fd]);
    spin_unlock_irqrestore(&p->fd_lock, f);
    return file;
}

void fd_put(vfile_t *f) {
    vfs_close(f);
}

int fd_install(process_t *p, int min, vfile_t *f, int cloexec) {
    if(min < 0)
        min = 0;
    uint64_t fl = spin_lock_irqsave(&p->fd_lock);
    for(int fd = min; fd < PROC_MAX_FILES; fd++) {
        if(p->files[fd] == NULL) {
            p->files[fd] = f;
            p->fd_flags[fd] = cloexec ? FD_CLOEXEC : 0;
            spin_unlock_irqrestore(&p->fd_lock, fl);
            return fd;
        }
    }
    spin_unlock_irqrestore(&p->fd_lock, fl);
    return -EMFILE;
}

vfile_t *fd_remove(process_t *p, int fd) {
    if(fd < 0 || fd >= PROC_MAX_FILES)
        return NULL;
    uint64_t fl = spin_lock_irqsave(&p->fd_lock);
    vfile_t *f = p->files[fd];
    p->files[fd] = NULL;
    p->fd_flags[fd] = 0;
    spin_unlock_irqrestore(&p->fd_lock, fl);
    return f;
}

vfile_t *fd_replace(process_t *p, int fd, vfile_t *f, int cloexec) {
    if(fd < 0 || fd >= PROC_MAX_FILES)
        return NULL;
    uint64_t fl = spin_lock_irqsave(&p->fd_lock);
    vfile_t *old = p->files[fd];
    p->files[fd] = f;
    p->fd_flags[fd] = cloexec ? FD_CLOEXEC : 0;
    spin_unlock_irqrestore(&p->fd_lock, fl);
    return old;
}

/*
 * The borrowed files of the running thread: one reference per file and call,
 * however many times the call looks the descriptor up (poll does it after every
 * wakeup). More than fits: the file is used without a reference of its own (as
 * before threads), which is only unsafe if another thread closes it meanwhile
 */
vfile_t *fd_borrow(int fd) {
    process_t *p = get_cur_proc();
    thread_t *t = get_cur_thread();
    if(p == NULL || t == NULL || fd < 0 || fd >= PROC_MAX_FILES)
        return NULL;
    int max = (int) (sizeof(t->borrowed) / sizeof(t->borrowed[0]));
    uint64_t fl = spin_lock_irqsave(&p->fd_lock);
    vfile_t *f = p->files[fd];
    if(f) {
        int i;
        for(i = 0; i < t->n_borrowed; i++)
            if(t->borrowed[i] == f)
                break;
        if(i == t->n_borrowed && i < max) {
            t->borrowed[t->n_borrowed++] = vfs_dup(f);
        }
    }
    spin_unlock_irqrestore(&p->fd_lock, fl);
    return f;
}

void fd_table_copy(process_t *dst, process_t *src) {
    uint64_t fl = spin_lock_irqsave(&src->fd_lock);
    for(int i = 0; i < PROC_MAX_FILES; i++) {
        dst->files[i] = vfs_dup((vfile_t *) src->files[i]);
        dst->fd_flags[i] = src->fd_flags[i];
    }
    spin_unlock_irqrestore(&src->fd_lock, fl);
}

// At the end of a system call (interrupts on: the last close may sleep)
void fd_release_borrowed() {
    thread_t *t = get_cur_thread();
    if(t == NULL)
        return;
    while(t->n_borrowed > 0) {
        vfile_t *f = t->borrowed[--t->n_borrowed];
        t->borrowed[t->n_borrowed] = NULL;
        vfs_close(f);
    }
}
