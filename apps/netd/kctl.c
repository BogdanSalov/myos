/*
 * The kernel's network control channels (mx_net_connect, messages in
 * kernel/include/shared/net/netctl.h): every interface, address, route and
 * Wi-Fi operation of netd is a request on the control channel; the events
 * channel says when the kernel's state changed, so nothing is polled.
 */
#include <string.h>
#include <errno.h>
#include "netd.h"

static mx_handle_t control = MX_HANDLE_INVALID;
static mx_handle_t events = MX_HANDLE_INVALID;
static uint32_t next_txid;

int kctl_open(void) {
    mx_status_t st = mx_net_connect(MX_NET_CONTROL, 0, &control);
    if(st == MX_OK)
        st = mx_net_connect(MX_NET_EVENTS, 0, &events);
    return st;
}

mx_handle_t kctl_events(void) {
    return events;
}

int kctl_call(uint16_t op, uint32_t ifindex, const void *body, uint32_t body_len,
              void *out, uint32_t out_size, uint32_t *count, uint32_t *total) {
    static uint8_t buffer[NETCTL_MSG_MAX];
    if(count)
        *count = 0;
    if(total)
        *total = 0;
    if(body_len > NETCTL_MSG_MAX - sizeof(netctl_header_t))
        return -EINVAL;
    netctl_header_t *h = (netctl_header_t *) buffer;
    memset(h, 0, sizeof(*h));
    h->version = NETCTL_VERSION;
    h->op = op;
    h->txid = ++next_txid;
    h->ifindex = ifindex;
    if(body_len)
        memcpy(buffer + sizeof(*h), body, body_len);
    uint32_t txid = h->txid;
    mx_status_t st = mx_channel_write(control, buffer, (uint32_t) sizeof(*h) + body_len,
                                      NULL, 0);
    /* A Wi-Fi passphrase may have been in it */
    netd_wipe(buffer, sizeof(*h) + body_len);
    if(st != MX_OK)
        return st;
    /* The reply is queued already: the kernel answers inside the write */
    uint32_t bytes = 0, handles = 0;
    st = mx_channel_read(control, buffer, sizeof(buffer), NULL, 0, &bytes, &handles);
    if(st != MX_OK)
        return st;
    if(bytes < sizeof(*h) || h->txid != txid || h->op != op)
        return -EIO;
    if(h->status < 0)
        return h->status;
    uint32_t length = bytes - (uint32_t) sizeof(*h);
    if(length > out_size)
        length = out_size;
    if(length && out)
        memcpy(out, buffer + sizeof(*h), length);
    if(count)
        *count = h->count;
    if(total)
        *total = h->total;
    return 0;
}

uint32_t kctl_take_events(void) {
    uint32_t mask = 0;
    for(;;) {
        netctl_event_t ev;
        uint32_t bytes = 0, handles = 0;
        mx_status_t st = mx_channel_read(events, &ev, sizeof(ev), NULL, 0, &bytes, &handles);
        if(st != MX_OK)
            break;
        if(bytes == sizeof(ev) && ev.version == NETCTL_VERSION)
            mask |= ev.events;
    }
    return mask;
}
