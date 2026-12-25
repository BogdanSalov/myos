/*
 * Wi-Fi management inside netd: networks grouped by SSID, join by SSID,
 * saved passphrases (/config/netd/wifi.cfg) and joining a saved network at
 * startup. The kernel driver keeps only one scan snapshot and one join; netd
 * reaches it through the kernel's control channel (NETCTL_WIFI_*) and learns
 * about scan and join progress from the kernel's events, not by polling.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include "netd.h"

#define WIFI_SAVED_MAX NETD_MAX_WIFI_SAVED
#define WIFI_SCAN_RESULTS_MAX 256U

typedef struct {
    uint8_t ssid_length;
    uint8_t ssid[WIFI_SCAN_MAX_SSID_LEN];
    uint8_t passphrase_length;
    char passphrase[WIFI_CONNECT_PASSPHRASE_MAX];
} saved_network_t;

static saved_network_t saved[WIFI_SAVED_MAX];
static uint32_t saved_count;

static uint8_t current_ssid[WIFI_SCAN_MAX_SSID_LEN];
static uint8_t current_ssid_length;

/* Passphrase to save once the pending join is connected. */
static saved_network_t pending;
static int pending_active, pending_save;

enum { AUTOJOIN_OFF, AUTOJOIN_SCANNING };
static int autojoin;

static wifi_scan_result_t results[WIFI_SCAN_RESULTS_MAX];

static void wipe(void *data, size_t size) {
    netd_wipe(data, size);
}

static int joining(uint32_t state) {
    return state >= WIFI_CONNECT_AUTHENTICATING && state <= WIFI_CONNECT_CONNECTED;
}

static int supported(uint8_t security) {
    return (security & WIFI_SECURITY_WPA2) &&
           !(security & (WIFI_SECURITY_WEP | WIFI_SECURITY_UNKNOWN));
}

static int valid_passphrase(const uint8_t *text, size_t length) {
    if(length < NETD_WIFI_PASSPHRASE_MIN || length > WIFI_CONNECT_PASSPHRASE_MAX)
        return 0;
    for(size_t i = 0; i < length; i++)
        if(text[i] < 32 || text[i] > 126)
            return 0;
    return 1;
}

static saved_network_t *find_saved(const uint8_t *ssid, size_t length) {
    for(uint32_t i = 0; i < saved_count; i++)
        if(saved[i].ssid_length == length && memcmp(saved[i].ssid, ssid, length) == 0)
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

static int kernel_status(netctl_wifi_status_t *status) {
    memset(status, 0, sizeof(*status));
    return kctl_call(NETCTL_WIFI_STATUS, 0, NULL, 0, status, sizeof(*status), NULL, NULL);
}

static int scan_status(wifi_scan_status_t *status) {
    netctl_wifi_status_t st;
    int e = kernel_status(&st);
    *status = st.scan;
    return e;
}

static int connect_status(wifi_connect_status_t *status) {
    netctl_wifi_status_t st;
    int e = kernel_status(&st);
    *status = st.connect;
    return e;
}

/* The BSS list of the latest scan, many per request: how many, or -errno */
static int load_results(uint32_t *total_out) {
    uint32_t have = 0, total = 0;
    do {
        netctl_wifi_results_t q = {have, NETCTL_WIFI_RESULTS_MAX};
        uint32_t count = 0;
        int e = kctl_call(NETCTL_WIFI_RESULTS, 0, &q, sizeof(q), results + have,
                          (uint32_t) ((WIFI_SCAN_RESULTS_MAX - have) * sizeof(results[0])),
                          &count, &total);
        if(e < 0)
            return e;
        if(count == 0)
            break;
        have += count;
    } while(have < total && have < WIFI_SCAN_RESULTS_MAX);
    if(total_out)
        *total_out = total;
    return (int) have;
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
    pending_active = pending_save = 0;
}

int wifi_state(uint32_t flags, netd_wifi_state_t *out) {
    memset(out, 0, sizeof(*out));
    netctl_wifi_status_t st;
    int error = kernel_status(&st);
    if(error < 0)
        return error;
    out->scan = st.scan;
    out->connect = st.connect;
    out->ifindex = (uint32_t) wireless_ifindex();
    out->autojoin = autojoin != AUTOJOIN_OFF;
    if(out->connect.state != WIFI_CONNECT_IDLE) {
        out->current_ssid_length = current_ssid_length;
        memcpy(out->current_ssid, current_ssid, current_ssid_length);
    }
    if(flags & NETD_WIFI_STATE_NO_LIST || out->scan.state != WIFI_SCAN_COMPLETE)
        return 0;

    int total = load_results(NULL);
    for(int i = 0; i < total; i++) {
        wifi_scan_result_t r = results[i];
        if(!r.valid || r.ssid_length == 0 || r.ssid_length > WIFI_SCAN_MAX_SSID_LEN)
            continue;
        netd_wifi_network_t *n = NULL;
        for(uint32_t j = 0; j < out->count; j++)
            if(out->networks[j].ssid_length == r.ssid_length &&
               memcmp(out->networks[j].ssid, r.ssid, r.ssid_length) == 0)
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
        int better = supported(r.security) > supported(n->security) ||
                     (supported(r.security) == supported(n->security) &&
                      r.rssi_dbm > n->rssi_dbm);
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
        if(joining(out->connect.state) && n->ssid_length == out->current_ssid_length &&
           memcmp(n->ssid, out->current_ssid, n->ssid_length) == 0)
            n->flags |= NETD_WIFI_NETWORK_CURRENT;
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

/* Strongest supported BSS with this SSID in the scan snapshot. */
static int find_bss(const uint8_t *ssid, size_t length, uint32_t *index,
                    wifi_scan_result_t *chosen) {
    wifi_scan_status_t scan;
    int error = scan_status(&scan);
    if(error < 0)
        return error;
    if(scan.state == WIFI_SCAN_ACTIVE)
        return -EBUSY;
    if(scan.state != WIFI_SCAN_COMPLETE)
        return -EAGAIN;
    int found = -1, unsupported = 0;
    int total = load_results(NULL);
    if(total < 0)
        return total;
    for(int i = 0; i < total; i++) {
        wifi_scan_result_t r = results[i];
        if(!r.valid || r.ssid_length != length || memcmp(r.ssid, ssid, length) != 0)
            continue;
        if(!supported(r.security)) {
            unsupported = 1;
            continue;
        }
        if(found < 0 || r.rssi_dbm > chosen->rssi_dbm) {
            found = i;
            *chosen = r;
        }
    }
    if(found < 0)
        return unsupported ? -EOPNOTSUPP : -ENOENT;
    *index = (uint32_t) found;
    return 0;
}

/* Leave the current network so the driver accepts a new join. */
static void leave_current(void) {
    wifi_connect_status_t status;
    if(connect_status(&status) == 0 && status.state != WIFI_CONNECT_IDLE)
        (void) kctl_call(NETCTL_WIFI_DISCONNECT, 0, NULL, 0, NULL, 0, NULL, NULL);
}

static int join(const uint8_t *ssid, size_t ssid_length,
                const char *passphrase, size_t pass_length, int save) {
    uint32_t index = 0;
    wifi_scan_result_t bss;
    int error = find_bss(ssid, ssid_length, &index, &bss);
    if(error < 0)
        return error;

    leave_current();
    wifi_connect_request_t request;
    memset(&request, 0, sizeof(request));
    request.index = index;
    request.passphrase_length = (uint8_t) pass_length;
    memcpy(request.passphrase, passphrase, pass_length);
    error = kctl_call(NETCTL_WIFI_CONNECT, 0, &request, sizeof(request), NULL, 0, NULL, NULL);
    wipe(&request, sizeof(request));
    /* The old lease belongs to the network that was left. */
    iface_link_changed((uint32_t) wireless_ifindex());
    drop_pending();
    if(error < 0)
        return error;

    set_current(ssid, ssid_length);
    pending.ssid_length = (uint8_t) ssid_length;
    memcpy(pending.ssid, ssid, ssid_length);
    pending.passphrase_length = (uint8_t) pass_length;
    memcpy(pending.passphrase, passphrase, pass_length);
    pending_active = 1;
    pending_save = save;
    return 0;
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
        if(known == NULL)
            return -EINVAL;
        passphrase = known->passphrase;
        pass_length = known->passphrase_length;
    } else if(!valid_passphrase(request->passphrase, pass_length)) {
        return -EINVAL;
    }
    autojoin = AUTOJOIN_OFF;
    return join(request->ssid, request->ssid_length, passphrase, pass_length,
                (request->flags & NETD_WIFI_JOIN_SAVE) != 0);
}

int wifi_forget(const netd_wifi_join_t *request) {
    saved_network_t *known = find_saved(request->ssid, request->ssid_length);
    if(request->ssid_length == 0 || known == NULL)
        return -ENOENT;
    uint32_t at = (uint32_t) (known - saved);
    memmove(&saved[at], &saved[at + 1], (saved_count - at - 1) * sizeof(saved[0]));
    saved_count--;
    wipe(&saved[saved_count], sizeof(saved[0]));
    if(pending_active && pending.ssid_length == request->ssid_length &&
       memcmp(pending.ssid, request->ssid, request->ssid_length) == 0)
        pending_save = 0;
    return store_saved() < 0 ? -EIO : 0;
}

/* Join by scan index (NETD_OP_WIFI_CONNECT_BSS): remember which SSID it is. */
int wifi_connect_bss(const wifi_connect_request_t *request) {
    if(request->passphrase_length > WIFI_CONNECT_PASSPHRASE_MAX)
        return -EINVAL;
    int total = load_results(NULL);
    int have = total > 0 && request->index < (uint32_t) total && results[request->index].valid;
    autojoin = AUTOJOIN_OFF;
    drop_pending();
    leave_current();
    int e = kctl_call(NETCTL_WIFI_CONNECT, 0, request, sizeof(*request), NULL, 0, NULL, NULL);
    if(e < 0)
        return e;
    iface_link_changed((uint32_t) wireless_ifindex());
    if(have)
        set_current(results[request->index].ssid, results[request->index].ssid_length);
    return 0;
}

int wifi_disconnect(void) {
    autojoin = AUTOJOIN_OFF;
    drop_pending();
    int e = kctl_call(NETCTL_WIFI_DISCONNECT, 0, NULL, 0, NULL, 0, NULL, NULL);
    if(e < 0)
        return e;
    iface_link_changed((uint32_t) wireless_ifindex());
    return 0;
}

int wifi_scan(const wifi_scan_request_t *request) {
    return kctl_call(NETCTL_WIFI_SCAN, 0, request, sizeof(*request), NULL, 0, NULL, NULL);
}

int wifi_results(uint32_t first, wifi_scan_result_t *out, uint32_t max, uint32_t *count,
                 uint32_t *total) {
    wifi_scan_status_t scan;
    int e = scan_status(&scan);
    if(e < 0)
        return e;
    if(scan.state != WIFI_SCAN_COMPLETE)
        return -EAGAIN;
    netctl_wifi_results_t q = {first, max < NETCTL_WIFI_RESULTS_MAX ? max : NETCTL_WIFI_RESULTS_MAX};
    return kctl_call(NETCTL_WIFI_RESULTS, 0, &q, sizeof(q), out,
                     (uint32_t) (q.max * sizeof(*out)), count, total);
}

int wifi_status(uint32_t ifindex, wifi_connect_status_t *out) {
    netctl_wifi_status_t st;
    memset(&st, 0, sizeof(st));
    int e = kctl_call(NETCTL_WIFI_STATUS, ifindex, NULL, 0, &st, sizeof(st), NULL, NULL);
    *out = st.connect;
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

static void autojoin_pick(void) {
    netd_wifi_state_t *state = &(netd_wifi_state_t){0};
    autojoin = AUTOJOIN_OFF;
    if(wifi_state(0, state) < 0)
        return;
    /* The list is sorted by signal: take the strongest saved network. */
    for(uint32_t i = 0; i < state->count; i++) {
        const netd_wifi_network_t *n = &state->networks[i];
        saved_network_t *known = find_saved(n->ssid, n->ssid_length);
        if(known == NULL || !(n->flags & NETD_WIFI_NETWORK_SUPPORTED))
            continue;
        int error = join(known->ssid, known->ssid_length, known->passphrase,
                         known->passphrase_length, 0);
        if(error < 0)
            fprintf(stderr, "netd: joining a saved Wi-Fi network failed: %s\n",
                    strerror(-error));
        return;
    }
}

/* Scan and join progress: from the kernel's events, and a slow look while
 * something is pending in case an event was merged away */
static void check_progress(void) {
    if(autojoin == AUTOJOIN_SCANNING) {
        wifi_scan_status_t scan;
        if(scan_status(&scan) < 0 || scan.state == WIFI_SCAN_FAILED ||
           scan.state == WIFI_SCAN_IDLE)
            autojoin = AUTOJOIN_OFF;
        else if(scan.state == WIFI_SCAN_COMPLETE)
            autojoin_pick();
    }
    if(pending_active) {
        wifi_connect_status_t status;
        if(connect_status(&status) < 0) {
            drop_pending();
        } else if(status.state == WIFI_CONNECT_CONNECTED) {
            if(pending_save)
                remember(&pending);
            drop_pending();
        } else if(!joining(status.state)) {
            drop_pending();
        }
    }
}

void wifi_kernel_events(uint32_t events) {
    uint32_t ifindex = (uint32_t) wireless_ifindex();
    if(events & NETCTL_EV_WIFI_SCAN)
        service_notify(NETD_EVENT_WIFI_SCAN, ifindex);
    if(events & NETCTL_EV_WIFI_CONNECT)
        service_notify(NETD_EVENT_WIFI_CONNECT | NETD_EVENT_INTERFACES, ifindex);
    if(events & (NETCTL_EV_WIFI_SCAN | NETCTL_EV_WIFI_CONNECT))
        check_progress();
}

mx_time_t wifi_deadline(void) {
    static mx_time_t next;
    if(autojoin == AUTOJOIN_OFF && !pending_active)
        return NETD_NEVER;
    mx_time_t now = netd_now();
    if(next <= now)
        next = now + MX_SEC(2);
    return next;
}

void wifi_timers(mx_time_t now) {
    if((autojoin != AUTOJOIN_OFF || pending_active) && wifi_deadline() <= now)
        check_progress();
}

void wifi_init(void) {
    load_saved();
    if(saved_count == 0 || wireless_ifindex() == 0)
        return;
    wifi_connect_status_t status;
    if(connect_status(&status) < 0 || status.state != WIFI_CONNECT_IDLE)
        return;
    /* Passive scan of every allowed channel, as "wifi scan" does. */
    wifi_scan_request_t request;
    memset(&request, 0, sizeof(request));
    request.passive = 1;
    int error = wifi_scan(&request);
    if(error == 0 || error == -EBUSY) {
        autojoin = AUTOJOIN_SCANNING;
        printf("netd: looking for %u saved Wi-Fi network(s)\n", saved_count);
    }
}
