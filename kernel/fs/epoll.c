/*
 * epoll of Linux: a file for a port (kernel/proc/port.c), which does the work.
 * Here are only the descriptors, the numbers of the ABI and the errors. The key of a
 * binding is the program's epoll_data, its id the descriptor: like on Linux
 * the same file under two descriptors is watched twice, and a file leaves when
 * its last descriptor is closed.
 *
 * EPOLLEXCLUSIVE and EPOLLWAKEUP are accepted and change nothing.
 */

#include <fs/epoll.h>
#include <fs/objfile.h>
#include <proc/port.h>
#include <proc/fd.h>
#include <proc/sched.h>
#include <mm/paging.h>
#include <mm/uaccess.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/sys/epoll.h>

#define R(v)    ((uint64_t) (int64_t) (v))

static const file_ops_t epoll_ops = { OBJFILE_OPS };

uint64_t sys_epoll_create1(uint64_t flags) {
    if(flags & ~(uint64_t) EPOLL_CLOEXEC)
        return R(-EINVAL);
    port_t *p = port_new();
    if(p == NULL)
        return R(-ENOMEM);
    int fd = objfile_install((kobject_t *) p, &epoll_ops, 0, (int) flags);
    kobj_put((kobject_t *) p);
    return R(fd);
}

uint64_t sys_epoll_create(uint64_t size) {
    return (int) size <= 0 ? R(-EINVAL) : sys_epoll_create1(0);
}

static int do_ctl(vfile_t *ef, int op, vfile_t *f, int fd, const struct epoll_event *ev) {
    // Files that are always ready can't be watched
    if(f->vn->fops->poll == NULL || (f->mode & VFS_DIR))
        return -EPERM;
    port_t *p = (port_t *) objfile_get(ef, &epoll_ops);
    if(p == NULL || f == ef)
        return -EINVAL;
    if(op == EPOLL_CTL_DEL)
        return port_unbind(p, &f->obj, NULL, fd);
    if(op != EPOLL_CTL_ADD && op != EPOLL_CTL_MOD)
        return -EINVAL;
    port_watch_t w = {
        .id = fd,
        .signals = poll_to_signals((int) (ev->events & 0xFFFF)) | H_SIGNAL_ERROR | H_SIGNAL_PEER_CLOSED,
        .options = ((ev->events & EPOLLET) ? H_PORT_EDGE : 0) | ((ev->events & EPOLLONESHOT) ? H_PORT_ONCE : 0),
        .key = ev->data,
    };
    return port_bind(p, &f->obj, &w, op == EPOLL_CTL_ADD ? PORT_ADD : PORT_MODIFY);
}

uint64_t sys_epoll_ctl(uint64_t epfd, uint64_t op, uint64_t fd, uint64_t event) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    if((int) op != EPOLL_CTL_DEL && copy_from_user(&ev, (const void *) event, sizeof(ev)) < 0)
        return R(-EFAULT);
    vfile_t *ef = fd_borrow((int) epfd), *f = fd_borrow((int) fd);
    return R(ef && f ? do_ctl(ef, (int) op, f, (int) fd, &ev) : -EBADF);
}

int64_t epoll_wait_ns(uint64_t epfd, uint64_t events, uint64_t max, int64_t timeout_ns) {
    if((int) max <= 0)
        return -EINVAL;
    int n = (int) max < H_PORT_WAIT_MAX ? (int) max : H_PORT_WAIT_MAX;
    // Checked before anything leaves the queue
    if(!vmm_user_ok(proc_pdir(get_cur_proc()), events, (uint64_t) n * sizeof(struct epoll_event), 1))
        return -EFAULT;
    vfile_t *ef = fd_borrow((int) epfd);
    port_t *p = (port_t *) objfile_get(ef, &epoll_ops);
    if(p == NULL)
        return ef ? -EINVAL : -EBADF;
    h_port_packet_t got[H_PORT_WAIT_MAX];
    n = port_wait(p, got, n, timeout_ns);
    if(n < 0)
        return n == -ETIMEDOUT ? 0 : n;
    struct epoll_event out[H_PORT_WAIT_MAX];
    for(int i = 0; i < n; i++) {
        out[i].events = (uint32_t) signals_to_poll(got[i].signals) & ~(uint32_t) (POLLRDNORM | POLLWRNORM);
        out[i].data = got[i].key;
    }
    return copy_to_user((void *) events, out, (uint64_t) n * sizeof(out[0])) < 0 ? -EFAULT : n;
}

uint64_t sys_epoll_wait(uint64_t epfd, uint64_t events, uint64_t max, uint64_t timeout_ms) {
    int ms = (int) timeout_ms;
    return R(epoll_wait_ns(epfd, events, max, ms < 0 ? -1 : (int64_t) ms * (int64_t) NSEC_PER_MSEC));
}
