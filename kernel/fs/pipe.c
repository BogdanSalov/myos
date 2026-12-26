/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

/*
 * Pipes: a 4KB ring buffer with a read end and a write end (two open files of one
 * vnode, on a mount that has no path).
 *
 *  - read waits while the pipe is empty; it gives the end of the data (0) when
 *    every write end is closed
 *  - write waits while the pipe is full; with no read end left it fails with
 *    EPIPE and the writer is stopped (like SIGPIPE on Unix)
 *  - waiting gives the CPU to the other threads; Ctrl+C / kill interrupt it
 *  - O_NONBLOCK (VFS_NONBLOCK): EAGAIN instead of waiting; poll sees POLLIN
 *    (data or no writers), POLLOUT (room), POLLHUP (the other end is closed)
 */

#include <arch/x86_64/hal.h>
#include <shared/string.h>
#include <fs/vfs.h>
#include <fs/pipe.h>
#include <proc/signal.h>
#include <proc/waitq.h>
#include <mm/kheap.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/mutex.h>
#include <proc/spinlock.h>
#include <shared/poll.h>
#include <shared/errno.h>

#define PIPE_SIZE 4096

typedef struct {
    uint8_t buf[PIPE_SIZE];
    uint32_t head;          // next byte to read
    uint32_t count;         // bytes in the buffer
    int readers;            // open read ends
    int writers;            // open write ends
    waitq_t wq;             // readers and writers waiting
    sigsrc_t rsrc, wsrc;    // who watches the read end, the write end
    spinlock_t lock;        // the fields above (the ends may be on two CPUs)
} pipe_t;

static mount_t *pipe_mnt = NULL;
static uint64_t next_ino = 1;

static int pipe_open(vfile_t *f) {
    pipe_t *p = (pipe_t *) f->vn->priv;
    uint64_t flags = spin_lock_irqsave(&p->lock);
    if(f->mode & VFS_READ)
        p->readers++;
    if(f->mode & VFS_WRITE)
        p->writers++;
    spin_unlock_irqrestore(&p->lock, flags);
    return VFS_OK;
}

static void pipe_close(vfile_t *f) {
    pipe_t *p = (pipe_t *) f->vn->priv;
    uint64_t flags = spin_lock_irqsave(&p->lock);
    if(f->mode & VFS_READ)
        p->readers--;
    if(f->mode & VFS_WRITE)
        p->writers--;
    spin_unlock_irqrestore(&p->lock, flags);
    waitq_wake(&p->wq);
    sigsrc_notify(&p->rsrc, SIG_ANY);
    sigsrc_notify(&p->wsrc, SIG_ANY);
}

static int64_t pipe_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) off;
    pipe_t *p = (pipe_t *) f->vn->priv;
    process_t *me = get_cur_proc();
    if(n == 0)
        return 0;
    while(1) {
        uint64_t flags = spin_lock_irqsave(&p->lock);
        if(p->count > 0) {
            uint64_t got = (n < p->count) ? n : p->count;
            for(uint64_t i = 0; i < got; i++)
                ((uint8_t *) buf)[i] = p->buf[(p->head + i) % PIPE_SIZE];
            p->head = (p->head + got) % PIPE_SIZE;
            p->count -= got;
            spin_unlock_irqrestore(&p->lock, flags);
            waitq_wake(&p->wq);     // room for the writers
            sigsrc_notify(&p->wsrc, H_SIGNAL_WRITABLE);
            return got;
        }
        if(p->writers == 0) {
            spin_unlock_irqrestore(&p->lock, flags);
            return 0;       // end of the data
        }
        if(f->mode & VFS_NONBLOCK) {
            spin_unlock_irqrestore(&p->lock, flags);
            return -EAGAIN;
        }
        waitq_reason("pipe");
        int r = waitq_sleep_lock(&p->wq, 0, &p->lock);
        spin_unlock_irqrestore(&p->lock, flags);
        if(r < 0 || (me && proc_interrupted(me)))
            return VFS_EINTR;
    }
}

static int64_t pipe_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) off;
    pipe_t *p = (pipe_t *) f->vn->priv;
    process_t *me = get_cur_proc();
    uint64_t done = 0;
    while(done < n) {
        uint64_t flags = spin_lock_irqsave(&p->lock);
        if(p->readers == 0) {
            spin_unlock_irqrestore(&p->lock, flags);
            // Nobody will read: SIGPIPE (ends the writer unless it catches or ignores it)
            if(me && !proc_is_kernel(me))
                proc_signal(me, SIGPIPE);
            return done ? (int64_t) done : VFS_EPIPE;
        }
        uint64_t room = PIPE_SIZE - p->count;
        uint64_t k = n - done;
        if(k > room)
            k = room;
        for(uint64_t i = 0; i < k; i++)
            p->buf[(p->head + p->count + i) % PIPE_SIZE] = ((const uint8_t *) buf)[done + i];
        p->count += k;
        done += k;
        if(k) {
            waitq_wake(&p->wq);     // data for the readers
            sigsrc_notify(&p->rsrc, H_SIGNAL_READABLE);
        }
        if(done == n) {
            spin_unlock_irqrestore(&p->lock, flags);
            break;
        }
        if(k == 0 && (f->mode & VFS_NONBLOCK)) {
            spin_unlock_irqrestore(&p->lock, flags);
            return done ? (int64_t) done : -EAGAIN;
        }
        if(k == 0)
            waitq_reason("pipe");
        int r = (k == 0) ? waitq_sleep_lock(&p->wq, 0, &p->lock) : 0;     // full: wait for the reader
        spin_unlock_irqrestore(&p->lock, flags);
        if(r < 0 || (me && proc_interrupted(me)))
            return done ? (int64_t) done : VFS_EINTR;
    }
    return done;
}

static uint64_t pipe_size(vfile_t *f) {
    pipe_t *p = (pipe_t *) f->vn->priv;
    return p->count;
}

static int pipe_poll(vfile_t *f) {
    pipe_t *p = (pipe_t *) f->vn->priv;
    int ev = 0;
    uint64_t flags = spin_lock_irqsave(&p->lock);
    if(f->mode & VFS_READ) {
        if(p->count > 0)
            ev |= POLLIN;
        if(p->writers == 0)
            ev |= POLLHUP;
    }
    if(f->mode & VFS_WRITE) {
        if(p->readers == 0)
            ev |= POLLERR;
        else if(p->count < PIPE_SIZE)
            ev |= POLLOUT;
    }
    spin_unlock_irqrestore(&p->lock, flags);
    return ev;
}

static sigsrc_t *pipe_source(vfile_t *f) {
    pipe_t *p = (pipe_t *) f->vn->priv;
    return (f->mode & VFS_READ) ? &p->rsrc : &p->wsrc;
}

static void pipe_release(vnode_t *vn) {
    kfree(vn->priv);
}

static const vnode_ops_t pipe_vnode_ops = { .release = pipe_release };
static const file_ops_t pipe_file_ops = {
    .open = pipe_open,
    .read = pipe_read,
    .write = pipe_write,
    .size = pipe_size,
    .close = pipe_close,
    .poll = pipe_poll,
    .source = pipe_source,
    .stream = 1,
};
static const vnode_ops_t pipe_root_ops = { 0 };
static const file_ops_t pipe_root_fops = { 0 };

static int pipefs_mount(mount_t *m, void *data) {
    (void) data;
    m->root = vnode_new(m, 0, FS_DIR, &pipe_root_ops, &pipe_root_fops, NULL);
    return m->root ? VFS_OK : VFS_ENOMEM;
}

static fs_type_t pipefs_type = {
    .name = "pipefs",
    .mount = pipefs_mount,
    .flags = FS_IO_UNLOCKED,
};

/**
 * Creates a pipe: *rd is the read end, *wr the write end. 0 or a negative error
 */
int pipe_create(vfile_t **rd, vfile_t **wr) {
    if(pipe_mnt == NULL) {
        pipe_mnt = vfs_kern_mount(&pipefs_type, "pipe", NULL);
        if(pipe_mnt == NULL)
            return VFS_ENOMEM;
    }
    pipe_t *p = kmalloc(sizeof(pipe_t));
    if(p == NULL)
        return VFS_ENOMEM;
    memset(p, 0, sizeof(pipe_t));
    spinlock_init(&p->lock, "pipe");
    spinlock_init(&p->rsrc.lock, "pipe source");
    spinlock_init(&p->wsrc.lock, "pipe source");

    mutex_lock(pipe_mnt->lock);
    vnode_t *vn = vnode_new(pipe_mnt, ++next_ino, FS_FILE, &pipe_vnode_ops, &pipe_file_ops, p);
    mutex_unlock(pipe_mnt->lock);
    if(vn == NULL) {
        kfree(p);
        return VFS_ENOMEM;
    }
    int err;
    *rd = vfs_open_vnode(vn, VFS_READ, &err);
    *wr = *rd ? vfs_open_vnode(vn, VFS_WRITE, &err) : NULL;
    if(*rd && *wr == NULL) {
        vfs_close(*rd);
        *rd = NULL;
    }
    // The open files hold the vnode now
    mutex_lock(pipe_mnt->lock);
    vnode_put(vn);
    mutex_unlock(pipe_mnt->lock);
    return (*rd && *wr) ? VFS_OK : err;
}
