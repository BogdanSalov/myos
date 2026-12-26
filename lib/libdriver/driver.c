/*
 * libdriver: the driver's side (driver.h). One thread, no globals (all state is
 * in drv_t), memory only by whole pages and only when a client comes.
 */

#include <driver.h>
#include <sys/mman.h>

#define MAX_IRQS        16
#define MAX_CLIENTS     16
#define MAX_ITEMS       (1 + MAX_IRQS + 2 * MAX_CLIENTS)
#define MAX_ALLOC       (4ULL << 20)        // DRV_OP_ALLOC
#define SPIN_CHECK      64                  // looks at the rings between two of the clock
#define BELL_RIGHTS     (MX_RIGHT_WAIT | MX_RIGHT_SIGNAL)
#define PAGE            4096ULL
#define PAGE_UP(x)      (((x) + PAGE - 1) & ~(PAGE - 1))

typedef struct {
    uint64_t size;                  // 0: free
    uint32_t access;                // DRV_BUFFER_*
    mx_handle_t pin;
    uint8_t *map;
    mx_dma_seg_t *segs;             // few, or pages of their own
    uint32_t num_segs;
    mx_dma_seg_t few[2];
} buffer_t;

struct drv_client {
    drv_t *d;
    mx_handle_t channel, bell;
    drv_ring_t request, reply;
    void *rings;                    // NULL: not set up yet
    uint64_t rings_size;
    uint32_t in_flight;             // taken and not answered: the device may use the buffers
    int gone;                       // freed once nothing is in flight
    int refused;                    // the driver had no room: offer again after an interrupt
    buffer_t buffers[DRV_MAX_BUFFERS];
};

struct drv {
    const drv_ops_t *ops;
    void *state;
    mx_handle_t control, device;
    mx_device_info_t info;
    mx_handle_t irqs[MAX_IRQS];
    uint32_t num_irqs;
    drv_client_t *clients[MAX_CLIENTS];
    uint32_t in_flight;             // of all clients
    mx_time_t deadline;             // of the timer, 0: none
    mx_duration_t spin;
    // What the loop waits for: control, interrupts, then channel and bell of each client
    mx_wait_item_t items[MAX_ITEMS];
    uint32_t num_items;
    int changed;                    // items must be filled again
};

void *drv_state(drv_t *d) {
    return d->state;
}

mx_handle_t drv_device(drv_t *d) {
    return d->device;
}

const mx_device_info_t *drv_info(drv_t *d) {
    return &d->info;
}

static void *get_pages(uint64_t size) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

/* ---- The device ---- */

volatile void *drv_map_registers(drv_t *d, uint32_t resource, uint32_t options) {
    if(resource >= MX_DEVICE_RESOURCES)
        return NULL;
    const mx_resource_t *r = &d->info.resource[resource];
    uint64_t skip = r->addr & (PAGE - 1);
    mx_handle_t vmo;
    void *p = NULL;
    if(mx_device_get_mmio(d->device, resource, options, &vmo) != MX_OK)
        return NULL;
    mx_status_t st = mx_vmo_map(vmo, NULL, 0, PAGE_UP(skip + r->size), MX_VM_PERM_READ | MX_VM_PERM_WRITE, &p);
    mx_handle_close(vmo);           // the mapping keeps it
    return st == MX_OK ? (uint8_t *) p + skip : NULL;
}

mx_status_t drv_enable_interrupts(drv_t *d, uint32_t count) {
    if(count > MAX_IRQS)
        return MX_ERR_INVALID_ARGS;
    while(d->num_irqs < count) {
        mx_status_t st = mx_device_get_interrupt(d->device, d->num_irqs, 0, &d->irqs[d->num_irqs]);
        if(st != MX_OK)
            return st;
        d->num_irqs++;
        d->changed = 1;
    }
    return MX_OK;
}

mx_status_t drv_dma_alloc(drv_t *d, uint64_t size, drv_dma_t *out) {
    mx_handle_t vmo, pin;
    mx_dma_seg_t seg;
    size = PAGE_UP(size);
    mx_status_t st = mx_vmo_create_contiguous(d->device, size, d->ops->dma_max_addr, &vmo);
    if(st != MX_OK)
        return st;
    st = mx_dma_pin(d->device, vmo, MX_DMA_READ | MX_DMA_WRITE, 0, size, d->ops->dma_max_addr, &seg, 1, NULL, &pin);
    if(st == MX_OK) {
        st = mx_vmo_map(vmo, NULL, 0, size, MX_VM_PERM_READ | MX_VM_PERM_WRITE, &out->ptr);
        if(st == MX_OK)
            out->addr = seg.addr;   // pin stays open: pinned until the process ends
        else
            mx_dma_unpin(pin);
    }
    mx_handle_close(vmo);
    return st;
}

void drv_set_timer(drv_t *d, mx_duration_t after) {
    d->deadline = after > 0 ? mx_clock_get_monotonic() + after : 0;
}

void drv_set_spin(drv_t *d, mx_duration_t spin) {
    d->spin = spin;
}

/* ---- Buffers of clients ---- */

static void free_buffer(buffer_t *b) {
    if(b->pin != MX_HANDLE_INVALID)
        mx_dma_unpin(b->pin);
    if(b->map)
        munmap(b->map, b->size);
    if(b->segs && b->segs != b->few)
        munmap(b->segs, PAGE_UP(b->num_segs * sizeof(b->segs[0])));
    memset(b, 0, sizeof(*b));
    b->pin = MX_HANDLE_INVALID;
}

// The memory of vmo as b, for the device and the driver. The handle stays the caller's
static mx_status_t fill_buffer(drv_t *d, buffer_t *b, mx_handle_t vmo, uint32_t access) {
    uint64_t size;
    mx_status_t st = mx_vmo_get_size(vmo, &size);
    if(st != MX_OK)
        return st;
    if(size == 0 || access == 0 || (access & ~(DRV_BUFFER_READ | DRV_BUFFER_WRITE)))
        return MX_ERR_INVALID_ARGS;
    b->size = PAGE_UP(size);
    b->access = access;
    if(d->ops->dma_max_addr) {
        uint32_t options = ((access & DRV_BUFFER_READ) ? MX_DMA_READ : 0) |
                           ((access & DRV_BUFFER_WRITE) ? MX_DMA_WRITE : 0);
        uint32_t max = sizeof(b->few) / sizeof(b->few[0]);
        b->segs = b->few;
        st = mx_dma_pin(d->device, vmo, options, 0, b->size, d->ops->dma_max_addr, b->segs, max, &b->num_segs, &b->pin);
        if(st == MX_ERR_BUFFER_TOO_SMALL) {
            max = b->num_segs;
            if((b->segs = get_pages(PAGE_UP(max * sizeof(b->segs[0])))) == NULL)
                return MX_ERR_NO_MEMORY;
            st = mx_dma_pin(d->device, vmo, options, 0, b->size, d->ops->dma_max_addr, b->segs, max, &b->num_segs,
                            &b->pin);
            b->num_segs = max;      // also on error: how much free_buffer unmaps
        }
    }
    if(st == MX_OK && d->ops->map_buffers) {
        void *p;
        st = mx_vmo_map(vmo, NULL, 0, b->size, MX_VM_PERM_READ | ((access & DRV_BUFFER_WRITE) ? MX_VM_PERM_WRITE : 0), &p);
        if(st == MX_OK)
            b->map = p;
    }
    return st;
}

static buffer_t *find_buffer(drv_client_t *c, uint64_t id, uint64_t offset, uint64_t len, uint32_t access) {
    if(id >= DRV_MAX_BUFFERS)
        return NULL;
    buffer_t *b = &c->buffers[id];
    if(len == 0 || offset >= b->size || len > b->size - offset || (b->access & access) != access)
        return NULL;
    return b;
}

uint64_t drv_buffer_addr(drv_client_t *c, uint64_t id, uint64_t offset, uint64_t len, uint32_t access,
                         uint64_t *addr) {
    buffer_t *b = find_buffer(c, id, offset, len, access);
    for(uint32_t i = 0; b && i < b->num_segs; i++) {
        if(offset < b->segs[i].len) {
            *addr = b->segs[i].addr + offset;
            uint64_t here = b->segs[i].len - offset;
            return here < len ? here : len;
        }
        offset -= b->segs[i].len;
    }
    return 0;
}

void *drv_buffer_ptr(drv_client_t *c, uint64_t id, uint64_t offset, uint64_t len, uint32_t access) {
    buffer_t *b = find_buffer(c, id, offset, len, access);
    return b && b->map ? b->map + offset : NULL;
}

/* ---- Clients ---- */

void drv_reply(drv_client_t *c, const void *reply) {
    c->in_flight--;
    c->d->in_flight--;
    // There is room: take_requests made sure before the request was taken
    if(!c->gone)
        drv_ring_put(&c->reply, reply);
}

static void add_client(drv_t *d, mx_handle_t channel) {
    for(int i = 0; i < MAX_CLIENTS; i++) {
        if(d->clients[i])
            continue;
        drv_client_t *c = get_pages(sizeof(*c));
        if(c == NULL)
            break;
        c->d = d;
        c->channel = channel;
        c->bell = MX_HANDLE_INVALID;
        for(uint32_t b = 0; b < DRV_MAX_BUFFERS; b++)
            c->buffers[b].pin = MX_HANDLE_INVALID;
        d->clients[i] = c;
        d->changed = 1;
        return;
    }
    mx_handle_close(channel);
}

// No more of it; its memory goes when the device is done with it
static void drop_client(drv_client_t *c) {
    if(c->gone)
        return;
    c->gone = 1;
    c->d->changed = 1;
    mx_handle_close(c->channel);
    mx_handle_close(c->bell);
    if(c->rings)
        munmap(c->rings, c->rings_size);
    c->rings = NULL;
}

static void free_client(drv_client_t *c) {
    for(uint32_t b = 0; b < DRV_MAX_BUFFERS; b++)
        free_buffer(&c->buffers[b]);
    munmap(c, sizeof(*c));
}

static mx_status_t setup(drv_t *d, drv_client_t *c, const drv_msg_t *m, mx_handle_t *h) {
    if(c->rings || m->arg[1] != d->ops->request_size || m->arg[2] != d->ops->reply_size ||
       !drv_rings_valid(m->arg[0], m->arg[1], m->arg[2]))
        return MX_ERR_INVALID_ARGS;
    uint64_t have, size = drv_rings_size(m->arg[0], m->arg[1], m->arg[2]);
    mx_object_info_t bell;
    mx_status_t st = mx_vmo_get_size(h[0], &have);
    if(st == MX_OK)
        st = mx_object_get_info(h[1], &bell);
    if(st != MX_OK)
        return st;
    // Checked now: a wait on a bad handle would end every wait of the loop
    if(have < size || bell.type != MX_OBJ_TYPE_EVENT || (bell.rights & BELL_RIGHTS) != BELL_RIGHTS)
        return MX_ERR_INVALID_ARGS;
    st = mx_vmo_map(h[0], NULL, 0, size, MX_VM_PERM_READ | MX_VM_PERM_WRITE, &c->rings);
    if(st != MX_OK) {
        c->rings = NULL;
        return st;
    }
    c->rings_size = size;
    c->bell = h[1];
    h[1] = MX_HANDLE_INVALID;
    drv_rings_init(c->rings, m->arg[0], m->arg[1], m->arg[2], &c->request, &c->reply);
    d->changed = 1;
    return MX_OK;
}

static mx_status_t attach(drv_t *d, drv_client_t *c, const drv_msg_t *m, mx_handle_t *h, mx_handle_t *give) {
    if(m->arg[0] >= DRV_MAX_BUFFERS || c->buffers[m->arg[0]].size)
        return MX_ERR_INVALID_ARGS;
    buffer_t *b = &c->buffers[m->arg[0]];
    mx_status_t st;
    if(m->op == DRV_OP_ATTACH) {
        st = fill_buffer(d, b, h[0], (uint32_t) m->arg[1]);
    } else {
        if(m->arg[1] == 0 || m->arg[1] > MAX_ALLOC)
            return MX_ERR_INVALID_ARGS;
        st = d->ops->dma_max_addr ? mx_vmo_create_contiguous(d->device, PAGE_UP(m->arg[1]), d->ops->dma_max_addr, give)
                                  : mx_vmo_create(PAGE_UP(m->arg[1]), 0, give);
        if(st == MX_OK)
            st = fill_buffer(d, b, *give, DRV_BUFFER_READ | DRV_BUFFER_WRITE);
    }
    if(st != MX_OK)
        free_buffer(b);
    return st;
}

static void serve_message(drv_t *d, drv_client_t *c) {
    drv_msg_t m;
    mx_handle_t h[2] = { MX_HANDLE_INVALID, MX_HANDLE_INVALID }, give = MX_HANDLE_INVALID;
    uint32_t bytes = 0, got = 0;
    if(mx_channel_read(c->channel, &m, sizeof(m), h, 2, &bytes, &got) != MX_OK) {
        drop_client(c);
        return;
    }
    mx_status_t st = MX_ERR_INVALID_ARGS;
    if(bytes == sizeof(m)) {
        if(m.op == DRV_OP_SETUP && got == 2) {
            st = setup(d, c, &m, h);
        } else if((m.op == DRV_OP_ATTACH && got == 1) || (m.op == DRV_OP_ALLOC && got == 0)) {
            st = attach(d, c, &m, h, &give);
        } else if(m.op == DRV_OP_DETACH && got == 0 && m.arg[0] < DRV_MAX_BUFFERS) {
            st = c->in_flight ? MX_ERR_BUSY : MX_OK;
            if(st == MX_OK)
                free_buffer(&c->buffers[m.arg[0]]);
        }
    }
    for(int i = 0; i < 2; i++)
        mx_handle_close(h[i]);
    if(st != MX_OK) {
        mx_handle_close(give);
        give = MX_HANDLE_INVALID;
    }
    m.status = st;
    if(mx_channel_write(c->channel, &m, sizeof(m), &give, give != MX_HANDLE_INVALID) != MX_OK) {
        mx_handle_close(give);
        drop_client(c);
    }
}

// Gives the driver what c asks for, at most a ring full, so the others get their turn
static void take_requests(drv_t *d, drv_client_t *c) {
    uint8_t entry[DRV_MAX_ENTRY] __attribute__((aligned(8)));
    drv_ring_disarm(&c->request);
    c->refused = 0;
    for(uint32_t n = 0; n < c->request.depth; n++) {
        uint32_t count = drv_ring_count(&c->request);
        if(count == 0)
            return;
        // A client waits for a reply before it has more than depth requests out
        if(count > c->request.depth || drv_ring_room(&c->reply) - 1 - c->in_flight >= c->reply.depth) {
            drop_client(c);
            return;
        }
        drv_ring_peek(&c->request, entry);
        c->in_flight++;             // before the call: it may answer at once
        d->in_flight++;
        if(!d->ops->request(d, c, entry)) {
            c->in_flight--;
            d->in_flight--;
            c->refused = 1;
            return;
        }
        drv_ring_advance(&c->request);
    }
}

/* ---- The loop ---- */

static void fill_items(drv_t *d) {
    uint32_t n = 0;
    d->items[n++] = (mx_wait_item_t) { d->control, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0, 0 };
    for(uint32_t i = 0; i < d->num_irqs; i++)
        d->items[n++] = (mx_wait_item_t) { d->irqs[i], MX_SIGNAL_SIGNALED, 0, MX_WAIT_CLEAR };
    for(int i = 0; i < MAX_CLIENTS; i++) {
        drv_client_t *c = d->clients[i];
        if(c == NULL || c->gone)
            continue;
        d->items[n++] = (mx_wait_item_t) { c->channel, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0, 0 };
        if(c->rings)
            d->items[n++] = (mx_wait_item_t) { c->bell, DRV_BELL_REQUEST, 0, MX_WAIT_CLEAR };
    }
    d->num_items = n;
    d->changed = 0;
}

// What the wait found besides requests. 0: devmgr wants the driver to end
static int serve_items(drv_t *d) {
    const mx_wait_item_t *it = d->items;
    if(it->pending & MX_SIGNAL_READABLE) {
        drv_msg_t m;
        mx_handle_t h = MX_HANDLE_INVALID;
        if(mx_channel_read(d->control, &m, sizeof(m), &h, 1, NULL, NULL) == MX_OK && h != MX_HANDLE_INVALID)
            add_client(d, h);
    } else if(it->pending & MX_SIGNAL_PEER_CLOSED) {
        return 0;
    }
    it++;
    for(uint32_t i = 0; i < d->num_irqs; i++, it++)
        if(it->pending & MX_SIGNAL_SIGNALED)
            d->ops->interrupt(d, i);
    const mx_wait_item_t *end = d->items + d->num_items;
    for(int i = 0; i < MAX_CLIENTS && it < end; i++) {
        drv_client_t *c = d->clients[i];
        if(c == NULL || c->channel != it->handle)
            continue;               // came after the items were filled
        if(it->pending & MX_SIGNAL_READABLE)
            serve_message(d, c);
        else if(it->pending & MX_SIGNAL_PEER_CLOSED)
            drop_client(c);
        it++;
        if(it < end && (it->waitfor & DRV_BELL_REQUEST))
            it++;                   // its ring is looked at anyway
    }
    return 1;
}

// Waits a little for requests without sleeping. 1: there is something to do
static int spin(drv_t *d) {
    mx_time_t until = mx_clock_get_monotonic() + d->spin;
    do {
        for(int n = 0; n < SPIN_CHECK; n++) {
            if(d->ops->poll && d->ops->poll(d))
                return 1;
            for(int i = 0; i < MAX_CLIENTS; i++) {
                drv_client_t *c = d->clients[i];
                if(c && !c->gone && c->rings && !c->refused && drv_ring_count(&c->request))
                    return 1;
            }
            drv_cpu_relax();
        }
    } while(mx_clock_get_monotonic() < until);
    return 0;
}

static int step(drv_t *d) {
    mx_handle_t bell = MX_HANDLE_INVALID;       // rung by the wait itself
    int more = 0;
    for(int i = 0; i < MAX_CLIENTS; i++) {
        drv_client_t *c = d->clients[i];
        if(c && !c->gone && c->rings)
            take_requests(d, c);
        if(c && c->gone && c->in_flight == 0) {
            free_client(c);
            d->clients[i] = NULL;
        }
    }
    for(int i = 0; i < MAX_CLIENTS; i++) {
        drv_client_t *c = d->clients[i];
        if(c == NULL || c->gone || c->rings == NULL || !drv_ring_publish(&c->reply))
            continue;
        if(bell != MX_HANDLE_INVALID)
            mx_object_signal(bell, 0, DRV_BELL_REPLY);
        bell = c->bell;
    }
    // Not while the device works and only an interrupt will say that it is done
    if(d->spin && (d->ops->poll || d->in_flight == 0)) {
        if(bell != MX_HANDLE_INVALID)
            mx_object_signal(bell, 0, DRV_BELL_REPLY);
        bell = MX_HANDLE_INVALID;
        more = spin(d);
    }
    for(int i = 0; i < MAX_CLIENTS && !more; i++) {
        drv_client_t *c = d->clients[i];
        if(c && !c->gone && c->rings && !c->refused)
            more = !drv_ring_arm(&c->request);
    }
    mx_duration_t timeout = MX_TIME_INFINITE;
    if(more)
        timeout = 0;
    else if(d->deadline) {
        timeout = d->deadline - mx_clock_get_monotonic();
        if(timeout < 0)
            timeout = 0;
    }
    if(d->changed)
        fill_items(d);
    mx_status_t st = mx_object_signal_wait(bell, 0, bell != MX_HANDLE_INVALID ? DRV_BELL_REPLY : 0, d->items,
                                           d->num_items, timeout);
    if(st == MX_OK && !serve_items(d))
        return 0;
    if(st != MX_OK && st != MX_ERR_TIMED_OUT && st != MX_ERR_INTERRUPTED) {
        drv_log(d, "wait failed: %d", st);
        return -1;
    }
    if(d->deadline && mx_clock_get_monotonic() >= d->deadline) {
        d->deadline = 0;
        if(d->ops->timer)
            d->ops->timer(d);
    }
    return 1;
}

int drv_main(const drv_ops_t *ops, void *state) {
    drv_t drv, *d = &drv;
    memset(d, 0, sizeof(*d));
    d->ops = ops;
    d->state = state;
    d->changed = 1;
    d->control = mx_startup_handle(0);
    d->device = mx_startup_handle(1);
    mx_status_t st = mx_device_get_info(d->device, &d->info);
    if(st != MX_OK) {
        drv_log(d, "no device: drivers are started by devmgr");
        return 1;
    }
    if((st = ops->start(d)) != MX_OK) {
        drv_log(d, "%s does not start: %s", d->info.name, mx_status_str(st));
        return 1;
    }
    drv_msg_t ready = { .op = DRV_CTL_READY };
    mx_channel_write(d->control, &ready, sizeof(ready), NULL, 0);
    int r;
    while((r = step(d)) > 0)
        ;
    if(ops->stop)
        ops->stop(d);
    return r < 0;
}
