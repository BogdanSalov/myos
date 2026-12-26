/*
 * libdriver: the client's side (driver_client.h)
 */

#include <driver_client.h>
#include <sys/mman.h>

mx_status_t devmgr_call(mx_handle_t devmgr, devmgr_msg_t *msg, mx_handle_t *out) {
    mx_handle_t h = MX_HANDLE_INVALID;
    uint32_t bytes = 0, handles = 0;
    mx_channel_call_args_t a = {
        .wr_bytes = msg, .wr_num_bytes = sizeof(*msg),
        .rd_bytes = msg, .rd_num_bytes = sizeof(*msg), .rd_handles = &h, .rd_num_handles = 1,
    };
    mx_status_t st = mx_channel_call(devmgr, &a, MX_TIME_INFINITE, &bytes, &handles);
    if(st != MX_OK)
        return st;
    st = bytes == sizeof(*msg) ? msg->status : MX_ERR_IO;
    if(handles && (st != MX_OK || out == NULL))
        mx_handle_close(h);
    else if(out)
        *out = handles ? h : MX_HANDLE_INVALID;
    return st == MX_OK && out && !handles ? MX_ERR_IO : st;
}

mx_status_t devmgr_open(const char *name, mx_duration_t timeout, mx_handle_t *out) {
    mx_handle_t root, devmgr;
    mx_status_t st = mx_svc_root(&root);
    if(st == MX_OK)
        st = mx_svc_connect(root, DEVMGR_SERVICE, &devmgr);
    if(st != MX_OK)
        return st;
    mx_time_t end = mx_clock_get_monotonic() + timeout;
    for(;;) {
        devmgr_msg_t m = { .op = DEVMGR_OP_OPEN };
        strncpy(m.record.name, name, sizeof(m.record.name) - 1);
        st = devmgr_call(devmgr, &m, out);
        if(st != MX_ERR_SHOULD_WAIT || (timeout != MX_TIME_INFINITE && mx_clock_get_monotonic() >= end))
            break;
        mx_nanosleep(MX_MSEC(20));
    }
    mx_handle_close(devmgr);
    return st;
}

// One message to the driver and its answer. handles are moved, also on error
static mx_status_t call(drv_conn_t *c, drv_msg_t *m, mx_handle_t *handles, uint32_t count, mx_handle_t *out) {
    mx_handle_t h = MX_HANDLE_INVALID;
    uint32_t bytes = 0, got = 0;
    mx_channel_call_args_t a = {
        .wr_bytes = m, .wr_num_bytes = sizeof(*m), .wr_handles = handles, .wr_num_handles = count,
        .rd_bytes = m, .rd_num_bytes = sizeof(*m), .rd_handles = &h, .rd_num_handles = 1,
    };
    // Written: no longer valid here, closing them again only fails
    mx_status_t st = mx_channel_call(c->channel, &a, MX_TIME_INFINITE, &bytes, &got);
    for(uint32_t i = 0; i < count && st != MX_OK; i++)
        mx_handle_close(handles[i]);
    if(st == MX_OK)
        st = bytes == sizeof(*m) ? m->status : MX_ERR_IO;
    if(got && (st != MX_OK || out == NULL))
        mx_handle_close(h);
    else if(out)
        *out = h;
    return st == MX_OK && out && !got ? MX_ERR_IO : st;
}

mx_status_t drv_connect(drv_conn_t *c, mx_handle_t channel, uint32_t depth, uint32_t request_size,
                        uint32_t reply_size) {
    memset(c, 0, sizeof(*c));
    c->channel = channel;
    c->bell = MX_HANDLE_INVALID;
    mx_handle_t give[2] = { MX_HANDLE_INVALID, MX_HANDLE_INVALID };
    mx_status_t st = MX_ERR_INVALID_ARGS;
    if(drv_rings_valid(depth, request_size, reply_size)) {
        c->rings_size = drv_rings_size(depth, request_size, reply_size);
        st = mx_vmo_create(c->rings_size, 0, &give[0]);
    }
    if(st == MX_OK)
        st = mx_vmo_map(give[0], NULL, 0, c->rings_size, MX_VM_PERM_READ | MX_VM_PERM_WRITE, &c->rings);
    if(st == MX_OK)
        st = mx_event_create(0, &c->bell);
    if(st == MX_OK)
        st = mx_handle_duplicate(c->bell, MX_RIGHT_SAME_RIGHTS, &give[1]);
    if(st == MX_OK) {
        drv_rings_init(c->rings, depth, request_size, reply_size, &c->request, &c->reply);
        drv_msg_t m = { DRV_OP_SETUP, 0, { depth, request_size, reply_size } };
        st = call(c, &m, give, 2, NULL);
    } else {
        mx_handle_close(give[0]);
    }
    if(st != MX_OK)
        drv_disconnect(c);
    return st;
}

void drv_disconnect(drv_conn_t *c) {
    mx_handle_close(c->channel);
    mx_handle_close(c->bell);
    if(c->rings)
        munmap(c->rings, c->rings_size);
    memset(c, 0, sizeof(*c));
    c->channel = c->bell = MX_HANDLE_INVALID;
}

mx_status_t drv_attach(drv_conn_t *c, uint32_t id, mx_handle_t vmo, uint32_t access) {
    mx_rights_t rights = MX_RIGHT_TRANSFER | MX_RIGHT_MAP | ((access & DRV_BUFFER_READ) ? MX_RIGHT_READ : 0) |
                         ((access & DRV_BUFFER_WRITE) ? MX_RIGHT_WRITE | MX_RIGHT_READ : 0);
    mx_handle_t give;
    mx_status_t st = mx_handle_duplicate(vmo, rights, &give);
    if(st != MX_OK)
        return st;
    drv_msg_t m = { DRV_OP_ATTACH, 0, { id, access } };
    return call(c, &m, &give, 1, NULL);
}

mx_status_t drv_alloc(drv_conn_t *c, uint32_t id, uint64_t size, mx_handle_t *vmo) {
    drv_msg_t m = { DRV_OP_ALLOC, 0, { id, size } };
    return call(c, &m, NULL, 0, vmo);
}

mx_status_t drv_detach(drv_conn_t *c, uint32_t id) {
    drv_msg_t m = { DRV_OP_DETACH, 0, { id } };
    return call(c, &m, NULL, 0, NULL);
}

mx_status_t drv_submit(drv_conn_t *c, const void *request) {
    if(c->in_flight >= c->request.depth)
        return MX_ERR_SHOULD_WAIT;
    uint32_t room = drv_ring_room(&c->request);
    if(room == 0 || room > c->request.depth)
        return MX_ERR_IO;       // the driver answered requests it didn't take
    drv_ring_put(&c->request, request);
    c->in_flight++;
    return MX_OK;
}

void drv_flush(drv_conn_t *c) {
    if(drv_ring_publish(&c->request) || c->ring_bell)
        mx_object_signal(c->bell, 0, DRV_BELL_REQUEST);
    c->ring_bell = 0;
}

mx_status_t drv_wait(drv_conn_t *c, void *reply, mx_duration_t timeout) {
    if(c->in_flight == 0)
        return MX_ERR_INVALID_ARGS;
    c->ring_bell |= drv_ring_publish(&c->request);
    if(c->spin > 0) {
        if(c->ring_bell)
            drv_flush(c);
        mx_time_t until = mx_clock_get_monotonic() + c->spin;
        while(drv_ring_count(&c->reply) == 0 && mx_clock_get_monotonic() < until)
            drv_cpu_relax();
    }
    // The clock is a system call: read only when the first sleep ended for nothing
    // (a bell for what was taken already), so timeout may count from there
    mx_time_t end = 0;
    for(int n = 0; drv_ring_count(&c->reply) == 0 && drv_ring_arm(&c->reply); n++) {
        mx_duration_t left = timeout;
        if(timeout > 0 && n > 0) {
            mx_time_t now = mx_clock_get_monotonic();
            if(end == 0)
                end = now + timeout;
            left = end > now ? end - now : 0;
        }
        mx_wait_item_t w[2] = {
            { c->bell, DRV_BELL_REPLY, 0, MX_WAIT_CLEAR },
            { c->channel, MX_SIGNAL_PEER_CLOSED, 0, 0 },
        };
        mx_status_t st = mx_object_signal_wait(c->ring_bell ? c->bell : MX_HANDLE_INVALID, 0,
                                               c->ring_bell ? DRV_BELL_REQUEST : 0, w, 2, left);
        c->ring_bell = 0;
        if(st == MX_ERR_INTERRUPTED)
            continue;
        if(st != MX_OK)
            return st;
        // Its last replies are still good
        if((w[1].pending & MX_SIGNAL_PEER_CLOSED) && drv_ring_count(&c->reply) == 0)
            return MX_ERR_PEER_CLOSED;
    }
    drv_ring_disarm(&c->reply);
    if(drv_ring_count(&c->reply) > c->in_flight)
        return MX_ERR_IO;
    drv_ring_peek(&c->reply, reply);
    drv_ring_advance(&c->reply);
    c->in_flight--;
    return MX_OK;
}

mx_status_t drv_call(drv_conn_t *c, const void *request, void *reply, mx_duration_t timeout) {
    if(c->in_flight)
        return MX_ERR_BUSY;
    mx_status_t st = drv_submit(c, request);
    return st == MX_OK ? drv_wait(c, reply, timeout) : st;
}
