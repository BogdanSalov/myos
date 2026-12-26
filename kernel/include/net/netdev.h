#ifndef NET_NETDEV_H
#define NET_NETDEV_H

#include <types.h>
#include <net/netbuf.h>
#include <fs/textbuf.h>
#include <shared/net/if.h>

/*
 * Network devices (kernel/net/core/dev.c), like Linux's net_device: a driver
 * (kernel/drivers/net/e1000.c, kernel/net/core/loopback.c) fills one in and registers it;
 * the layers above only see this structure.
 *
 * Receive: no protocol work in interrupt handlers. A driver's interrupt
 * acknowledges the card and calls netdev_schedule(dev); the "net" kernel thread
 * then calls ops->poll, which hands each frame to netdev_rx (link layer, then
 * the handler of its protocol: ARP, IPv4). A device without interrupts
 * (irq_driven 0: no MSI, INTx is not routed in APIC mode) is polled every few ms.
 *
 * Send: dev_queue_xmit from any thread (the driver locks its own ring).
 *
 * Devices are registered at boot and never freed: a netdev_t pointer stays
 * valid. Up to NETDEV_MAX.
 */
#define NETDEV_MAX      8
#define ETH_ALEN        6
#define ETH_HLEN        14
#define ETH_P_IP        0x0800
#define ETH_P_ARP       0x0806

typedef struct netdev netdev_t;
struct wireless_ops;

typedef struct netdev_stats {
    uint64_t rx_packets, rx_bytes, rx_errors, rx_dropped;
    uint64_t tx_packets, tx_bytes, tx_errors, tx_dropped;
} netdev_stats_t;

typedef struct netdev_ops {
    // One frame (link header included, no FCS). Takes nb: 0, or < 0 dropped
    int (*xmit)(netdev_t *dev, netbuf_t *nb);
    // Net thread: up to budget received frames go to netdev_rx; returns how many
    int (*poll)(netdev_t *dev, int budget);
    // /proc/net/nic: a line about the hardware (may be NULL)
    void (*text)(netdev_t *dev, textbuf_t *t);
} netdev_ops_t;

// The link layer (kernel/net/ethernet/eth.c for both eth* and lo)
typedef struct header_ops {
    // Pushes the link header: to daddr (NULL: the device's own address)
    int (*create)(netbuf_t *nb, netdev_t *dev, uint16_t type, const uint8_t *daddr);
    // Received frame: sets protocol, pkt_type, mac_header and pulls the header. 0, < 0 bad
    int (*parse)(netbuf_t *nb, netdev_t *dev);
} header_ops_t;

struct netdev {
    char name[IFNAMSIZ];
    int ifindex;                    // 1, 2, ... in registration order
    uint16_t type;                  // ARPHRD_ETHER, ARPHRD_LOOPBACK
    uint32_t flags;                 // IFF_UP (by ifconfig), IFF_BROADCAST, IFF_LOOPBACK, IFF_NOARP
    int carrier;                    // link (the driver: netdev_carrier)
    int dormant;                    // the driver's link does not count yet (wifisim: not joined)
    uint32_t mtu;
    uint8_t addr_len;
    uint8_t dev_addr[ETH_ALEN];
    uint8_t broadcast[ETH_ALEN];
    uint16_t hard_header_len;
    const netdev_ops_t *ops;
    const header_ops_t *header_ops;
    const char *driver;
    int irq_driven;                 // the driver calls netdev_schedule
    volatile uint32_t scheduled;
    void *priv;                     // the driver's
    void *ip_ptr;                   // IPv4 (kernel/net/ipv4/devinet.c), opaque here
    const struct wireless_ops *wireless;    // Wi-Fi control (net/wireless.h), NULL: none
    netdev_stats_t stats;           // atomic adds (netdev_stat_add)
};

// Events for the notifier chain (netdev_notifier_register)
enum { NETDEV_REGISTER, NETDEV_UP, NETDEV_DOWN, NETDEV_CHANGE };

static inline void netdev_stat_add(uint64_t *c, uint64_t n) {
    __atomic_add_fetch(c, n, __ATOMIC_RELAXED);
}

static inline int netdev_running(netdev_t *dev) {
    return (dev->flags & IFF_UP) && dev->carrier;
}

// Drivers
// The name may have "%d" ("eth%d" -> eth0, eth1...). 0, or -1 if the table is full
int netdev_register(netdev_t *dev, const char *name);
void netdev_schedule(netdev_t *dev);            // any context, interrupts too
void netdev_rx(netdev_t *dev, netbuf_t *nb);    // net thread (from ops->poll), takes nb
void netdev_carrier(netdev_t *dev, int on);

// Lookup and iteration
netdev_t *netdev_by_name(const char *name);
netdev_t *netdev_by_index(int ifindex);
netdev_t *netdev_get(int i);                    // i = 0 .. netdev_count() - 1
int netdev_count();
// Up / down (IFF_UP): runs the notifiers
int netdev_set_up(netdev_t *dev, int up);
// MTU: Ethernet 68..1500 (the receive buffers), others 68..65535. Runs the notifiers (CHANGE)
int netdev_set_mtu(netdev_t *dev, uint32_t mtu);

// Send a frame whose link header is there already. Takes nb: 0 or -errno
int dev_queue_xmit(netbuf_t *nb);

// Protocols above the link layer: handler(nb) for frames of an ethertype
// (takes nb). Registered at boot
void netdev_add_protocol(uint16_t type, void (*handler)(netbuf_t *nb));
// Called for device events (register, up, down)
void netdev_notifier_register(void (*fn)(netdev_t *dev, int event));
// Periodic work in the net thread (ARP timers): fn(now_ns) about every 250 ms or more often
void net_timer_register(void (*fn)(uint64_t now_ns));
// The timers run on the next pass of the net thread (any context)
void net_kick();
/*
 * State changes for the control channel (kernel/net/netctl.c): the layers
 * post what changed (NETCTL_EV_* bits of shared/net/netctl.h) for a device
 * (NULL: not one device); the one sink registered gets it. Any context
 */
void netdev_event_post(netdev_t *dev, uint32_t events);
void netdev_event_sink(void (*fn)(netdev_t *dev, uint32_t events));

// ioctl on a socket for an interface (SIOCGIFFLAGS...): -ENOIOCTLCMD if not one of these
#define ENOIOCTLCMD     515     // kernel only: "not mine, try the next handler"
int netdev_ioctl(uint64_t req, void *uarg);

// The "net" thread (main_proc, once the scheduler runs)
void net_start();
// /proc/net/dev, /proc/net/nic
void netdev_text_dev(textbuf_t *t);
void netdev_text_nic(textbuf_t *t);

#endif
