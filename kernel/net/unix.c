/*
 * Local stream sockets: AF_UNIX, SOCK_STREAM (kernel/include/shared/sys/socket.h), one
 * address family of the generic socket layer (kernel/net/socket.c).
 *
 * The channel between a graphics server and its clients: a server binds a name
 * and listens, clients connect, both sides read and write a byte stream and can
 * send open files (SCM_RIGHTS) along with the data: a client passes the memfd
 * of its window buffer, the server maps it.
 *
 *  - a connection has two rings of SOCK_BUF_SIZE bytes (one per direction),
 *    made of single pages taken from the physical memory manager
 *  - names live in a table of the kernel, not on a disk: bind gives EADDRINUSE
 *    if the name is taken, connect ECONNREFUSED if nobody listens on it.
 *    connect doesn't wait for accept: the connection waits in the listener's
 *    queue (EAGAIN when the queue is full) and data can be sent at once
 *  - descriptors travel in batches of up to SCM_MAX_FD, attached to the first
 *    data sent with them. A read that gets a batch gets only the data sent
 *    with it, and no read goes past the start of the next batch (like Linux),
 *    so the receiver gets the descriptors with their message. A plain read of
 *    that data closes them
 *  - when one side closes, the other reads the rest and then 0 (POLLHUP);
 *    writing gives EPIPE (and SIGPIPE unless MSG_NOSIGNAL)
 *
 * One spinlock (sock_lock) protects every socket and connection. Each socket has
 * its own wait queue and signal source: a change wakes the side it concerns
 * (wake, under sock_lock: the other side can't go away meanwhile).
 * Copies to and from the program happen under the lock, like pipes (the system
 * calls checked the buffers, so they can't fault).
 *
 * Not done: a socket whose own descriptor is queued to itself is never freed
 * (Linux has a garbage collector for these cycles).
 */

#include <net/socket.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <mm/mm.h>
#include <mm/memory.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/signal.h>
#include <proc/spinlock.h>
#include <proc/waitq.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/poll.h>
#include <shared/sys/socket.h>

#define SOCK_NAME_MAX   VFS_PATH_LEN

#define RPAGE       4096
#define RING_PAGES  (SOCK_BUF_SIZE / RPAGE)

typedef struct {
    uint8_t *page[RING_PAGES];  // HHDM addresses
    uint32_t head;              // next byte to read
    uint32_t count;             // bytes in the ring
} ring_t;

typedef struct fdbatch {
    uint64_t at;                // stream offset of the first byte it came with
    uint64_t len;               // bytes it came with (a read gets them alone)
    int n;
    vfile_t *f[SCM_MAX_FD];
    struct fdbatch *next;
} fdbatch_t;

struct sock;

typedef struct conn {
    struct sock *side[2];       // NULL: closed
    ring_t ring[2];             // ring[i]: bytes going to side i
    uint64_t rpos[2];           // bytes side i has read (stream offset of ring[i]'s head)
    fdbatch_t *fds[2];          // descriptors going to side i, in stream order
    int closed[2];              // side i closed its socket
    int shut_wr[2];             // side i sends no more (shutdown)
} conn_t;

enum { S_NEW, S_LISTEN, S_CONN };

typedef struct sock {
    waitq_t wq;                 // its readers, writers and accepts
    sigsrc_t src;
    int state;
    conn_t *conn;               // S_CONN
    int side;                   // 0: connected / first of a pair, 1: accepted / second
    int shut_rd;
    // A name (bind)
    int bound;
    char name[SOCK_NAME_MAX];
    struct sock *bnext;         // table of names
    // S_LISTEN: connections waiting for accept
    struct sock *queue;
    int nqueue, backlog;
    struct sock *qnext;
} sock_t;


static spinlock_t sock_lock = SPINLOCK_INIT("unix socket");
static sock_t *names = NULL;

// Something changed for s (NULL: it is closed); sock_lock held
static void wake(sock_t *s, uint32_t may_set) {
    if(s == NULL)
        return;
    waitq_wake(&s->wq);
    sigsrc_notify(&s->src, may_set);
}

// s (S_CONN) and the other side
static void wake_both(sock_t *s) {
    wake(s, SIG_ANY);
    wake(s->conn->side[1 - s->side], SIG_ANY);
}

/* ------------------------------------------------------------------------- */
/* Rings and connections                                                     */
/* ------------------------------------------------------------------------- */

static void ring_put(ring_t *r, const uint8_t *src, uint32_t n) {
    uint32_t at = (r->head + r->count) % SOCK_BUF_SIZE;
    while(n) {
        uint32_t k = RPAGE - at % RPAGE;
        if(k > n)
            k = n;
        memcpy(r->page[at / RPAGE] + at % RPAGE, src, k);
        src += k;
        n -= k;
        r->count += k;
        at = (at + k) % SOCK_BUF_SIZE;
    }
}

static void ring_get(ring_t *r, uint8_t *dst, uint32_t n) {
    while(n) {
        uint32_t k = RPAGE - r->head % RPAGE;
        if(k > n)
            k = n;
        memcpy(dst, r->page[r->head / RPAGE] + r->head % RPAGE, k);
        dst += k;
        n -= k;
        r->count -= k;
        r->head = (r->head + k) % SOCK_BUF_SIZE;
    }
}

static void conn_free(conn_t *c) {
    if(c == NULL)
        return;
    for(int i = 0; i < 2; i++)
        for(int k = 0; k < RING_PAGES; k++)
            if(c->ring[i].page[k])
                pmm_free((void *) ((uint64_t) c->ring[i].page[k] - HHDM_BASE));
    kfree(c);
}

static conn_t *conn_new() {
    conn_t *c = kmalloc(sizeof(conn_t));
    if(c == NULL)
        return NULL;
    memset(c, 0, sizeof(*c));
    for(int i = 0; i < 2; i++) {
        for(int k = 0; k < RING_PAGES; k++) {
            void *frame = pmm_malloc();
            if(frame == NULL) {
                conn_free(c);
                return NULL;
            }
            c->ring[i].page[k] = (uint8_t *) PHYS_TO_VIRT(frame);
        }
    }
    return c;
}

// Closes the files of a list of batches (no lock held: closing may wait)
static void batches_close(fdbatch_t *b) {
    while(b) {
        fdbatch_t *next = b->next;
        for(int i = 0; i < b->n; i++)
            vfs_close(b->f[i]);
        kfree(b);
        b = next;
    }
}

static void batch_append(fdbatch_t **list, fdbatch_t *b) {
    while(*list)
        list = &(*list)->next;
    b->next = NULL;
    *list = b;
}

/**
 * Side side of c goes away (sock_lock held). Its incoming batches are moved to
 * *dead (closed by the caller); if both sides are gone the connection is
 * returned to be freed
 */
static conn_t *conn_leave(conn_t *c, int side, fdbatch_t **dead) {
    c->closed[side] = 1;
    c->side[side] = NULL;
    wake(c->side[1 - side], SIG_ANY);
    fdbatch_t *b = c->fds[side];
    c->fds[side] = NULL;
    while(b) {
        fdbatch_t *next = b->next;
        batch_append(dead, b);
        b = next;
    }
    if(c->closed[1 - side]) {
        b = c->fds[1 - side];
        c->fds[1 - side] = NULL;
        while(b) {
            fdbatch_t *next = b->next;
            batch_append(dead, b);
            b = next;
        }
        return c;
    }
    return NULL;
}


/* ------------------------------------------------------------------------- */
/* Sockets                                                                   */
/* ------------------------------------------------------------------------- */

static sock_t *us(socket_t *so) {
    return (sock_t *) so->sk;
}

static sock_t *sock_alloc() {
    sock_t *s = kmalloc(sizeof(sock_t));
    if(s) {
        memset(s, 0, sizeof(*s));
        s->wq = (waitq_t) WAITQ_INIT;
        spinlock_init(&s->src.lock, "unix source");
    }
    return s;
}

/**
 * The name of a socket address: an absolute path (relative to the current
 * directory), or "@name" for the Linux abstract names (sun_path[0] == 0).
 * 0 or -errno
 */
static int addr_name(const struct sockaddr *addr, socklen_t len, char *out) {
    char path[sizeof(((struct sockaddr_un *) 0)->sun_path) + 1];
    if(len <= sizeof(sa_family_t) || len > sizeof(struct sockaddr_un))
        return -EINVAL;
    const struct sockaddr_un *a = (const struct sockaddr_un *) addr;
    if(a->sun_family != AF_UNIX)
        return -EAFNOSUPPORT;
    uint64_t n = len - sizeof(sa_family_t);
    memcpy(path, a->sun_path, n);
    path[n] = 0;
    if(path[0] == 0) {
        if(path[1] == 0)
            return -EINVAL;
        out[0] = '@';
        strcpy(out + 1, path + 1);
        return 0;
    }
    if(!vfs_make_path(get_cur_proc()->cwd, path, out))
        return -ENAMETOOLONG;
    return 0;
}

static int unix_poll(socket_t *so) {
    sock_t *s = us(so);
    int ev = 0;
    uint64_t flags = spin_lock_irqsave(&sock_lock);
    if(s->state == S_LISTEN) {
        if(s->nqueue)
            ev |= POLLIN;
    } else if(s->state == S_CONN) {
        conn_t *c = s->conn;
        int peer = 1 - s->side;
        if(c->ring[s->side].count || s->shut_rd)
            ev |= POLLIN;
        if(c->closed[peer] || c->shut_wr[peer])
            ev |= POLLIN | POLLRDHUP;   // the rest, then the end of the data
        if(c->closed[peer])
            ev |= POLLHUP | POLLERR;    // writes fail
        else if(c->shut_wr[peer] && c->shut_wr[s->side])
            ev |= POLLHUP;
        else if(!c->shut_wr[s->side] && c->ring[peer].count < SOCK_BUF_SIZE)
            ev |= POLLOUT;
    } else {
        ev |= POLLHUP;                  // not connected
    }
    spin_unlock_irqrestore(&sock_lock, flags);
    return ev;
}

static sigsrc_t *unix_source(socket_t *so) {
    return &us(so)->src;
}

static void unbind(sock_t *s) {
    if(!s->bound)
        return;
    for(sock_t **pp = &names; *pp; pp = &(*pp)->bnext) {
        if(*pp == s) {
            *pp = s->bnext;
            break;
        }
    }
    s->bound = 0;
}

/**
 * The last open of a socket went away (sockfs mount lock held), or a socket
 * that never got a file is dropped
 */
static void unix_release(socket_t *so) {
    sock_t *s = us(so);
    if(s == NULL)
        return;
    so->sk = NULL;
    fdbatch_t *dead = NULL;
    conn_t *gone[SOMAXCONN + 1];
    sock_t *queued = NULL;
    int ngone = 0;
    uint64_t flags = spin_lock_irqsave(&sock_lock);
    unbind(s);
    if(s->state == S_CONN) {
        conn_t *c = conn_leave(s->conn, s->side, &dead);
        if(c)
            gone[ngone++] = c;
        s->conn = NULL;
    } else if(s->state == S_LISTEN) {
        // Connections nobody accepted: their clients see the end
        queued = s->queue;
        for(sock_t *q = queued; q; q = q->qnext) {
            conn_t *c = conn_leave(q->conn, q->side, &dead);
            if(c)
                gone[ngone++] = c;
            q->conn = NULL;
        }
        s->queue = NULL;
        s->nqueue = 0;
    }
    s->state = S_NEW;
    spin_unlock_irqrestore(&sock_lock, flags);
    while(queued) {
        sock_t *next = queued->qnext;
        kfree(queued);
        queued = next;
    }
    for(int i = 0; i < ngone; i++)
        conn_free(gone[i]);
    batches_close(dead);    // sockets among them: the same mount lock (recursive)
    kfree(s);
}

static sock_t *find_name(const char *name) {
    for(sock_t *s = names; s; s = s->bnext)
        if(strcmp(s->name, name) == 0)
            return s;
    return NULL;
}

static int unix_bind(socket_t *so, const struct sockaddr *addr, socklen_t len) {
    char name[SOCK_NAME_MAX];
    int r = addr_name(addr, len, name);
    if(r < 0)
        return r;
    if(name[0] == 0 || strlen(name) >= SOCK_NAME_MAX)
        return -EINVAL;
    sock_t *s = us(so);
    uint64_t flags = spin_lock_irqsave(&sock_lock);
    if(s->bound || s->state != S_NEW)
        r = -EINVAL;
    else if(find_name(name))
        r = -EADDRINUSE;
    else {
        strcpy(s->name, name);
        s->bound = 1;
        s->bnext = names;
        names = s;
    }
    spin_unlock_irqrestore(&sock_lock, flags);
    return r;
}

static int unix_listen(socket_t *so, int backlog) {
    sock_t *s = us(so);
    if(backlog < 1)
        backlog = 1;
    if(backlog > SOMAXCONN)
        backlog = SOMAXCONN;
    int r = 0;
    uint64_t flags = spin_lock_irqsave(&sock_lock);
    if(!s->bound || (s->state != S_NEW && s->state != S_LISTEN))
        r = -EINVAL;
    else {
        s->state = S_LISTEN;
        s->backlog = backlog;
    }
    spin_unlock_irqrestore(&sock_lock, flags);
    return r;
}

static int unix_connect(socket_t *so, const struct sockaddr *addr, socklen_t len) {
    char name[SOCK_NAME_MAX];
    int err = addr_name(addr, len, name);
    if(err < 0)
        return err;
    sock_t *s = us(so);
    sock_t *ns = sock_alloc();
    conn_t *c = conn_new();
    if(ns == NULL || c == NULL) {
        kfree(ns);
        conn_free(c);
        return -ENOMEM;
    }
    int r = 0;
    uint64_t flags = spin_lock_irqsave(&sock_lock);
    sock_t *l = find_name(name);
    if(s->state == S_CONN)
        r = -EISCONN;
    else if(s->state == S_LISTEN)
        r = -EINVAL;
    else if(l == NULL || l->state != S_LISTEN)
        r = -ECONNREFUSED;
    else if(l->nqueue >= l->backlog)
        r = -EAGAIN;
    else {
        s->state = ns->state = S_CONN;
        s->conn = ns->conn = c;
        c->side[0] = s;
        c->side[1] = ns;
        s->side = 0;
        ns->side = 1;
        sock_t **pp = &l->queue;
        while(*pp)
            pp = &(*pp)->qnext;
        *pp = ns;
        l->nqueue++;
        wake(l, H_SIGNAL_READABLE);
        wake(s, SIG_ANY);
    }
    spin_unlock_irqrestore(&sock_lock, flags);
    if(r < 0) {
        kfree(ns);
        conn_free(c);
        return r;
    }
    return 0;
}

static int unix_accept(socket_t *so, socket_t *nso, int nonblock) {
    sock_t *s = us(so);
    process_t *me = get_cur_proc();
    sock_t *ns = NULL;
    uint64_t flags = spin_lock_irqsave(&sock_lock);
    while(1) {
        if(s->state != S_LISTEN) {
            spin_unlock_irqrestore(&sock_lock, flags);
            return -EINVAL;
        }
        if(s->queue) {
            ns = s->queue;
            s->queue = ns->qnext;
            s->nqueue--;
            ns->qnext = NULL;
            break;
        }
        if(nonblock) {
            spin_unlock_irqrestore(&sock_lock, flags);
            return -EAGAIN;
        }
        waitq_reason("socket");
        int r = waitq_sleep_lock(&s->wq, 0, &sock_lock);
        if(r < 0 || (me && proc_interrupted(me))) {
            spin_unlock_irqrestore(&sock_lock, flags);
            return -EINTR;
        }
    }
    spin_unlock_irqrestore(&sock_lock, flags);
    // If the new socket gets no file, the generic layer releases it: the
    // client then sees the end
    nso->sk = ns;
    return 0;
}

static int unix_shutdown(socket_t *so, int how) {
    sock_t *s = us(so);
    int r = 0;
    uint64_t flags = spin_lock_irqsave(&sock_lock);
    if(s->state != S_CONN)
        r = -ENOTCONN;
    else {
        if(how != SHUT_WR)
            s->shut_rd = 1;
        if(how != SHUT_RD)
            s->conn->shut_wr[s->side] = 1;
        wake_both(s);
    }
    spin_unlock_irqrestore(&sock_lock, flags);
    return r;
}

// One send of the stream (fds go with its first byte)
static int64_t stream_send(socket_t *so, const void *buf, uint64_t n, vfile_t **fds, int nfds, int flags) {
    sock_t *s = us(so);
    process_t *me = get_cur_proc();
    if(nfds < 0 || nfds > SCM_MAX_FD || (nfds > 0 && n == 0))
        return -EINVAL;
    fdbatch_t *batch = NULL;
    if(nfds > 0) {
        batch = kmalloc(sizeof(fdbatch_t));
        if(batch == NULL)
            return -ENOMEM;
        memset(batch, 0, sizeof(*batch));
        batch->n = nfds;
        for(int i = 0; i < nfds; i++)
            batch->f[i] = vfs_dup(fds[i]);
    }
    int nonblock = sock_nonblock(so, flags);
    uint64_t done = 0;
    int64_t err = 0;
    while(1) {
        uint64_t lf = spin_lock_irqsave(&sock_lock);
        if(s->state != S_CONN) {
            spin_unlock_irqrestore(&sock_lock, lf);
            err = -ENOTCONN;
            break;
        }
        conn_t *c = s->conn;
        int peer = 1 - s->side;
        if(c->closed[peer] || c->shut_wr[s->side]) {
            spin_unlock_irqrestore(&sock_lock, lf);
            if(!(flags & MSG_NOSIGNAL) && me && !proc_is_kernel(me))
                proc_signal(me, SIGPIPE);
            err = -EPIPE;
            break;
        }
        ring_t *r = &c->ring[peer];
        uint64_t k = SOCK_BUF_SIZE - r->count;
        if(k > n - done)
            k = n - done;
        if(k > 0) {
            if(batch) {
                batch->at = c->rpos[peer] + r->count;
                batch->len = k;
                batch_append(&c->fds[peer], batch);
                batch = NULL;
            }
            ring_put(r, (const uint8_t *) buf + done, (uint32_t) k);
            done += k;
            wake(c->side[peer], H_SIGNAL_READABLE);
            spin_unlock_irqrestore(&sock_lock, lf);
            if(done == n || n == 0)
                break;
            continue;
        }
        if(n == 0) {
            spin_unlock_irqrestore(&sock_lock, lf);
            break;
        }
        if(nonblock) {
            spin_unlock_irqrestore(&sock_lock, lf);
            err = -EAGAIN;
            break;
        }
        waitq_reason("socket");
        int w = waitq_sleep_lock(&s->wq, 0, &sock_lock);
        spin_unlock_irqrestore(&sock_lock, lf);
        if(w < 0 || (me && proc_interrupted(me))) {
            err = -EINTR;
            break;
        }
    }
    if(batch)
        batches_close(batch);   // never sent
    return done ? (int64_t) done : err;
}

// fds: room for *nfds open files (references for the caller); *nfds gets how
// many came, *trunc 1 if some had to be closed for lack of room. fds NULL: a
// plain read (descriptors that come with the data are closed)
static int64_t stream_recv(socket_t *so, void *buf, uint64_t n, vfile_t **fds, int *nfds, int *trunc, int flags) {
    sock_t *s = us(so);
    process_t *me = get_cur_proc();
    int room = (fds && nfds) ? *nfds : 0;
    if(nfds)
        *nfds = 0;
    if(trunc)
        *trunc = 0;
    if(n == 0)
        return 0;
    int nonblock = sock_nonblock(so, flags);
    while(1) {
        uint64_t lf = spin_lock_irqsave(&sock_lock);
        if(s->state != S_CONN) {
            spin_unlock_irqrestore(&sock_lock, lf);
            return (s->state == S_LISTEN) ? -EINVAL : -ENOTCONN;
        }
        conn_t *c = s->conn;
        int side = s->side;
        ring_t *r = &c->ring[side];
        if(r->count > 0 && !s->shut_rd) {
            uint64_t pos = c->rpos[side];
            uint64_t k = n < r->count ? n : r->count;
            fdbatch_t *got = NULL;
            fdbatch_t *b = c->fds[side];
            if(b && b->at == pos) {
                got = b;
                c->fds[side] = b->next;
                got->next = NULL;
                b = c->fds[side];
            }
            if(got && got->len < k)
                k = got->len;       // only the data the descriptors came with
            if(b && b->at < pos + k)
                k = b->at - pos;    // the next batch starts the next read
            ring_get(r, (uint8_t *) buf, (uint32_t) k);
            c->rpos[side] += k;
            wake(c->side[1 - side], H_SIGNAL_WRITABLE);
            spin_unlock_irqrestore(&sock_lock, lf);
            if(got) {
                int i = 0;
                for(; i < got->n && i < room; i++) {
                    fds[i] = got->f[i];     // its reference goes to the caller
                    got->f[i] = NULL;
                }
                if(nfds)
                    *nfds = i;
                if(i < got->n && trunc)
                    *trunc = 1;
                for(; i < got->n; i++)
                    vfs_close(got->f[i]);
                kfree(got);
            }
            return (int64_t) k;
        }
        if(s->shut_rd || c->closed[1 - side] || c->shut_wr[1 - side]) {
            spin_unlock_irqrestore(&sock_lock, lf);
            return 0;   // the end of the data
        }
        if(nonblock) {
            spin_unlock_irqrestore(&sock_lock, lf);
            return -EAGAIN;
        }
        waitq_reason("socket");
        int w = waitq_sleep_lock(&s->wq, 0, &sock_lock);
        spin_unlock_irqrestore(&sock_lock, lf);
        if(w < 0 || (me && proc_interrupted(me)))
            return -EINTR;
    }
}


/*
 * sendmsg: one iovec is sent as is; several are gathered into chunks of up to
 * SOCK_BUF_SIZE (the descriptors go with the first: a read never crosses into
 * the data of the next batch, so the data that comes with them must be one
 * send). A short write ends the call
 */
static int64_t unix_sendmsg(socket_t *so, sock_msg_t *m, int flags) {
    if(m->name)
        return -EISCONN;
    const struct iovec *iov = m->iov;
    uint64_t niov = m->niov;
    vfile_t **files = m->files;
    int nfds = m->nfds;
    if(niov <= 1)
        return stream_send(so, niov ? iov[0].iov_base : NULL, niov ? iov[0].iov_len : 0, files, nfds, flags);
    uint64_t total = iov_total(iov, niov);
    uint64_t size = total < SOCK_BUF_SIZE ? total : SOCK_BUF_SIZE;
    char *chunk = kmalloc(size ? size : 1);
    if(chunk == NULL)
        return -ENOMEM;
    int64_t sent = 0;
    uint64_t i = 0, off = 0;        // where the next chunk starts
    do {
        uint64_t n = 0;
        while(n < size && i < niov) {
            uint64_t k = iov[i].iov_len - off;
            if(k > size - n)
                k = size - n;
            memcpy(chunk + n, (char *) iov[i].iov_base + off, k);
            n += k;
            off += k;
            if(off == iov[i].iov_len) {
                i++;
                off = 0;
            }
        }
        int64_t r = stream_send(so, chunk, n, files, nfds, flags);
        if(r < 0) {
            if(sent == 0)
                sent = r;
            break;
        }
        files = NULL;       // they went with this chunk
        nfds = 0;
        sent += r;
        if((uint64_t) r < n)
            break;
    } while((uint64_t) sent < total);
    kfree(chunk);
    return sent;
}

/*
 * recvmsg: one buffer of the program as is, else through a kernel one (at
 * most 64 KB). Peers have no address: namelen 0
 */
static int64_t unix_recvmsg(socket_t *so, sock_msg_t *m, int flags) {
    const struct iovec *iov = m->iov;
    uint64_t total = 0;
    int used = -1;
    for(uint64_t i = 0; i < m->niov; i++) {
        total += iov[i].iov_len;
        if(iov[i].iov_len)
            used = (used == -1) ? (int) i : -2;
    }
    void *buf;
    char *bounce = NULL;
    if(used >= 0) {
        buf = iov[used].iov_base;
    } else if(used == -1) {
        buf = NULL;
        total = 0;
    } else {
        if(total > SOCK_BUF_SIZE)
            total = SOCK_BUF_SIZE;
        bounce = kmalloc(total);
        if(bounce == NULL)
            return -ENOMEM;
        buf = bounce;
    }
    int trunc = 0;
    int room = m->files ? m->nfds : 0;
    int64_t n = stream_recv(so, buf, total, m->files, &room, &trunc, flags);
    if(bounce) {
        if(n > 0)
            iov_to(iov, m->niov, bounce, (uint64_t) n);
        kfree(bounce);
    }
    m->nfds = n >= 0 ? room : 0;
    m->namelen = 0;
    m->flags = trunc ? MSG_CTRUNC : 0;
    return n;
}

static int unix_getname(socket_t *so, struct sockaddr *addr, socklen_t *len, int peer) {
    sock_t *s = us(so);
    struct sockaddr_un *a = (struct sockaddr_un *) addr;
    a->sun_family = AF_UNIX;
    *len = sizeof(sa_family_t);
    uint64_t flags = spin_lock_irqsave(&sock_lock);
    if(peer && s->state != S_CONN) {
        spin_unlock_irqrestore(&sock_lock, flags);
        return -ENOTCONN;
    }
    // Our own name ("@x" = abstract: sun_path[0] = 0)
    if(!peer && s->bound) {
        uint64_t n = strlen(s->name);
        if(n < sizeof(a->sun_path)) {
            memcpy(a->sun_path, s->name, n + 1);
            if(s->name[0] == '@')
                a->sun_path[0] = 0;
            *len = (socklen_t) (sizeof(sa_family_t) + n + 1);
        }
    }
    spin_unlock_irqrestore(&sock_lock, flags);
    return 0;
}

static int unix_socketpair(socket_t *a, socket_t *b) {
    conn_t *c = conn_new();
    if(c == NULL)
        return -ENOMEM;
    sock_t *s[2] = { us(a), us(b) };
    for(int i = 0; i < 2; i++) {
        s[i]->state = S_CONN;
        s[i]->conn = c;
        s[i]->side = i;
        c->side[i] = s[i];
    }
    return 0;
}

static const proto_ops_t unix_ops = {
    .family = AF_UNIX,
    .bind = unix_bind,
    .connect = unix_connect,
    .listen = unix_listen,
    .accept = unix_accept,
    .getname = unix_getname,
    .shutdown = unix_shutdown,
    .sendmsg = unix_sendmsg,
    .recvmsg = unix_recvmsg,
    .poll = unix_poll,
    .source = unix_source,
    .socketpair = unix_socketpair,
    .release = unix_release,
};

static int unix_create(socket_t *so, int protocol) {
    if(so->type != SOCK_STREAM)
        return -ESOCKTNOSUPPORT;
    if(protocol != 0)
        return -EPROTONOSUPPORT;
    sock_t *s = sock_alloc();
    if(s == NULL)
        return -ENOMEM;
    so->sk = s;
    so->ops = &unix_ops;
    return 0;
}

static const net_proto_family_t unix_family = {
    .family = AF_UNIX,
    .create = unix_create,
};

void unix_init() {
    sock_register(&unix_family);
}
