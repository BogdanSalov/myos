/*
 * Network devices: registration, the receive dispatch to the protocols, the
 * send path into the drivers, device ioctls and the "net" kernel thread.
 *
 * The thread runs every device's ops->poll (all of the receive path: link
 * layer, ARP, IP, ICMP, UDP delivery) in process context, so nothing of the
 * protocols runs in an interrupt handler, and the timers of the protocols.
 */
#include <drivers/random.h>
#include <net/netdev.h>
#include <net/wireless.h>
#include <net/uaccess.h>
#include <proc/spinlock.h>
#include <proc/waitq.h>
#include <proc/mutex.h>
#include <proc/proc.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <kmsg.h>
#include <proc/subject.h>

#define NET_BUDGET      32                      // frames per device per pass
#define POLL_FAST_NS    (1 * NSEC_PER_MSEC)     // polled device, traffic in the last BUSY_NS
#define POLL_SLOW_NS    (10 * NSEC_PER_MSEC)    // polled device, idle
#define TICK_NS         (250 * NSEC_PER_MSEC)   // protocol timers at least this often
#define BUSY_NS         (200 * NSEC_PER_MSEC)
#define MAX_PROTOS      8
#define MAX_NOTIFIERS   8
#define MAX_TIMERS      8

static netdev_t *devs[NETDEV_MAX];
static int ndevs;
static spinlock_t dev_lock = SPINLOCK_INIT("netdev");

static struct {
    uint16_t type;
    void (*handler)(netbuf_t *nb);
} protos[MAX_PROTOS];
static int nprotos;

static void (*notifiers[MAX_NOTIFIERS])(netdev_t *dev, int event);
static int nnotifiers;
static void (*timers[MAX_TIMERS])(uint64_t now);
static int ntimers;

static waitq_t net_wq = WAITQ_INIT;
static int net_running;
static volatile uint32_t kicked;
static void (*event_sink)(netdev_t *dev, uint32_t events);

/* ------------------------------------------------------------------------- */
/* Registration (boot only: the tables are written before the net thread     */
/* and any program run, then only read)                                      */
/* ------------------------------------------------------------------------- */

void netdev_add_protocol(uint16_t type, void (*handler)(netbuf_t *nb)) {
    if(nprotos < MAX_PROTOS) {
        protos[nprotos].type = type;
        protos[nprotos].handler = handler;
        nprotos++;
    }
}

void netdev_notifier_register(void (*fn)(netdev_t *dev, int event)) {
    if(nnotifiers < MAX_NOTIFIERS)
        notifiers[nnotifiers++] = fn;
}

void net_timer_register(void (*fn)(uint64_t now)) {
    if(ntimers < MAX_TIMERS)
        timers[ntimers++] = fn;
}

static void notify(netdev_t *dev, int event) {
    for(int i = 0; i < nnotifiers; i++)
        notifiers[i](dev, event);
}

void netdev_event_sink(void (*fn)(netdev_t *dev, uint32_t events)) {
    event_sink = fn;
}

void netdev_event_post(netdev_t *dev, uint32_t events) {
    if(event_sink)
        event_sink(dev, events);
}

void net_kick() {
    __atomic_store_n(&kicked, 1, __ATOMIC_RELEASE);
    waitq_wake(&net_wq);
}

int netdev_register(netdev_t *dev, const char *name) {
    uint64_t f = spin_lock_irqsave(&dev_lock);
    if(ndevs >= NETDEV_MAX) {
        spin_unlock_irqrestore(&dev_lock, f);
        return -1;
    }
    // "eth%d": the first free number
    int prefix = -1;
    for(int i = 0; name[i] && name[i + 1]; i++)
        if(name[i] == '%' && name[i + 1] == 'd')
            prefix = i;
    if(prefix >= 0) {
        for(int n = 0; ; n++) {
            char try[IFNAMSIZ];
            snprintf(try, sizeof(try), "%.*s%d", prefix, name, n);
            int used = 0;
            for(int i = 0; i < ndevs; i++)
                used |= strcmp(devs[i]->name, try) == 0;
            if(!used) {
                strcpy(dev->name, try);
                break;
            }
        }
    } else {
        snprintf(dev->name, IFNAMSIZ, "%s", name);
    }
    dev->ifindex = ndevs + 1;
    devs[ndevs] = dev;
    __atomic_store_n(&ndevs, ndevs + 1, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&dev_lock, f);
    // MAC addresses differ between machines: into the entropy pool (no credit)
    add_device_randomness(dev->dev_addr, sizeof(dev->dev_addr));
    notify(dev, NETDEV_REGISTER);
    return 0;
}

int netdev_count() {
    return __atomic_load_n(&ndevs, __ATOMIC_ACQUIRE);
}

netdev_t *netdev_get(int i) {
    return i >= 0 && i < netdev_count() ? devs[i] : NULL;
}

netdev_t *netdev_by_name(const char *name) {
    int n = netdev_count();
    for(int i = 0; i < n; i++)
        if(strcmp(devs[i]->name, (char *) name) == 0)
            return devs[i];
    return NULL;
}

netdev_t *netdev_by_index(int ifindex) {
    return netdev_get(ifindex - 1);
}

int netdev_set_up(netdev_t *dev, int up) {
    uint32_t old = __atomic_load_n(&dev->flags, __ATOMIC_RELAXED);
    if(up == ((old & IFF_UP) != 0))
        return 0;
    if(up)
        __atomic_or_fetch(&dev->flags, IFF_UP, __ATOMIC_SEQ_CST);
    else
        __atomic_and_fetch(&dev->flags, ~(uint32_t) IFF_UP, __ATOMIC_SEQ_CST);
    notify(dev, up ? NETDEV_UP : NETDEV_DOWN);
    netdev_schedule(dev);
    return 0;
}

int netdev_set_mtu(netdev_t *dev, uint32_t mtu) {
    if(mtu < 68 || mtu > 65535 || (dev->type == ARPHRD_ETHER && mtu > 1500))
        return -EINVAL;
    if(dev->mtu == mtu)
        return 0;
    dev->mtu = mtu;
    notify(dev, NETDEV_CHANGE);
    return 0;
}

void netdev_carrier(netdev_t *dev, int on) {
    on = on && !dev->dormant;
    if(dev->carrier == on)
        return;
    dev->carrier = on;
    printk("%s: link %s\n", dev->name, on ? "up" : "down");
    notify(dev, NETDEV_CHANGE);
}

/* ------------------------------------------------------------------------- */
/* Receive and send                                                          */
/* ------------------------------------------------------------------------- */

void netdev_schedule(netdev_t *dev) {
    __atomic_store_n(&dev->scheduled, 1, __ATOMIC_RELEASE);
    waitq_wake(&net_wq);
}

void netdev_rx(netdev_t *dev, netbuf_t *nb) {
    netdev_stat_add(&dev->stats.rx_packets, 1);
    netdev_stat_add(&dev->stats.rx_bytes, nb->len);
    nb->dev = dev;
    if(!(dev->flags & IFF_UP) || dev->header_ops->parse(nb, dev) < 0) {
        netdev_stat_add(&dev->stats.rx_dropped, 1);
        netbuf_free(nb);
        return;
    }
    for(int i = 0; i < nprotos; i++) {
        if(protos[i].type == nb->protocol) {
            protos[i].handler(nb);
            return;
        }
    }
    netbuf_free(nb);            // a protocol nobody speaks here (IPv6...)
}

int dev_queue_xmit(netbuf_t *nb) {
    netdev_t *dev = nb->dev;
    if(!netdev_running(dev)) {
        netdev_stat_add(&dev->stats.tx_dropped, 1);
        netbuf_free(nb);
        return -ENETDOWN;
    }
    size_t len = nb->len;
    if(dev->ops->xmit(dev, nb) < 0) {
        netdev_stat_add(&dev->stats.tx_dropped, 1);
        return -ENOBUFS;
    }
    netdev_stat_add(&dev->stats.tx_packets, 1);
    netdev_stat_add(&dev->stats.tx_bytes, len);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The thread                                                                */
/* ------------------------------------------------------------------------- */

static void net_main() {
    uint64_t busy_until = 0, next_tick = 0;
    while(1) {
        // The wake count before polling: work that comes after the poll
        // wakes the sleep below at once
        uint32_t seq = waitq_seq(&net_wq);
        int more = 0, any = 0, polled = 0;
        int n = netdev_count();
        for(int i = 0; i < n; i++) {
            netdev_t *dev = devs[i];
            if(dev->irq_driven && !__atomic_exchange_n(&dev->scheduled, 0, __ATOMIC_ACQ_REL))
                continue;
            if(!dev->irq_driven)
                polled = 1;
            int got = dev->ops->poll(dev, NET_BUDGET);
            if(got >= NET_BUDGET) {
                more = 1;
                __atomic_store_n(&dev->scheduled, 1, __ATOMIC_RELEASE);
            }
            any |= got > 0;
        }
        uint64_t now = clock_ns();
        if(__atomic_exchange_n(&kicked, 0, __ATOMIC_ACQ_REL))
            next_tick = 0;
        if(now >= next_tick) {
            for(int i = 0; i < ntimers; i++)
                timers[i](now);
            next_tick = now + TICK_NS / 2;
        }
        if(more)
            continue;
        if(any)
            busy_until = now + BUSY_NS;
        uint64_t timeout = !polled ? TICK_NS : now < busy_until ? POLL_FAST_NS : POLL_SLOW_NS;
        uint64_t f = irq_save();
        waitq_reason("packets");
        waitq_sleep_seq(&net_wq, seq, timeout);
        irq_restore(f);
    }
}

void net_start() {
    if(net_running)
        return;
    net_running = 1;
    start_kernel_proc("net", &net_main);
}

/* ------------------------------------------------------------------------- */
/* ioctl                                                                     */
/* ------------------------------------------------------------------------- */

int netdev_ioctl(uint64_t req, void *uarg) {
    int wireless = wireless_ioctl(req, uarg);
    if(wireless != -ENOIOCTLCMD)
        return wireless;

    switch(req) {
    case SIOCGIFNAME: case SIOCGIFINDEX: case SIOCGIFFLAGS: case SIOCSIFFLAGS:
    case SIOCGIFMTU: case SIOCSIFMTU: case SIOCGIFHWADDR:
        break;
    default:
        return -ENOIOCTLCMD;
    }
    if((req == SIOCSIFFLAGS || req == SIOCSIFMTU) && !subject_privileged(H_SUBJECT_PRIV_NET))
        return -EPERM;
    struct ifreq r;
    if(copy_from_user(&r, uarg, sizeof(r)) < 0)
        return -EFAULT;
    r.ifr_name[IFNAMSIZ - 1] = 0;
    netdev_t *dev = req == SIOCGIFNAME ? netdev_by_index(r.ifr_ifindex) : netdev_by_name(r.ifr_name);
    if(dev == NULL)
        return -ENODEV;
    switch(req) {
    case SIOCGIFNAME:
        strcpy(r.ifr_name, dev->name);
        break;
    case SIOCGIFINDEX:
        r.ifr_ifindex = dev->ifindex;
        break;
    case SIOCGIFFLAGS:
        r.ifr_flags = (short) (dev->flags | (netdev_running(dev) ? IFF_RUNNING : 0));
        break;
    case SIOCSIFFLAGS:
        return netdev_set_up(dev, (r.ifr_flags & IFF_UP) != 0);
    case SIOCGIFMTU:
        r.ifr_mtu = (int) dev->mtu;
        break;
    case SIOCSIFMTU:
        if(r.ifr_mtu < 0)
            return -EINVAL;
        return netdev_set_mtu(dev, (uint32_t) r.ifr_mtu);
    case SIOCGIFHWADDR:
        memset(&r.ifr_hwaddr, 0, sizeof(r.ifr_hwaddr));
        r.ifr_hwaddr.sa_family = dev->type;
        memcpy(r.ifr_hwaddr.sa_data, dev->dev_addr, dev->addr_len);
        break;
    }
    return copy_to_user(uarg, &r, sizeof(r));
}

/* ------------------------------------------------------------------------- */
/* /proc/net                                                                 */
/* ------------------------------------------------------------------------- */

void netdev_text_dev(textbuf_t *t) {
    tb_printf(t, "Inter-|   Receive                            |  Transmit\n");
    tb_printf(t, " face |bytes    packets errs drop            |bytes    packets errs drop\n");
    int n = netdev_count();
    for(int i = 0; i < n; i++) {
        netdev_stats_t *s = &devs[i]->stats;
        tb_printf(t, "%6s: %8lu %7lu %4lu %4lu             %8lu %7lu %4lu %4lu\n", devs[i]->name,
                  (unsigned long) s->rx_bytes, (unsigned long) s->rx_packets, (unsigned long) s->rx_errors,
                  (unsigned long) s->rx_dropped, (unsigned long) s->tx_bytes, (unsigned long) s->tx_packets,
                  (unsigned long) s->tx_errors, (unsigned long) s->tx_dropped);
    }
}

void netdev_text_nic(textbuf_t *t) {
    int n = netdev_count();
    for(int i = 0; i < n; i++) {
        netdev_t *d = devs[i];
        tb_printf(t, "%s: %s, %s%s, mtu %u, %s", d->name, d->driver ? d->driver : "?",
                  d->flags & IFF_UP ? "up" : "down", d->carrier ? "" : " (no carrier)", d->mtu,
                  d->irq_driven ? "interrupts" : "polled");
        if(d->addr_len)
            tb_printf(t, ", %02x:%02x:%02x:%02x:%02x:%02x", d->dev_addr[0], d->dev_addr[1],
                      d->dev_addr[2], d->dev_addr[3], d->dev_addr[4], d->dev_addr[5]);
        tb_printf(t, "\n");
        if(d->ops->text)
            d->ops->text(d, t);
    }
}
