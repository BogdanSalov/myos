/*
 * Wi-Fi management inside netd: networks grouped by SSID, join by SSID,
 * saved passphrases (/config/net/wifi.cfg) and joining a saved network at
 * startup. The kernel driver keeps only one scan snapshot and one join.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <libsys.h>
#include <net/netd.h>

#define WIFI_CFG "/config/net/wifi.cfg"
#define WIFI_SAVED_MAX 16U
#define WIFI_SCAN_RESULTS_MAX 256U
#define WIFI_IFNAME "wlan0"

int netd_dhcp_link_changed(const char *ifname);

typedef struct {
    uint8_t ssid_length;
    uint8_t ssid[WIFI_SCAN_MAX_SSID_LEN];
    uint8_t passphrase_length;
    char passphrase[WIFI_CONNECT_PASSPHRASE_MAX];
} saved_network_t;

static int ctl = -1;
static saved_network_t saved[WIFI_SAVED_MAX];
static uint32_t saved_count;

static uint8_t current_ssid[WIFI_SCAN_MAX_SSID_LEN];
static uint8_t current_ssid_length;

/* Passphrase to save once the pending join is connected. */
static saved_network_t pending;
static int pending_active, pending_save;

enum { AUTOJOIN_OFF, AUTOJOIN_SCANNING };
static int autojoin;

static void wipe(void *data, size_t size) {
    volatile uint8_t *p = data;
    while(size--)
        *p++ = 0;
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
    int fd = open(WIFI_CFG, O_RDONLY, 0);
    if(fd < 0)
        return;
    long n = read(fd, buffer, sizeof(buffer) - 1);
    close(fd);
    if(n <= 0)
        return;
    buffer[n] = 0;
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
    int result = -1;
    int fd = open(WIFI_CFG, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if(fd >= 0) {
        size_t done = 0;
        while(done < used) {
            long n = write(fd, buffer + done, (long) (used - done));
            if(n <= 0)
                break;
            done += (size_t) n;
        }
        result = done == used ? 0 : -1;
        close(fd);
    }
    if(result < 0)
        fprintf(stderr, "netd: cannot write %s: %s\n", WIFI_CFG, strerror(errno));
    wipe(buffer, sizeof(buffer));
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

static int scan_status(wifi_scan_status_t *status) {
    memset(status, 0, sizeof(*status));
    return ioctl(ctl, SIOCGWIFISTATUS, status) < 0 ? -errno : 0;
}

static int connect_status(wifi_connect_status_t *status) {
    memset(status, 0, sizeof(*status));
    return ioctl(ctl, SIOCGWIFICONNECT, status) < 0 ? -errno : 0;
}

static int scan_result(uint32_t index, wifi_scan_result_t *result) {
    memset(result, 0, sizeof(*result));
    result->index = index;
    return ioctl(ctl, SIOCGWIFISCANRESULT, result) < 0 ? -errno : 0;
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

int netd_wifi_state(uint32_t flags, netd_wifi_state_t *out) {
    memset(out, 0, sizeof(*out));
    int error = scan_status(&out->scan);
    if(error < 0)
        return error;
    (void) connect_status(&out->connect);
    out->autojoin = autojoin != AUTOJOIN_OFF;
    if(out->connect.state != WIFI_CONNECT_IDLE) {
        out->current_ssid_length = current_ssid_length;
        memcpy(out->current_ssid, current_ssid, current_ssid_length);
    }
    if(flags & NETD_WIFI_STATE_NO_LIST || out->scan.state != WIFI_SCAN_COMPLETE)
        return 0;

    uint32_t total = out->scan.result_count;
    if(total > WIFI_SCAN_RESULTS_MAX)
        total = WIFI_SCAN_RESULTS_MAX;
    for(uint32_t i = 0; i < total; i++) {
        wifi_scan_result_t r;
        if(scan_result(i, &r) < 0 || !r.valid || r.ssid_length == 0 ||
           r.ssid_length > WIFI_SCAN_MAX_SSID_LEN)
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
    uint32_t total = scan.result_count < WIFI_SCAN_RESULTS_MAX ?
                     scan.result_count : WIFI_SCAN_RESULTS_MAX;
    for(uint32_t i = 0; i < total; i++) {
        wifi_scan_result_t r;
        if(scan_result(i, &r) < 0 || !r.valid || r.ssid_length != length ||
           memcmp(r.ssid, ssid, length) != 0)
            continue;
        if(!supported(r.security)) {
            unsupported = 1;
            continue;
        }
        if(found < 0 || r.rssi_dbm > chosen->rssi_dbm) {
            found = (int) i;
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
        (void) ioctl(ctl, SIOCWIFIDISCONNECT, NULL);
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
    error = ioctl(ctl, SIOCWIFICONNECT, &request) < 0 ? -errno : 0;
    wipe(&request, sizeof(request));
    /* The old lease belongs to the network that was left. */
    (void) netd_dhcp_link_changed(WIFI_IFNAME);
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

int netd_wifi_join(const netd_wifi_join_t *request) {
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

int netd_wifi_forget(const netd_wifi_join_t *request) {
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

/* Join by scan index (NETD_OP_WIFI_CONNECT): remember which SSID it is. */
int netd_wifi_connect_index(const wifi_connect_request_t *request) {
    wifi_scan_result_t bss;
    int have = scan_result(request->index, &bss) == 0 && bss.valid;
    autojoin = AUTOJOIN_OFF;
    drop_pending();
    if(ioctl(ctl, SIOCWIFICONNECT, (void *) request) < 0)
        return -errno;
    (void) netd_dhcp_link_changed(WIFI_IFNAME);
    if(have)
        set_current(bss.ssid, bss.ssid_length);
    return 0;
}

int netd_wifi_disconnect(void) {
    autojoin = AUTOJOIN_OFF;
    drop_pending();
    if(ioctl(ctl, SIOCWIFIDISCONNECT, NULL) < 0)
        return -errno;
    (void) netd_dhcp_link_changed(WIFI_IFNAME);
    return 0;
}

static void autojoin_pick(void) {
    netd_wifi_state_t *state = &(netd_wifi_state_t){0};
    autojoin = AUTOJOIN_OFF;
    if(netd_wifi_state(0, state) < 0)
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

mx_duration_t netd_wifi_tick(void) {
    if(autojoin == AUTOJOIN_SCANNING) {
        wifi_scan_status_t scan;
        if(scan_status(&scan) < 0 || scan.state == WIFI_SCAN_FAILED ||
           scan.state == WIFI_SCAN_IDLE)
            autojoin = AUTOJOIN_OFF;
        else if(scan.state == WIFI_SCAN_COMPLETE)
            autojoin_pick();
        else
            return MX_MSEC(500);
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
        } else {
            return MX_MSEC(500);
        }
    }
    return MX_TIME_INFINITE;
}

void netd_wifi_init(int control_socket) {
    ctl = control_socket;
    load_saved();
    if(saved_count == 0)
        return;
    wifi_connect_status_t status;
    if(connect_status(&status) < 0 || status.state != WIFI_CONNECT_IDLE)
        return;
    /* Passive scan of every allowed channel, as "wifi scan" does. */
    wifi_scan_request_t request;
    memset(&request, 0, sizeof(request));
    request.passive = 1;
    int error = ioctl(ctl, SIOCWIFISCAN, &request) < 0 ? -errno : 0;
    if(error == 0 || error == -EBUSY) {
        autojoin = AUTOJOIN_SCANNING;
        printf("netd: looking for %u saved Wi-Fi network(s)\n", saved_count);
    }
}
