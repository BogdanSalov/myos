/*
 * Simulated Wi-Fi, for testing everything above a wireless driver (netctl,
 * netd, the panel applet) where there is no Wi-Fi card: QEMU has none. Like
 * Linux's mac80211_hwsim, only with "wifisim" on the kernel command line.
 *
 * The first Ethernet card becomes wlan0 with wireless_ops_t: its frames go
 * through only while it is "joined" (netdev_t.dormant), so DHCP and the
 * internet behind it are real. The access points exist only here; lines
 * written to /dev/wifisim move them:
 *
 *   ap <ssid> <passphrase> [rssi]   appears (or changes)
 *   gone <ssid>                     disappears without a word
 *   deauth                          the joined one throws the station out
 */
#include <drivers/net/wifisim.h>
#include <boot_info.h>
#include <net/netdev.h>
#include <net/wireless.h>
#include <fs/devfs.h>
#include <fs/vfs.h>
#include <arch/x86_64/clock.h>
#include <proc/spinlock.h>
#include <shared/net/netctl.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <kmsg.h>

#define SIM_APS         8
#define SCAN_NS         (500 * NSEC_PER_MSEC)
#define STEP_NS         (150 * NSEC_PER_MSEC)   // of a join
#define BEACON_LOSS_NS  NSEC_PER_SEC

typedef struct {
    int used;
    char ssid[WIFI_SCAN_MAX_SSID_LEN + 1];
    char pass[WIFI_CONNECT_PASSPHRASE_MAX + 1];
    int8_t rssi;
} sim_ap_t;

static netdev_t *sim_dev;
static spinlock_t sim_lock = SPINLOCK_INIT("wifisim");
static sim_ap_t aps[SIM_APS];
static sim_ap_t found[SIM_APS];         // the latest scan
static wifi_scan_status_t scan;
static wifi_connect_status_t join;
static sim_ap_t joined;                 // the access point and the passphrase given
static uint64_t scan_end, step_at, lost_at;

static sim_ap_t *find_ap(const char *ssid) {
    for(int i = 0; i < SIM_APS; i++)
        if(aps[i].used && strcmp(aps[i].ssid, (char *) ssid) == 0)
            return &aps[i];
    return NULL;
}

// sim_lock held; the caller posts the event
static void set_join(uint32_t state, int error) {
    join.failed_stage = state == WIFI_CONNECT_FAILED ? (uint16_t) join.state : 0;
    join.state = state;
    join.error = error;
    step_at = clock_ns() + STEP_NS;
    lost_at = 0;
    sim_dev->dormant = state != WIFI_CONNECT_CONNECTED;
}

static void changed(uint32_t events) {
    if(events & NETCTL_EV_WIFI_CONNECT) {
        // The card tells its carrier when it is polled
        if(sim_dev->dormant)
            netdev_carrier(sim_dev, 0);
        netdev_schedule(sim_dev);
    }
    if(events)
        netdev_event_post(sim_dev, events);
}

static void sim_timer(uint64_t now) {
    uint32_t events = 0;
    uint64_t f = spin_lock_irqsave(&sim_lock);
    if(scan.state == WIFI_SCAN_ACTIVE && now >= scan_end) {
        scan.result_count = 0;
        for(int i = 0; i < SIM_APS; i++)
            if(aps[i].used)
                found[scan.result_count++] = aps[i];
        scan.state = WIFI_SCAN_COMPLETE;
        events |= NETCTL_EV_WIFI_SCAN;
    }
    sim_ap_t *ap = find_ap(joined.ssid);
    if(join.state == WIFI_CONNECT_CONNECTED) {
        if(ap)
            lost_at = 0;
        else if(lost_at == 0)
            lost_at = now + BEACON_LOSS_NS;
        else if(now >= lost_at) {
            set_join(WIFI_CONNECT_FAILED, -ETIMEDOUT);
            events |= NETCTL_EV_WIFI_CONNECT;
        }
    } else if(join.state >= WIFI_CONNECT_AUTHENTICATING && join.state <= WIFI_CONNECT_WPA2 &&
              now >= step_at) {
        if(ap == NULL || (join.state == WIFI_CONNECT_WPA2 && strcmp(ap->pass, joined.pass) != 0))
            set_join(WIFI_CONNECT_FAILED, -ETIMEDOUT);
        else
            set_join(join.state + 1, 0);
        events |= NETCTL_EV_WIFI_CONNECT;
    }
    spin_unlock_irqrestore(&sim_lock, f);
    changed(events);
}

static int sim_scan_start(netdev_t *dev, const wifi_scan_request_t *request) {
    (void) dev;
    (void) request;
    uint64_t f = spin_lock_irqsave(&sim_lock);
    int busy = scan.state == WIFI_SCAN_ACTIVE;
    if(!busy) {
        scan.state = WIFI_SCAN_ACTIVE;
        scan.sequence++;
        scan.result_count = 0;
        scan_end = clock_ns() + SCAN_NS;
    }
    spin_unlock_irqrestore(&sim_lock, f);
    if(busy)
        return -EBUSY;
    changed(NETCTL_EV_WIFI_SCAN);
    return 0;
}

static int sim_scan_status(netdev_t *dev, wifi_scan_status_t *out) {
    (void) dev;
    uint64_t f = spin_lock_irqsave(&sim_lock);
    *out = scan;
    spin_unlock_irqrestore(&sim_lock, f);
    return 0;
}

static int sim_scan_result(netdev_t *dev, uint32_t index, wifi_scan_result_t *out) {
    (void) dev;
    int r = -ENOENT;
    memset(out, 0, sizeof(*out));
    uint64_t f = spin_lock_irqsave(&sim_lock);
    if(index < scan.result_count) {
        const sim_ap_t *ap = &found[index];
        out->index = index;
        out->result_count = scan.result_count;
        out->valid = 1;
        out->bssid[0] = 0x02;
        out->bssid[5] = (uint8_t) (index + 1);
        out->ssid_length = (uint8_t) strlen(ap->ssid);
        memcpy(out->ssid, ap->ssid, out->ssid_length);
        out->band = 1;
        out->channel = (uint8_t) (1 + 5 * (index % 3));
        out->rssi_dbm = ap->rssi;
        out->security = WIFI_SECURITY_WPA2;
        r = 0;
    }
    spin_unlock_irqrestore(&sim_lock, f);
    return r;
}

static int sim_connect(netdev_t *dev, const wifi_connect_request_t *request) {
    (void) dev;
    int r = 0;
    uint64_t f = spin_lock_irqsave(&sim_lock);
    if(scan.state == WIFI_SCAN_ACTIVE ||
       (join.state != WIFI_CONNECT_IDLE && join.state != WIFI_CONNECT_FAILED))
        r = -EBUSY;
    else if(request->index >= scan.result_count)
        r = -ENOENT;
    else if(request->passphrase_length > WIFI_CONNECT_PASSPHRASE_MAX)
        r = -EINVAL;
    if(r == 0) {
        joined = found[request->index];
        memset(joined.pass, 0, sizeof(joined.pass));
        memcpy(joined.pass, request->passphrase, request->passphrase_length);
        memset(join.bssid, 0, sizeof(join.bssid));
        join.bssid[0] = 0x02;
        join.bssid[5] = (uint8_t) (request->index + 1);
        set_join(WIFI_CONNECT_AUTHENTICATING, 0);
    }
    spin_unlock_irqrestore(&sim_lock, f);
    if(r == 0)
        changed(NETCTL_EV_WIFI_CONNECT);
    return r;
}

static int sim_connect_status(netdev_t *dev, wifi_connect_status_t *out) {
    (void) dev;
    uint64_t f = spin_lock_irqsave(&sim_lock);
    *out = join;
    spin_unlock_irqrestore(&sim_lock, f);
    return 0;
}

static int sim_disconnect(netdev_t *dev) {
    (void) dev;
    uint64_t f = spin_lock_irqsave(&sim_lock);
    int was = join.state != WIFI_CONNECT_IDLE;
    if(was)
        set_join(WIFI_CONNECT_IDLE, 0);
    spin_unlock_irqrestore(&sim_lock, f);
    if(was)
        changed(NETCTL_EV_WIFI_CONNECT);
    return 0;
}

static const wireless_ops_t sim_ops = {
    .scan_start = sim_scan_start,
    .scan_status = sim_scan_status,
    .scan_result = sim_scan_result,
    .connect = sim_connect,
    .connect_status = sim_connect_status,
    .disconnect = sim_disconnect,
};

/* ------------------------------------------------------------------------- */
/* /dev/wifisim                                                              */
/* ------------------------------------------------------------------------- */

// The next word of the line into out: its length, 0 none, -1 too long
static int word(const char **p, char *out, int size) {
    int n = 0;
    while(**p == ' ')
        (*p)++;
    while(**p && **p != ' ' && **p != '\n') {
        if(n + 1 >= size)
            return -1;
        out[n++] = *(*p)++;
    }
    out[n] = 0;
    return n;
}

static int64_t sim_write(vfile_t *file, const void *buf, uint64_t off, uint64_t n) {
    (void) file;
    (void) off;
    char line[128], verb[8], number[8];
    sim_ap_t ap;
    memset(&ap, 0, sizeof(ap));
    if(n == 0 || n >= sizeof(line))
        return -EINVAL;
    memcpy(line, buf, n);
    line[n] = 0;
    const char *p = line;
    if(word(&p, verb, sizeof(verb)) <= 0)
        return -EINVAL;

    if(strcmp(verb, "deauth") == 0) {
        uint64_t f = spin_lock_irqsave(&sim_lock);
        int was = join.state == WIFI_CONNECT_CONNECTED;
        if(was)
            set_join(WIFI_CONNECT_FAILED, -ECONNRESET);
        spin_unlock_irqrestore(&sim_lock, f);
        if(was)
            changed(NETCTL_EV_WIFI_CONNECT);
        return (int64_t) n;
    }
    if(word(&p, ap.ssid, sizeof(ap.ssid)) <= 0)
        return -EINVAL;
    if(strcmp(verb, "gone") == 0) {
        uint64_t f = spin_lock_irqsave(&sim_lock);
        sim_ap_t *old = find_ap(ap.ssid);
        if(old)
            old->used = 0;
        spin_unlock_irqrestore(&sim_lock, f);
        return old ? (int64_t) n : -ENOENT;
    }
    if(strcmp(verb, "ap") != 0 || word(&p, ap.pass, sizeof(ap.pass)) <= 0 ||
       word(&p, number, sizeof(number)) < 0)
        return -EINVAL;
    ap.used = 1;
    ap.rssi = -50;
    if(number[0] == '-') {
        int v = 0;
        for(int i = 1; number[i] >= '0' && number[i] <= '9'; i++)
            v = v * 10 + number[i] - '0';
        ap.rssi = (int8_t) -(v > 127 ? 127 : v);
    }
    uint64_t f = spin_lock_irqsave(&sim_lock);
    sim_ap_t *slot = find_ap(ap.ssid);
    for(int i = 0; i < SIM_APS && slot == NULL; i++)
        if(!aps[i].used)
            slot = &aps[i];
    if(slot)
        *slot = ap;
    spin_unlock_irqrestore(&sim_lock, f);
    return slot ? (int64_t) n : -ENOSPC;
}

static const file_ops_t sim_fops = { .write = sim_write };

void wifisim_init(void) {
    char value[8];
    if(!cmdline_get("wifisim", value, sizeof(value)))
        return;
    for(int i = 0; i < netdev_count() && sim_dev == NULL; i++)
        if(netdev_get(i)->type == ARPHRD_ETHER && netdev_get(i)->wireless == NULL)
            sim_dev = netdev_get(i);
    if(sim_dev == NULL) {
        printk(KERN_ERR "wifisim: no Ethernet card to use\n");
        return;
    }
    // Boot: nobody has looked the device up by its name yet
    strcpy(sim_dev->name, "wlan0");
    sim_dev->dormant = 1;
    sim_dev->carrier = 0;
    sim_dev->wireless = &sim_ops;
    net_timer_register(sim_timer);
    devfs_register("wifisim", &sim_fops, 0, NULL);
    printk("wifisim: %s is a simulated Wi-Fi card, /dev/wifisim controls the access points\n",
           sim_dev->name);
}
