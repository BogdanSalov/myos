/*
 * The loopback device "lo" (127.0.0.1): what is sent to it is received again.
 * Sending only queues the frame and schedules the device, so the receive path
 * runs in the net thread like for a NIC (no recursion from send into receive).
 */
#include <net/netdev.h>
#include <net/ethernet.h>
#include <net/loopback.h>
#include <proc/spinlock.h>
#include <shared/string.h>

#define LO_MTU          16384           // IP packets up to this size (4 pages per buffer)
#define LO_QUEUE_MAX    256

static netdev_t lo_dev;
static netbuf_queue_t backlog = NETBUF_QUEUE_INIT;
static spinlock_t lo_lock = SPINLOCK_INIT("loopback");

static int lo_xmit(netdev_t *dev, netbuf_t *nb) {
    uint64_t f = spin_lock_irqsave(&lo_lock);
    if(backlog.count >= LO_QUEUE_MAX) {
        spin_unlock_irqrestore(&lo_lock, f);
        netbuf_free(nb);
        return -1;
    }
    nbq_push(&backlog, nb);
    spin_unlock_irqrestore(&lo_lock, f);
    netdev_schedule(dev);
    return 0;
}

static int lo_poll(netdev_t *dev, int budget) {
    int n = 0;
    while(n < budget) {
        uint64_t f = spin_lock_irqsave(&lo_lock);
        netbuf_t *nb = nbq_pop(&backlog);
        spin_unlock_irqrestore(&lo_lock, f);
        if(nb == NULL)
            break;
        netdev_rx(dev, nb);
        n++;
    }
    return n;
}

static const netdev_ops_t lo_ops = {
    .xmit = lo_xmit,
    .poll = lo_poll,
};

netdev_t *loopback_dev() {
    return &lo_dev;
}

void loopback_init() {
    ether_setup(&lo_dev);
    lo_dev.type = ARPHRD_LOOPBACK;
    lo_dev.flags = IFF_LOOPBACK | IFF_NOARP;
    lo_dev.mtu = LO_MTU;
    memset(lo_dev.dev_addr, 0, ETH_ALEN);
    lo_dev.carrier = 1;
    lo_dev.irq_driven = 1;
    lo_dev.ops = &lo_ops;
    lo_dev.driver = "loopback";
    netdev_register(&lo_dev, "lo");
}
