/*
 * Wi-Fi management inside netd: networks grouped by SSID, join by SSID,
 * saved passphrases (/config/netd/wifi.cfg) and joining saved networks
 * whenever one is in range. The kernel driver keeps only one scan snapshot
 * and one join; netd reaches it through the kernel's control channel
 * (NETCTL_WIFI_*) and learns about scan and join progress, and about a lost
 * access point, from the kernel's events.
 *
 * Joining by itself: update() looks at the state after every event and at
 * its own deadline and does the next step: not joined and allowed to
 * (auto_enabled) -> scan -> join the strongest saved network of the list.
 * The radio must look around for a network to appear, so while nothing is
 * joined scans repeat, less and less often (5 to 30 s); while joined there
 * is neither a scan nor a timer. A network that refuses the join is left
 * alone for a while, so the next saved one gets its turn.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include "netd.h"

#define WIFI_SAVED_MAX NETD_MAX_WIFI_SAVED
#define WIFI_SCAN_RESULTS_MAX 256U

/* Scans for a saved network while not joined: the first pause and the longest */
#define RESCAN_FIRST MX_SEC(5)
#define RESCAN_MAX   MX_SEC(30)
/* A saved network after a failed join: the first pause and the longest */
#define RETRY_FIRST  MX_SEC(10)
#define RETRY_MAX    MX_SEC(300)
/* A list this old doesn't say what is in range now */
#define LIST_FRESH   MX_SEC(10)
/* After a join the user asked for failed: time to read why and try again */
#define USER_PAUSE   MX_SEC(15)
/* A connection that lasted this long was a good one: look for it eagerly */
#define STABLE_LINK  MX_SEC(30)

typedef struct {
    uint8_t ssid_length;
    uint8_t ssid[WIFI_SCAN_MAX_SSID_LEN];
    uint8_t passphrase_length;
    char passphrase[WIFI_CONNECT_PASSPHRASE_MAX];
    /* Not in the file: joins that failed in a row, and when to try again */
    uint32_t failures;
    mx_time_t retry_at;
} saved_network_t;

static saved_network_t saved[WIFI_SAVED_MAX];
static uint32_t saved_count;

static uint8_t current_ssid[WIFI_SCAN_MAX_SSID_LEN];
static uint8_t current_ssid_length;

/* The network whose last join ended in the WPA2 handshake: a wrong passphrase? */
static uint8_t refused_ssid[WIFI_SCAN_MAX_SSID_LEN];
static uint8_t refused_ssid_length;

/* The join being made; its passphrase is saved once it is connected */
enum { JOIN_NONE, JOIN_WAITING /* for the scan to end */, JOIN_STARTED };
static saved_network_t pending;
static int pending_state, pending_save;

static int auto_enabled = 1;    /* off after a disconnect by hand */
static int auto_joined;         /* the current network is netd's own choice */
static mx_time_t auto_after;    /* not before this time */
static mx_time_t next_scan;
static mx_duration_t rescan = RESCAN_FIRST;
static mx_time_t next_update = NETD_NEVER;

static uint32_t link_state = WIFI_CONNECT_IDLE;     /* the last one seen */
static mx_time_t connected_at;
static mx_time_t lost_at;

/* A join that ended before the driver heard of it (WIFI_CONNECT_FAILED), or idle */
static wifi_connect_status_t refused;

/* The list of the last complete scan: the driver drops its own when the next
 * scan starts */
static wifi_scan_result_t results[WIFI_SCAN_RESULTS_MAX];
static uint32_t result_count, list_sequence;
static mx_time_t list_time;     /* 0: there is no list */

static void wipe(void *data, size_t size) {
    netd_wipe(data, size);
}

static int joining(uint32_t state) {
    return state >= WIFI_CONNECT_AUTHENTICATING && state <= WIFI_CONNECT_CONNECTED;
}

static int supported(uint8_t security) {
    return security == 0U || ((security & WIFI_SECURITY_WPA2) &&
           !(security & (WIFI_SECURITY_WEP | WIFI_SECURITY_UNKNOWN)));
}

static int valid_passphrase(const uint8_t *text, size_t length) {
    if(length < NETD_WIFI_PASSPHRASE_MIN || length > WIFI_CONNECT_PASSPHRASE_MAX)
        return 0;
    for(size_t i = 0; i < length; i++)
        if(text[i] < 32 || text[i] > 126)
            return 0;
    return 1;
}

static int same_ssid(const uint8_t *a, size_t a_length, const uint8_t *b, size_t b_length) {
    return a_length == b_length && memcmp(a, b, a_length) == 0;
}

static saved_network_t *find_saved(const uint8_t *ssid, size_t length) {
    for(uint32_t i = 0; i < saved_count; i++)
        if(same_ssid(saved[i].ssid, saved[i].ssid_length, ssid, length))
            return &saved[i];
    return NULL;
}

static int hex_value(char c) {
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Line format: "network <SSID as hex> <passphrase to the end of the line>". */
static void parse_line(char *line) {
    if(strncmp(line, "network ", 8) != 0 || saved_count >= WIFI_SAVED_MAX)
        return;
    char *hex = line + 8;
    char *space = strchr(hex, ' ');
    if(space == NULL)
        return;
    size_t hex_length = (size_t) (space - hex);
    if(hex_length == 0 || hex_length % 2 || hex_length / 2 > WIFI_SCAN_MAX_SSID_LEN)
        return;
    saved_network_t entry;
    memset(&entry, 0, sizeof(entry));
    for(size_t i = 0; i < hex_length / 2; i++) {
        int hi = hex_value(hex[2 * i]), lo = hex_value(hex[2 * i + 1]);
        if(hi < 0 || lo < 0)
            return;
        entry.ssid[i] = (uint8_t) (hi << 4 | lo);
    }
    entry.ssid_length = (uint8_t) (hex_length / 2);
    char *pass = space + 1;
    size_t pass_length = strlen(pass);
    while(pass_length && pass[pass_length - 1] == '\r')
        pass_length--;
    if(!valid_passphrase((const uint8_t *) pass, pass_length) ||
       find_saved(entry.ssid, entry.ssid_length))
        return;
    entry.passphrase_length = (uint8_t) pass_length;
    memcpy(entry.passphrase, pass, pass_length);
    saved[saved_count++] = entry;
}

static void load_saved(void) {
    static char buffer[WIFI_SAVED_MAX * 160 + 256];
    saved_count = 0;
    long n = store_read(NETD_WIFI_FILE_PATH, buffer, sizeof(buffer));
    if(n <= 0)
        return;
    for(char *line = buffer; line && *line;) {
        char *next = strchr(line, '\n');
        if(next)
            *next++ = 0;
        parse_line(line);
        line = next;
    }
    wipe(buffer, sizeof(buffer));
}

static int store_saved(void) {
    static char buffer[WIFI_SAVED_MAX * 160 + 256];
    size_t used = (size_t) snprintf(buffer, sizeof(buffer),
        "# Saved Wi-Fi networks, managed by netd.\n"
        "# network <SSID in hex> <WPA2 passphrase>\n");
    for(uint32_t i = 0; i < saved_count; i++) {
        used += (size_t) snprintf(buffer + used, sizeof(buffer) - used, "network ");
        for(uint32_t j = 0; j < saved[i].ssid_length; j++)
            used += (size_t) snprintf(buffer + used, sizeof(buffer) - used, "%02x",
                                      saved[i].ssid[j]);
        used += (size_t) snprintf(buffer + used, sizeof(buffer) - used, " %.*s\n",
                                  (int) saved[i].passphrase_length, saved[i].passphrase);
    }
    int result = store_write(NETD_WIFI_FILE_PATH, buffer, used, 1);
    wipe(buffer, sizeof(buffer));
    service_notify(NETD_EVENT_WIFI_SAVED, 0);
    return result;
}

/* The newest network goes first; the oldest drops out when the list is full. */
static void remember(const saved_network_t *network) {
    saved_network_t *old = find_saved(network->ssid, network->ssid_length);
    uint32_t end = old ? (uint32_t) (old - saved) : saved_count;
    if(end == WIFI_SAVED_MAX)
        end--;
    memmove(&saved[1], &saved[0], end * sizeof(saved[0]));
    saved[0] = *network;
    if(!old && saved_count < WIFI_SAVED_MAX)
        saved_count++;
    (void) store_saved();
}

/* The BSS list of the driver, many per request */
static int load_results(void) {
    uint32_t have = 0, total = 0;
    do {
        netctl_range_t q = {have, NETCTL_RANGE_MAX};
        uint32_t count = 0;
        int e = kctl_call(NETCTL_WIFI_RESULTS, 0, &q, sizeof(q), results + have,
                          (uint32_t) ((WIFI_SCAN_RESULTS_MAX - have) * sizeof(results[0])),
                          &count, &total);
        if(e < 0) {
            list_time = 0;
            result_count = 0;
            return e;
        }
        if(count == 0)
            break;
        have += count;
    } while(have < total && have < WIFI_SCAN_RESULTS_MAX);
    result_count = have;
    return 0;
}

/* The driver's state; the list of a scan that ended is taken over */
static int kernel_status(netctl_wifi_status_t *status) {
    memset(status, 0, sizeof(*status));
    int e = kctl_call(NETCTL_WIFI_STATUS, 0, NULL, 0, status, sizeof(*status), NULL, NULL);
    if(e < 0)
        return e;
    if(status->scan.state == WIFI_SCAN_COMPLETE &&
       (list_time == 0 || list_sequence != status->scan.sequence) && load_results() == 0) {
        list_sequence = status->scan.sequence;
        list_time = netd_now();
    }
    return 0;
}

/* The join as clients see it: a join that waits for a scan is under way too */
static void shown_status(const wifi_connect_status_t *kernel, wifi_connect_status_t *out) {
    *out = *kernel;
    if(pending_state == JOIN_WAITING) {
        memset(out, 0, sizeof(*out));
        out->state = WIFI_CONNECT_AUTHENTICATING;
    } else if(refused.state != WIFI_CONNECT_IDLE) {
        *out = refused;
    }
}

static int wireless_ifindex(void) {
    for(int slot = 0; slot < (int) NETD_MAX_INTERFACES; slot++) {
        iface_t *f = iface_by_slot(slot);
        if(f && (f->link.features & NETCTL_LINK_WIRELESS))
            return (int) f->link.ifindex;
    }
    return 0;
}

static void set_current(const uint8_t *ssid, size_t length) {
    current_ssid_length = (uint8_t) length;
    memset(current_ssid, 0, sizeof(current_ssid));
    memcpy(current_ssid, ssid, length);
}

static void drop_pending(void) {
    wipe(&pending, sizeof(pending));
    pending_state = JOIN_NONE;
    pending_save = 0;
}

int wifi_state(uint32_t flags, netd_wifi_state_t *out) {
    memset(out, 0, sizeof(*out));
    netctl_wifi_status_t st;
    int error = kernel_status(&st);
    if(error < 0)
        return error;
    out->scan = st.scan;
    shown_status(&st.connect, &out->connect);
    out->ifindex = (uint32_t) wireless_ifindex();
    out->autojoin = (uint8_t) ((auto_enabled ? NETD_WIFI_AUTO_ENABLED : 0) |
                               (auto_joined ? NETD_WIFI_AUTO_JOINED : 0));
    out->list_time = (uint64_t) list_time;
    if(out->connect.state != WIFI_CONNECT_IDLE) {
        out->current_ssid_length = current_ssid_length;
        memcpy(out->current_ssid, current_ssid, current_ssid_length);
    }
    if(flags & NETD_WIFI_STATE_NO_LIST)
        return 0;

    for(uint32_t i = 0; i < result_count; i++) {
        wifi_scan_result_t r = results[i];
        if(!r.valid || r.ssid_length == 0 || r.ssid_length > WIFI_SCAN_MAX_SSID_LEN)
            continue;
        netd_wifi_network_t *n = NULL;
        for(uint32_t j = 0; j < out->count; j++)
            if(same_ssid(out->networks[j].ssid, out->networks[j].ssid_length,
                         r.ssid, r.ssid_length))
                n = &out->networks[j];
        if(n == NULL) {
            if(out->count == NETD_MAX_WIFI_NETWORKS)
                continue;
            n = &out->networks[out->count++];
            n->ssid_length = r.ssid_length;
            memcpy(n->ssid, r.ssid, r.ssid_length);
            n->rssi_dbm = -128;
        }
        n->bss_count++;
        /* The join picks the strongest supported BSS: show that one. */
        /* Prefer protected supported BSSes over open namesakes. */
        int rank = supported(r.security) ? (r.security ? 2 : 1) : 0;
        int old_rank = supported(n->security) ? (n->security ? 2 : 1) : 0;
        int better = rank > old_rank || (rank == old_rank && r.rssi_dbm > n->rssi_dbm);
        if(n->bss_count == 1 || better) {
            n->security = r.security;
            n->rssi_dbm = r.rssi_dbm;
            n->band = r.band;
            n->channel = r.channel;
            memcpy(n->bssid, r.bssid, sizeof(n->bssid));
        }
    }
    for(uint32_t i = 0; i < out->count; i++) {
        netd_wifi_network_t *n = &out->networks[i];
        if(supported(n->security))
            n->flags |= NETD_WIFI_NETWORK_SUPPORTED;
        if(find_saved(n->ssid, n->ssid_length))
            n->flags |= NETD_WIFI_NETWORK_SAVED;
        if(joining(out->connect.state) &&
           same_ssid(n->ssid, n->ssid_length, out->current_ssid, out->current_ssid_length))
            n->flags |= NETD_WIFI_NETWORK_CURRENT;
        if(same_ssid(n->ssid, n->ssid_length, refused_ssid, refused_ssid_length))
            n->flags |= NETD_WIFI_NETWORK_REFUSED;
    }
    /* Current network first, then by signal strength (insertion sort). */
    for(uint32_t i = 1; i < out->count; i++) {
        netd_wifi_network_t key = out->networks[i];
        uint32_t j = i;
        while(j > 0) {
            const netd_wifi_network_t *p = &out->networks[j - 1];
            int key_current = key.flags & NETD_WIFI_NETWORK_CURRENT;
            int p_current = p->flags & NETD_WIFI_NETWORK_CURRENT;
            if(p_current > key_current ||
               (p_current == key_current && p->rssi_dbm >= key.rssi_dbm))
                break;
            out->networks[j] = out->networks[j - 1];
            j--;
        }
        out->networks[j] = key;
    }
    return 0;
}

/* Strongest supported BSS with this SSID in the list: its index, or -errno */
static int find_bss(const uint8_t *ssid, size_t length, int want_open) {
    int found = -1, unsupported = 0;
    for(uint32_t i = 0; i < result_count; i++) {
        const wifi_scan_result_t *r = &results[i];
        if(!r->valid || !same_ssid(r->ssid, r->ssid_length, ssid, length))
            continue;
        if(!supported(r->security) || (r->security == 0U) != want_open)
            unsupported = 1;
        else if(found < 0 || r->rssi_dbm > results[found].rssi_dbm)
            found = (int) i;
    }
    return found >= 0 ? found : unsupported ? -EOPNOTSUPP : -ENOENT;
}

/* Leave the current network so the driver accepts a new join. */
static void leave_current(void) {
    netctl_wifi_status_t st;
    if(kernel_status(&st) == 0 && st.connect.state != WIFI_CONNECT_IDLE)
        (void) kctl_call(NETCTL_WIFI_DISCONNECT, 0, NULL, 0, NULL, 0, NULL, NULL);
    link_state = WIFI_CONNECT_IDLE;
}

static void notify_connect(void) {
    service_notify(NETD_EVENT_WIFI_CONNECT | NETD_EVENT_INTERFACES,
                   (uint32_t) wireless_ifindex());
}

static int start_scan(void) {
    /* Passive scan of every allowed channel, as "wifi scan" does. */
    wifi_scan_request_t request;
    memset(&request, 0, sizeof(request));
    request.passive = 1;
    return kctl_call(NETCTL_WIFI_SCAN, 0, &request, sizeof(request), NULL, 0, NULL, NULL);
}

/* The network of pending, from the driver's list as it is now */
static int join_pending(void) {
    int bss = find_bss(pending.ssid, pending.ssid_length, pending.passphrase_length == 0);
    if(bss < 0)
        return bss;
    leave_current();
    wifi_connect_request_t request;
    memset(&request, 0, sizeof(request));
    request.index = (uint32_t) bss;
    request.passphrase_length = pending.passphrase_length;
    memcpy(request.passphrase, pending.passphrase, pending.passphrase_length);
    int error = kctl_call(NETCTL_WIFI_CONNECT, 0, &request, sizeof(request), NULL, 0, NULL, NULL);
    wipe(&request, sizeof(request));
    /* The old lease belongs to the network that was left. */
    iface_link_changed((uint32_t) wireless_ifindex());
    if(error < 0)
        return error;
    pending_state = JOIN_STARTED;
    link_state = WIFI_CONNECT_AUTHENTICATING;
    return 0;
}

static void set_pending(const uint8_t *ssid, size_t ssid_length,
                        const char *passphrase, size_t pass_length, int save) {
    saved_network_t next;
    memset(&next, 0, sizeof(next));
    next.ssid_length = (uint8_t) ssid_length;
    memcpy(next.ssid, ssid, ssid_length);
    next.passphrase_length = (uint8_t) pass_length;
    memcpy(next.passphrase, passphrase, pass_length);
    pending = next;
    pending_state = JOIN_WAITING;
    pending_save = save;
    wipe(&next, sizeof(next));
    set_current(ssid, ssid_length);
    memset(&refused, 0, sizeof(refused));
}

int wifi_join(const netd_wifi_join_t *request) {
    if(request->ssid_length == 0 || request->ssid_length > WIFI_SCAN_MAX_SSID_LEN ||
       request->passphrase_length > WIFI_CONNECT_PASSPHRASE_MAX ||
       (request->flags & ~NETD_WIFI_JOIN_SAVE))
        return -EINVAL;
    const char *passphrase = (const char *) request->passphrase;
    size_t pass_length = request->passphrase_length;
    if(pass_length == 0) {
        saved_network_t *known = find_saved(request->ssid, request->ssid_length);
        if(known != NULL) {
            passphrase = known->passphrase;
            pass_length = known->passphrase_length;
        }
    } else if(!valid_passphrase(request->passphrase, pass_length)) {
        return -EINVAL;
    }

    netctl_wifi_status_t st;
    int error = kernel_status(&st);
    if(error < 0)
        return error;
    /* The driver joins only what its last scan found. When that list is being
     * made anew (or there is none) the join waits for it. */
    int wait = st.scan.state != WIFI_SCAN_COMPLETE;
    if(list_time) {
        int bss = find_bss(request->ssid, request->ssid_length, pass_length == 0);
        if(bss < 0)
            return bss;
    }
    if(wait && st.scan.state != WIFI_SCAN_ACTIVE && (error = start_scan()) < 0)
        return error;

    set_pending(request->ssid, request->ssid_length, passphrase, pass_length,
                pass_length != 0 && (request->flags & NETD_WIFI_JOIN_SAVE) != 0);
    if(wait) {
        notify_connect();
    } else if((error = join_pending()) < 0) {
        drop_pending();
        return error;
    }
    if(same_ssid(request->ssid, request->ssid_length, refused_ssid, refused_ssid_length))
        refused_ssid_length = 0;
    auto_enabled = 1;
    auto_joined = 0;
    return 0;
}

int wifi_forget(const netd_wifi_join_t *request) {
    saved_network_t *known = find_saved(request->ssid, request->ssid_length);
    if(request->ssid_length == 0 || known == NULL)
        return -ENOENT;
    uint32_t at = (uint32_t) (known - saved);
    memmove(&saved[at], &saved[at + 1], (saved_count - at - 1) * sizeof(saved[0]));
    saved_count--;
    wipe(&saved[saved_count], sizeof(saved[0]));
    if(same_ssid(pending.ssid, pending.ssid_length, request->ssid, request->ssid_length))
        pending_save = 0;
    if(same_ssid(refused_ssid, refused_ssid_length, request->ssid, request->ssid_length))
        refused_ssid_length = 0;
    return store_saved() < 0 ? -EIO : 0;
}

/* Join by scan index (NETD_OP_WIFI_CONNECT_BSS): remember which SSID it is. */
int wifi_connect_bss(const wifi_connect_request_t *request) {
    if(request->passphrase_length > WIFI_CONNECT_PASSPHRASE_MAX)
        return -EINVAL;
    drop_pending();
    leave_current();
    int e = kctl_call(NETCTL_WIFI_CONNECT, 0, request, sizeof(*request), NULL, 0, NULL, NULL);
    if(e < 0)
        return e;
    iface_link_changed((uint32_t) wireless_ifindex());
    if(request->index < result_count) {
        const wifi_scan_result_t *r = &results[request->index];
        set_pending(r->ssid, r->ssid_length, (const char *) request->passphrase,
                    request->passphrase_length, 0);
        pending_state = JOIN_STARTED;
    }
    link_state = WIFI_CONNECT_AUTHENTICATING;
    auto_enabled = 1;
    auto_joined = 0;
    return 0;
}

int wifi_disconnect(void) {
    auto_enabled = auto_joined = 0;
    drop_pending();
    memset(&refused, 0, sizeof(refused));
    link_state = WIFI_CONNECT_IDLE;
    notify_connect();
    int e = kctl_call(NETCTL_WIFI_DISCONNECT, 0, NULL, 0, NULL, 0, NULL, NULL);
    if(e < 0)
        return e;
    iface_link_changed((uint32_t) wireless_ifindex());
    return 0;
}

int wifi_scan(const wifi_scan_request_t *request) {
    int e = kctl_call(NETCTL_WIFI_SCAN, 0, request, sizeof(*request), NULL, 0, NULL, NULL);
    /* netd's own scan is running: it serves a request for everything as well */
    return e == -EBUSY && request->passive && request->channel_count == 0 ? 0 : e;
}

int wifi_results(uint32_t first, wifi_scan_result_t *out, uint32_t max, uint32_t *count,
                 uint32_t *total) {
    netctl_wifi_status_t st;
    int e = kernel_status(&st);
    if(e < 0)
        return e;
    if(list_time == 0)
        return -EAGAIN;
    *count = first >= result_count ? 0 : result_count - first < max ? result_count - first : max;
    *total = result_count;
    memcpy(out, results + first, *count * sizeof(*out));
    return 0;
}

int wifi_status(uint32_t ifindex, wifi_connect_status_t *out) {
    netctl_wifi_status_t st;
    memset(&st, 0, sizeof(st));
    int e = kctl_call(NETCTL_WIFI_STATUS, ifindex, NULL, 0, &st, sizeof(st), NULL, NULL);
    shown_status(&st.connect, out);
    return e;
}

uint32_t wifi_saved(netd_wifi_saved_t *out, uint32_t max) {
    uint32_t n = 0;
    for(uint32_t i = 0; i < saved_count && n < max; i++) {
        memset(&out[n], 0, sizeof(out[n]));
        out[n].ssid_length = saved[i].ssid_length;
        memcpy(out[n].ssid, saved[i].ssid, saved[i].ssid_length);
        n++;
    }
    return n;
}

/* ------------------------------------------------------------------------ */
/* Joining saved networks                                                   */
/* ------------------------------------------------------------------------ */

static void join_succeeded(mx_time_t now) {
    connected_at = now;
    if(same_ssid(current_ssid, current_ssid_length, refused_ssid, refused_ssid_length))
        refused_ssid_length = 0;
    if(pending_state == JOIN_STARTED && pending_save)
        remember(&pending);
    saved_network_t *known = find_saved(current_ssid, current_ssid_length);
    if(known) {
        known->failures = 0;
        known->retry_at = 0;
    }
    drop_pending();
}

static void join_failed(mx_time_t now, int wrong_passphrase) {
    if(wrong_passphrase) {
        refused_ssid_length = pending.ssid_length;
        memcpy(refused_ssid, pending.ssid, sizeof(refused_ssid));
    }
    saved_network_t *known = find_saved(pending.ssid, pending.ssid_length);
    if(known) {
        mx_duration_t pause = RETRY_FIRST;
        for(uint32_t i = 0; i < known->failures && pause < RETRY_MAX; i++)
            pause *= 2;
        known->failures++;
        known->retry_at = now + (pause < RETRY_MAX ? pause : RETRY_MAX);
    }
    if(!auto_joined)
        auto_after = now + USER_PAUSE;
    drop_pending();
}

/* What happened to the join since the last look */
static void follow_join(const wifi_connect_status_t *st, mx_time_t now) {
    int lost = st->state == WIFI_CONNECT_FAILED && st->failed_stage == WIFI_CONNECT_CONNECTED;
    if((st->state == WIFI_CONNECT_CONNECTED || lost) && link_state != WIFI_CONNECT_CONNECTED &&
       joining(link_state)) {
        join_succeeded(now);
        link_state = WIFI_CONNECT_CONNECTED;
    }
    if(link_state == WIFI_CONNECT_CONNECTED && !joining(st->state)) {
        if(lost)
            printf("netd: Wi-Fi connection lost (%s)\n", strerror(-st->error));
        if(now - connected_at >= STABLE_LINK)
            rescan = RESCAN_FIRST;
        lost_at = next_scan = now;
    } else if(pending_state == JOIN_STARTED && !joining(st->state)) {
        join_failed(now, st->failed_stage == WIFI_CONNECT_WPA2);
    }
    link_state = st->state;
}

/* The strongest saved network of the list that may be tried now */
static saved_network_t *best_saved(mx_time_t now) {
    saved_network_t *best = NULL;
    int8_t best_rssi = 0;
    for(uint32_t i = 0; i < saved_count; i++) {
        if(saved[i].retry_at > now)
            continue;
        int bss = find_bss(saved[i].ssid, saved[i].ssid_length, 0);
        if(bss >= 0 && (best == NULL || results[bss].rssi_dbm > best_rssi)) {
            best = &saved[i];
            best_rssi = results[bss].rssi_dbm;
        }
    }
    return best;
}

/* The next step, if there is one: see the top of the file */
static void update(void) {
    netctl_wifi_status_t st;
    mx_time_t now = netd_now();
    next_update = NETD_NEVER;
    if(kernel_status(&st) < 0)
        return;
    follow_join(&st.connect, now);

    if(st.scan.state == WIFI_SCAN_ACTIVE)
        return;                 /* its end is an event */
    if(pending_state == JOIN_WAITING) {
        int error = st.scan.state == WIFI_SCAN_COMPLETE ? join_pending() : -EIO;
        if(error < 0) {
            memset(&refused, 0, sizeof(refused));
            refused.state = WIFI_CONNECT_FAILED;
            refused.error = error;
            join_failed(now, 0);
        }
        notify_connect();
    }
    if(!auto_enabled || saved_count == 0 || pending_state != JOIN_NONE || joining(link_state))
        return;
    iface_t *f = iface_find((uint32_t) wireless_ifindex(), NULL);
    if(f == NULL || !(f->link.flags & IFF_UP))
        return;                 /* the link's event comes when it is up */
    if(now < auto_after) {
        next_update = auto_after;
        return;
    }

    saved_network_t *known;
    while(st.scan.state == WIFI_SCAN_COMPLETE && list_time > lost_at &&
          now - list_time < LIST_FRESH && (known = best_saved(now)) != NULL) {
        set_pending(known->ssid, known->ssid_length, known->passphrase,
                    known->passphrase_length, 0);
        auto_joined = 1;
        int error = join_pending();
        if(error == 0) {
            printf("netd: joining a saved Wi-Fi network\n");
            return;
        }
        fprintf(stderr, "netd: joining a saved Wi-Fi network failed: %s\n", strerror(-error));
        join_failed(now, 0);
    }
    if(now >= next_scan) {
        /* Refused (-EBUSY, not ready): the same pause, then again */
        (void) start_scan();
        next_scan = now + rescan;
        rescan = rescan * 2 < RESCAN_MAX ? rescan * 2 : RESCAN_MAX;
    }
    next_update = next_scan;
}

void wifi_kernel_events(uint32_t events) {
    uint32_t ifindex = (uint32_t) wireless_ifindex();
    if(ifindex == 0)
        return;
    if(events & (NETCTL_EV_WIFI_SCAN | NETCTL_EV_OVERFLOW))
        service_notify(NETD_EVENT_WIFI_SCAN, ifindex);
    if(events & (NETCTL_EV_WIFI_CONNECT | NETCTL_EV_OVERFLOW))
        service_notify(NETD_EVENT_WIFI_CONNECT | NETD_EVENT_INTERFACES, ifindex);
    update();
}

void wifi_wait_add(mx_time_t *deadline) {
    netd_deadline(deadline, next_update);
}

void wifi_timers(mx_time_t now) {
    if(next_update <= now)
        update();
}

void wifi_init(void) {
    load_saved();
    if(saved_count && wireless_ifindex())
        printf("netd: looking for %u saved Wi-Fi network(s)\n", saved_count);
    update();
}
