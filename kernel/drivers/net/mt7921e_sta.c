/*
 * The station of the MT7921: joining (open, WPA2, WPA3), the key handshakes,
 * Block Ack, protected management frames, channel switches, the end of a link,
 * and its data path. Interface and locking: mt7921e_sta.h. What needs no state
 * of the driver is beside it, with tests: assoc (frames), rsn and sae (WPA3),
 * wpa2 (handshakes), phy (generations), ba (aggregation), link (supervision).
 */
#include <types.h>
#include <kmsg.h>
#include <arch/x86_64/clock.h>
#include <crypto/blake2s.h>
#include <drivers/random.h>
#include <drivers/net/mt7921e_sta.h>
#include <drivers/net/mt7921e_assoc.h>
#include <drivers/net/mt7921e_ba.h>
#include <drivers/net/mt7921e_ccmp.h>
#include <drivers/net/mt7921e_link.h>
#include <drivers/net/mt7921e_mcu_sta.h>
#include <drivers/net/mt7921e_net.h>
#include <drivers/net/mt7921e_regdom.h>
#include <drivers/net/mt7921e_resources.h>
#include <drivers/net/mt7921e_sae.h>
#include <drivers/net/mt7921e_tx.h>
#include <drivers/net/mt7921e_wpa2.h>
#include <net/ethernet.h>
#include <net/netbuf.h>
#include <shared/errno.h>
#include <shared/net/netctl.h>
#include <shared/string.h>

#define MCU_TIMEOUT_MS 1500U
#define MS 1000000ULL

/* An access point can need a second for the calculations of SAE. */
#define JOIN_RETRY_NS      (1000U * MS)
#define JOIN_TRIES         4U
#define JOIN_COMEBACKS     3U
#define HANDSHAKE_NS       (15000U * MS)

#define SA_QUERY_RETRY_NS  (200U * MS)
#define SA_QUERY_NS        (1000U * MS)
#define BA_RESPONSE_NS     (1000U * MS)
#define BA_TRIES           3U
/* Of a gap in an A-MPDU: background, best effort; video, voice. */
#define REORDER_NS         (100U * MS)
#define REORDER_FAST_NS    (40U * MS)

#define HELD_MAX 256U

#define CAPABILITY_PRIVACY 0x0010U
#define REASON_CLASS2 6U
#define REASON_CLASS3 7U

enum { CATEGORY_SPECTRUM = 0, CATEGORY_BLOCK_ACK = 3, CATEGORY_PUBLIC = 4, CATEGORY_SA_QUERY = 8 };
enum { PHASE_OPEN, PHASE_COMMIT, PHASE_CONFIRM };                   /* of the authentication */
enum { KEYS_NONE, KEYS_WAIT_M1, KEYS_WAIT_M3, KEYS_WAIT_PORT, KEYS_READY };
enum { BA_OFF, BA_ASKED, BA_ON, BA_REFUSED };

typedef struct {
    uint8_t state, tries, token;
    uint64_t deadline;
} block_ack_t;

static struct {
    uint32_t state;                     /* WIFI_CONNECT_* */
    mt7921e_scan_result_t bss;
    mt7921e_phy_limits_t limits;
    uint8_t open_network;
    mt7921e_rsn_t rsn;
    mt7921e_resource_handle_t resources;
    mt7921e_mcu_bss_config_t bss_config;
    mt7921e_mcu_station_config_t station;
    uint8_t station_created;            /* the firmware has the record of the AP */
    uint16_t sequence;                  /* of everything but QoS data */

    /* Until the association: the frame that waits for an answer. */
    uint8_t phase, tries, comebacks;
    uint8_t known;                      /* the AP has authenticated us */
    uint16_t request_length;
    uint8_t request[MT7921E_ASSOC_REQUEST_MAX];
    uint64_t retry_at;
    mt7921e_sae_t sae;
    uint16_t send_confirm;

    uint8_t keys;                       /* KEYS_* */
    uint8_t has_replay;
    uint64_t replay;
    uint64_t deadline;                  /* of the handshake */
    uint8_t pmk[32], anonce[32], snonce[32];
    uint8_t ptk[MT7921E_WPA2_PTK_SIZE]; /* KCK, KEK, TK; TK only until it is installed */
    uint8_t gtk_id, gtk_valid;          /* gtk_valid: a bit for each key id */
    uint8_t gtk[4][16];
    mt7921e_ccmp_pn_state_t pairwise_pn, group_pn[4];
    uint64_t management_pn;
    mt7921e_igtk_t igtk;

    mt7921e_link_t link;
    mt7921e_phy_info_t beacon;          /* the last one, when beacon_new */
    uint8_t beacon_new;
    uint8_t switch_channel, quiet;      /* quiet: nothing is sent until then */
    uint64_t switch_at;
    uint8_t querying;
    uint16_t query_id;
    uint64_t query_retry, query_deadline;

    block_ack_t ba[MT7921E_BA_TIDS];    /* agreements for what we send */
    uint8_t ba_token;
    mt7921e_reorder_t reorder[MT7921E_BA_TIDS];
} sta;

mutex_t mt7921e_control = MUTEX_INIT;

static netdev_t *sta_dev;
static mt7921e_mcu_capabilities_t sta_caps;
static mt7921e_sta_settings_t sta_settings;

static spinlock_t status_lock = SPINLOCK_INIT("mt7921e status");
static wifi_connect_status_t sta_status;

/* What a sender needs, so that it doesn't wait for the control path. */
static struct {
    spinlock_t lock;
    uint8_t open;                       /* data may pass */
    uint8_t hold;                       /* frames wait in held for a moment */
    uint8_t protect, qos;
    uint8_t acm;                        /* access categories with admission control: BE, BK, VI, VO */
    uint8_t ba_wanted;                  /* a bit for each TID that has data */
    uint8_t bssid[6];
    mt7921e_tx_info_t info;
    /* The hardware counts the QoS data of each TID from 0 on, like this. */
    uint16_t sequence[8], plain_sequence;
    netbuf_queue_t held;
} tx = { .lock = SPINLOCK_INIT("mt7921e sender") };

static uint16_t sta_le16(const uint8_t *p) {
    return (uint16_t) (p[0] | (uint16_t) p[1] << 8);
}

void mt7921e_sta_init(netdev_t *dev, const mt7921e_mcu_capabilities_t *capabilities,
                      const mt7921e_sta_settings_t *settings) {
    sta_dev = dev;
    sta_caps = *capabilities;
    sta_settings = *settings;
}

/* ------------------------------------------------------------------------- */
/* Status                                                                    */
/* ------------------------------------------------------------------------- */

void mt7921e_sta_status(wifi_connect_status_t *status) {
    uint64_t flags = spin_lock_irqsave(&status_lock);
    *status = sta_status;
    spin_unlock_irqrestore(&status_lock, flags);
}

static void set_state(uint32_t state, int error, uint32_t failed_stage) {
    wifi_connect_status_t status = { .state = state, .error = error, .failed_stage = (uint16_t) failed_stage };
    if(state != WIFI_CONNECT_IDLE) {
        memcpy(status.bssid, sta.bss.bssid, sizeof(status.bssid));
        status.band = sta.bss.band;
        status.channel = sta.bss.channel;
        status.security = sta.open_network ? 0U :
                          sta.rsn.akm == MT7921E_AKM_SAE ? WIFI_SECURITY_WPA3 : WIFI_SECURITY_WPA2;
        status.generation = mt7921e_phy_generation(&sta.station.phy);
        status.width_mhz = (uint8_t) (20U << sta.bss_config.channel_width);
    }
    sta.state = state;
    uint64_t flags = spin_lock_irqsave(&status_lock);
    sta_status = status;
    spin_unlock_irqrestore(&status_lock, flags);
    netdev_event_post(sta_dev, NETCTL_EV_WIFI_CONNECT);
}

/* ------------------------------------------------------------------------- */
/* Sending                                                                   */
/* ------------------------------------------------------------------------- */

static uint16_t next_sequence(void) {
    uint16_t sequence = sta.sequence;
    sta.sequence = (sequence + 1U) & 0x0fffU;
    return sequence;
}

/* Management frames and EAPOL. */
static int send_frame(const uint8_t *frame, size_t length) {
    const mt7921e_tx_info_t info = {
        .wlan_index = sta.station_created ? sta.resources.station_wlan_index :
                                            sta.resources.interface_wlan_index,
        .own_mac_index = sta.resources.omac_index,
        .wmm = sta.bss_config.wmm_index,
        /* 1 Mbit/s CCK on 2.4 GHz, 6 Mbit/s OFDM on 5 GHz. */
        .fixed_rate = sta.bss.band == 2U ? (1U << 6) | 11U : 0U,
    };
    uint8_t txd[MT7921E_TXD_SIZE];
    if(mt7921e_txwi_build(txd, frame, length, &info) < 0)
        return -1;
    return mt7921e_dma_data_tx_submit(txd, sizeof(txd), frame, length);
}

static int management_protected(void) {
    return sta.rsn.pmf && sta.keys >= KEYS_WAIT_PORT;
}

static int send_action(const uint8_t *body, size_t length) {
    uint8_t frame[64];
    int size = mt7921e_action_build(frame, sizeof(frame), sta_caps.mac_address, sta.bss.bssid,
                                    next_sequence(), management_protected(), body, length);
    return size < 0 ? -1 : send_frame(frame, (size_t) size);
}

/* The TID of a packet: the class of its IP header, like in Linux. */
static uint8_t packet_tid(const uint8_t *ethernet, size_t length) {
    static const uint8_t category[8] = { 0, 1, 1, 0, 2, 2, 3, 3 };
    uint16_t type = (uint16_t) ((uint16_t) ethernet[12] << 8 | ethernet[13]);
    uint8_t tid = 0;
    if(type == ETH_P_IP && length >= ETH_HLEN + 20U)
        tid = ethernet[ETH_HLEN + 1U] >> 5;
    else if(type == 0x86ddU && length >= ETH_HLEN + 40U)
        tid = (ethernet[ETH_HLEN] & 15U) >> 1;
    return tx.acm & (1U << category[tid]) ? 0U : tid;
}

/* With the lock of tx. */
static int transmit(const netbuf_t *nb) {
    uint8_t frame[MT7921E_NET_80211_HEADER_SIZE + MT7921E_NET_SNAP_SIZE + 1500U];
    uint8_t txd[MT7921E_TXD_SIZE];
    size_t length = 0;
    uint8_t tid = tx.qos ? packet_tid(nb->data, nb->len) : 0U;
    uint16_t *sequence = tx.qos ? &tx.sequence[tid] : &tx.plain_sequence;
    if(mt7921e_net_ethernet_to_mpdu(nb->data, nb->len, tx.bssid, sta_caps.mac_address, tx.qos, tid,
                                    *sequence, tx.protect, frame, sizeof(frame), &length) < 0 ||
       mt7921e_txwi_build(txd, frame, length, &tx.info) < 0 ||
       mt7921e_dma_data_tx_submit(txd, sizeof(txd), frame, length) < 0)
        return -1;
    *sequence = (*sequence + 1U) & 0x0fffU;
    /* Voice is never aggregated: it would only wait. */
    if(tx.qos && tid < 6U)
        tx.ba_wanted |= (uint8_t) (1U << tid);
    return 0;
}

int mt7921e_sta_xmit(netbuf_t *nb) {
    int result = -1;
    if(nb->len >= ETH_HLEN && nb->len <= ETH_HLEN + sta_dev->mtu) {
        uint64_t flags = spin_lock_irqsave(&tx.lock);
        if(tx.open && tx.hold && tx.held.count < HELD_MAX) {
            nbq_push(&tx.held, nb);
            nb = NULL;
            result = 0;
        } else if(tx.open && !tx.hold) {
            result = transmit(nb);
        }
        spin_unlock_irqrestore(&tx.lock, flags);
    }
    if(nb)
        netbuf_free(nb);
    return result;
}

static void hold_data(int hold) {
    netbuf_queue_t done = NETBUF_QUEUE_INIT;
    uint64_t flags = spin_lock_irqsave(&tx.lock);
    tx.hold = (uint8_t) hold;
    netbuf_t *nb;
    while(!hold && (nb = nbq_pop(&tx.held))) {
        transmit(nb);
        nbq_push(&done, nb);
    }
    spin_unlock_irqrestore(&tx.lock, flags);
    nbq_purge(&done);
}

int mt7921e_sta_port_open(void) {
    return __atomic_load_n(&tx.open, __ATOMIC_RELAXED);
}

static void open_port(void) {
    uint64_t flags = spin_lock_irqsave(&tx.lock);
    tx.protect = !sta.open_network;
    tx.qos = sta.station.qos;
    memcpy(tx.bssid, sta.bss.bssid, sizeof(tx.bssid));
    tx.info = (mt7921e_tx_info_t) {
        .wlan_index = sta.resources.station_wlan_index,
        .own_mac_index = sta.resources.omac_index,
        .wmm = sta.bss_config.wmm_index,
        .open_network = sta.open_network,
    };
    tx.hold = 0;
    tx.ba_wanted = 0;
    memset(tx.sequence, 0, sizeof(tx.sequence));
    tx.plain_sequence = 0;
    tx.open = 1;
    spin_unlock_irqrestore(&tx.lock, flags);
}

static void close_port(void) {
    netbuf_queue_t held;
    uint64_t flags = spin_lock_irqsave(&tx.lock);
    tx.open = tx.hold = 0;
    held = tx.held;
    tx.held = (netbuf_queue_t) NETBUF_QUEUE_INIT;
    spin_unlock_irqrestore(&tx.lock, flags);
    nbq_purge(&held);
}

/* ------------------------------------------------------------------------- */
/* Received management frames wait for the worker: they can come in the      */
/* middle of a command, and most answers need commands                       */
/* ------------------------------------------------------------------------- */

#define FRAME_QUEUE 8U
#define FRAME_MAX   1024U

typedef struct {
    uint16_t length;
    mt7921e_dma_rx_security_t security;
    uint8_t data[FRAME_MAX];
} received_t;

static received_t received[FRAME_QUEUE];
static unsigned received_head, received_count;

void mt7921e_sta_management(const uint8_t *frame, size_t length,
                            const mt7921e_dma_rx_security_t *security) {
    if(sta.state == WIFI_CONNECT_IDLE || sta.state == WIFI_CONNECT_FAILED ||
       memcmp(frame + 10, sta.bss.bssid, 6) || memcmp(frame + 16, sta.bss.bssid, 6))
        return;
    uint8_t subtype = frame[0] >> 4;
    int beacon = subtype == 8U || subtype == 5U;
    if(sta.state == WIFI_CONNECT_CONNECTED)
        mt7921e_link_heard(&sta.link, clock_ns(), beacon);
    if(beacon) {
        if(sta.state == WIFI_CONNECT_CONNECTED && length > 36U) {
            memset(&sta.beacon, 0, sizeof(sta.beacon));
            sta.beacon_new = mt7921e_phy_parse_all(&sta.beacon, frame + 36, length - 36U) == 0;
        }
        return;
    }
    if(length > FRAME_MAX || received_count == FRAME_QUEUE ||
       /* An access point that shuts down may tell everybody. */
       (!(frame[4] & 1U) && memcmp(frame + 4, sta_caps.mac_address, 6)))
        return;
    received_t *entry = &received[(received_head + received_count++) % FRAME_QUEUE];
    entry->length = (uint16_t) length;
    memset(&entry->security, 0, sizeof(entry->security));
    if(security)
        entry->security = *security;
    memcpy(entry->data, frame, length);
}

/* ------------------------------------------------------------------------- */
/* The end of an association                                                 */
/* ------------------------------------------------------------------------- */

static void forget_keys(void) {
    memzero_explicit(&sta.sae, sizeof(sta.sae));
    memzero_explicit(sta.pmk, sizeof(sta.pmk));
    memzero_explicit(sta.ptk, sizeof(sta.ptk));
    memzero_explicit(sta.gtk, sizeof(sta.gtk));
    memzero_explicit(&sta.igtk, sizeof(sta.igtk));
    memzero_explicit(sta.snonce, sizeof(sta.snonce));
}

/* leave: the access point is still there and learns that we go. */
static void finish(uint32_t state, int error, int leave) {
    uint32_t stage = sta.state;
    close_port();
    if(leave && sta.known) {
        uint8_t frame[MT7921E_DEAUTH_SIZE];
        int length = mt7921e_deauth_build(frame, sizeof(frame), sta_caps.mac_address, sta.bss.bssid,
                                          next_sequence(), MT7921E_REASON_LEAVING);
        if(length > 0) {
            if(management_protected())
                frame[1] |= 0x40U;
            /* The key is gone with the station record: first let it be sent. */
            if(send_frame(frame, (size_t) length) == 0)
                mdelay(5);
        }
    }
    for(unsigned tid = 0; tid < MT7921E_BA_TIDS; tid++)
        mt7921e_reorder_stop(&sta.reorder[tid]);
    forget_keys();
    mt7921e_wpa2_rx_queue_clear();
    received_count = 0;
    if(sta.station_created) {
        sta.station.connection_state = MT7921E_MCU_CONN_STATE_DISCONNECT;
        sta.station.association_id = 0U;
        sta.station.newly_created = 0U;
        (void) mt7921e_mcu_update_station(&sta.station, MCU_TIMEOUT_MS);
        sta.station_created = 0;
    }
    if(sta.resources.generation) {
        sta.bss_config.connection_state = MT7921E_MCU_BSS_STATE_DISCONNECTED;
        (void) mt7921e_mcu_configure_bss(&sta.bss_config, MCU_TIMEOUT_MS);
        (void) mt7921e_resources_release(&sta.resources);
        sta.resources.generation = 0;
    }
    sta.keys = KEYS_NONE;
    sta.known = 0;
    set_state(state, error, state == WIFI_CONNECT_FAILED ? stage : 0U);
}

static void fail(int error) {
    finish(WIFI_CONNECT_FAILED, error, 1);
}

int mt7921e_sta_disconnect(void) {
    mutex_lock(&mt7921e_control);
    if(sta.state != WIFI_CONNECT_IDLE && sta.state != WIFI_CONNECT_FAILED)
        finish(WIFI_CONNECT_IDLE, 0, 1);
    else if(sta_status.state != WIFI_CONNECT_IDLE)
        set_state(WIFI_CONNECT_IDLE, 0, 0);
    mutex_unlock(&mt7921e_control);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Authentication                                                            */
/* ------------------------------------------------------------------------- */

/* Sends sta.request and repeats it until something answers. */
static void send_request(uint64_t now) {
    sta.retry_at = now + JOIN_RETRY_NS;
    sta.tries = 1;
    (void) send_frame(sta.request, sta.request_length);
}

static int send_authentication(const mt7921e_auth_t *auth, uint64_t now) {
    int length = mt7921e_auth_build(sta.request, sizeof(sta.request), sta_caps.mac_address,
                                    sta.bss.bssid, next_sequence(), auth);
    if(length < 0)
        return -1;
    sta.request_length = (uint16_t) length;
    send_request(now);
    return 0;
}

static int send_commit(const uint8_t *token, size_t token_length, uint64_t now) {
    uint8_t body[MT7921E_SAE_COMMIT_SIZE + MT7921E_SAE_TOKEN_MAX + 3U];
    int length = mt7921e_sae_build_commit(&sta.sae, token, token_length, body, sizeof(body));
    if(length < 0)
        return -1;
    const mt7921e_auth_t auth = { MT7921E_AUTH_SAE, 1U,
        sta.sae.h2e ? MT7921E_STATUS_SAE_H2E : MT7921E_STATUS_OK, body, (size_t) length };
    sta.phase = PHASE_COMMIT;
    return send_authentication(&auth, now);
}

static int send_confirm(uint64_t now) {
    uint8_t body[MT7921E_SAE_CONFIRM_SIZE];
    int length = mt7921e_sae_build_confirm(&sta.sae, ++sta.send_confirm, body);
    if(length < 0)
        return -1;
    const mt7921e_auth_t auth = { MT7921E_AUTH_SAE, 2U, MT7921E_STATUS_OK, body, (size_t) length };
    sta.phase = PHASE_CONFIRM;
    return send_authentication(&auth, now);
}

/* Our half of the SAE exchange. Takes some milliseconds. */
static int start_sae(const wifi_connect_request_t *request) {
    uint8_t rand[P256_SIZE], mask[P256_SIZE];
    int result = mt7921e_sae_init(&sta.sae, sta_caps.mac_address, sta.bss.bssid,
                                  sta.bss.ssid, sta.bss.ssid_length,
                                  request->passphrase, request->passphrase_length, sta.rsn.h2e);
    for(int tries = 0; result == 0 && tries < 8; tries++) {
        get_random_bytes(rand, sizeof(rand));
        get_random_bytes(mask, sizeof(mask));
        if(mt7921e_sae_commit(&sta.sae, rand, mask) == 0)
            break;
        if(tries == 7)
            result = -1;
    }
    memzero_explicit(rand, sizeof(rand));
    memzero_explicit(mask, sizeof(mask));
    return result;
}

static mt7921e_mcu_channel_t current_channel(void) {
    int flags = mt7921e_reg_channel(sta_settings.country, sta_caps.band_5ghz,
                                    (mt7921e_scan_channel_t) { sta.bss.band, sta.bss.channel });
    return (mt7921e_mcu_channel_t) {
        .band = sta.bss.band, .channel = sta.bss_config.primary_channel,
        .center = sta.bss_config.center_channel, .width = sta.bss_config.channel_width,
        .spatial_streams = sta_caps.spatial_streams,
        .listen_only = flags > 0 && (flags & (MT7921E_CHAN_NO_IR | MT7921E_CHAN_RADAR)),
    };
}

static void set_limits(void) {
    sta.limits = (mt7921e_phy_limits_t) {
        .generation = sta_settings.generation,
        .ht = sta_caps.ht && sta.bss.qos, .vht = sta_caps.vht, .he = sta_caps.he,
        .max_width = sta_caps.max_bandwidth > MT7921E_WIDTH_80 ? MT7921E_WIDTH_80 : sta_caps.max_bandwidth,
        .streams = sta_caps.spatial_streams,
        .tx_ldpc = sta_caps.tx_ldpc, .rx_ldpc = sta_caps.rx_ldpc,
        .tx_stbc = sta_caps.tx_stbc, .rx_stbc = sta_caps.rx_stbc,
    };
}

static void set_bss_config(void) {
    sta.bss_config = (mt7921e_mcu_bss_config_t) {
        .bss_index = sta.resources.bss_index,
        .omac_index = sta.resources.omac_index,
        .hardware_bss_index = sta.resources.bss_index,
        .wmm_index = sta.resources.bss_index % MT7921E_RESOURCE_BSS_SPACE,
        .active = 1U,
        .connection_state = MT7921E_MCU_BSS_STATE_CONNECTED,
        .dtim_period = sta.bss.dtim_period ? sta.bss.dtim_period : 1U,
        /* Before the association only the rates of 802.11a/b/g, in 20 MHz. */
        .phy_mode = sta.bss.band == 1U ? 0x06U : 0x01U,
        .channel_band = sta.bss.band,
        .primary_channel = sta.bss.channel,
        .center_channel = sta.bss.channel,
        .spatial_streams = sta_caps.spatial_streams,
        .wlan_index = sta.resources.interface_wlan_index,
        .beacon_interval = sta.bss.beacon_interval,
    };
    memcpy(sta.bss_config.bssid, sta.bss.bssid, sizeof(sta.bss_config.bssid));
}

/* Can this network be joined, with this password? */
static int check_request(const wifi_connect_request_t *request) {
    const mt7921e_scan_result_t *bss = &sta.bss;
    if(!bss->valid || bss->ssid_length == 0U || bss->ssid_length > MT7921E_SCAN_MAX_SSID_LEN ||
       bss->supported_rates_length == 0U || bss->beacon_interval == 0U ||
       (bss->band != 1U && bss->band != 2U))
        return -EOPNOTSUPP;
    sta.open_network = bss->security == 0U && !(bss->capability & CAPABILITY_PRIVACY);
    if(sta.open_network)
        return request->passphrase_length ? -EINVAL : 0;
    if(mt7921e_rsn_choose(&sta.rsn, &bss->rsn, sta_settings.wpa3) < 0)
        return -EOPNOTSUPP;
    /* A password of WPA3 may be shorter. */
    if(request->passphrase_length < (sta.rsn.akm == MT7921E_AKM_SAE ? 1U : MT7921E_WPA2_PASSPHRASE_MIN))
        return -EINVAL;
    return random_ready() ? 0 : -EAGAIN;
}

static int start_join(const wifi_connect_request_t *request) {
    mt7921e_scan_status_t scan = mt7921e_scan_status();
    if(scan == MT7921E_SCAN_ACTIVE ||
       (sta.state != WIFI_CONNECT_IDLE && sta.state != WIFI_CONNECT_FAILED))
        return -EBUSY;
    if(scan != MT7921E_SCAN_COMPLETE)
        return -EAGAIN;
    memset(&sta, 0, sizeof(sta));
    if(mt7921e_scan_result_get(request->index, &sta.bss) < 0)
        return -ENOENT;
    int result = check_request(request);
    if(result < 0)
        return result;
    if(!mt7921e_reg_can_connect(sta_settings.country, sta_caps.band_5ghz,
                                (mt7921e_scan_channel_t) { sta.bss.band, sta.bss.channel }))
        return -EACCES;
    if(!sta.open_network &&
       (sta.rsn.akm == MT7921E_AKM_SAE ? start_sae(request) :
        mt7921e_wpa2_derive_pmk(request->passphrase, request->passphrase_length,
                                sta.bss.ssid, sta.bss.ssid_length, sta.pmk)) < 0)
        return -EINVAL;

    if(mt7921e_resources_allocate(&sta.resources) < 0) {
        sta.resources.generation = 0;
        return -EBUSY;
    }
    set_limits();
    set_bss_config();
    received_count = 0;
    mt7921e_wpa2_rx_queue_clear();
    set_state(WIFI_CONNECT_AUTHENTICATING, 0, 0);
    mt7921e_mcu_channel_t channel = current_channel();
    const mt7921e_auth_t open = { .algorithm = MT7921E_AUTH_OPEN, .transaction = 1U };
    uint64_t now = clock_ns();
    if(mt7921e_mcu_set_channel(&channel, MCU_TIMEOUT_MS) < 0 ||
       mt7921e_mcu_configure_bss(&sta.bss_config, MCU_TIMEOUT_MS) < 0 ||
       (sta.rsn.akm == MT7921E_AKM_SAE ? send_commit(NULL, 0, now) : send_authentication(&open, now)) < 0) {
        fail(-EIO);
        return -EIO;
    }
    return 0;
}

int mt7921e_sta_connect(const wifi_connect_request_t *request) {
    if(request->passphrase_length > MT7921E_WPA2_PASSPHRASE_MAX)
        return -EINVAL;
    mutex_lock(&mt7921e_control);
    int result = start_join(request);
    if(result < 0)
        forget_keys();
    mutex_unlock(&mt7921e_control);
    return result;
}

/* ------------------------------------------------------------------------- */
/* Association                                                               */
/* ------------------------------------------------------------------------- */

static int send_association(uint64_t now) {
    uint8_t phy[96], channels[MT7921E_SCAN_MAX_CHANNELS];
    size_t channel_count = 0;
    int phy_length = mt7921e_phy_build(phy, sizeof(phy), &sta.bss.phy, &sta.limits, sta.bss.band);
    if(phy_length < 0)
        return -1;
    if(sta.bss.band == 2U) {
        mt7921e_reg_channel_t domain[MT7921E_SCAN_MAX_CHANNELS];
        size_t count = mt7921e_reg_channels(sta_settings.country, sta_caps.band_5ghz, domain);
        for(size_t i = 0; i < count; i++)
            if(domain[i].channel.band == 2U)
                channels[channel_count++] = domain[i].channel.channel;
    }
    const mt7921e_assoc_request_t request = {
        .local = sta_caps.mac_address, .bssid = sta.bss.bssid, .sequence = next_sequence(),
        .ssid = sta.bss.ssid, .ssid_length = sta.bss.ssid_length,
        .rates = sta.bss.supported_rates, .rates_length = sta.bss.supported_rates_length,
        /* ESS; spectrum management, short slots and preambles like the AP. */
        .capability = (uint16_t) (0x0001U | (sta.bss.capability & (sta.bss.band == 1U ? 0x0420U : 0x0100U))),
        .listen_interval = 10U,
        .rsn = sta.open_network ? NULL : &sta.rsn,
        .qos = sta.bss.qos,
        .phy = phy, .phy_length = (size_t) phy_length,
        .channels = channels, .channel_count = channel_count,
    };
    int length = mt7921e_assoc_build_request(sta.request, sizeof(sta.request), &request);
    if(length < 0)
        return -1;
    sta.request_length = (uint16_t) length;
    send_request(now);
    return 0;
}

static void start_association(uint64_t now) {
    sta.known = 1;
    sta.comebacks = 0;
    if(send_association(now) < 0)
        fail(-EIO);
    else
        set_state(WIFI_CONNECT_ASSOCIATING, 0, 0);
}

static void sae_commit_received(const mt7921e_auth_t *auth, uint64_t now) {
    if(auth->status == MT7921E_STATUS_TOKEN_NEEDED && sta.phase == PHASE_COMMIT) {
        size_t length = 0;
        const uint8_t *token = mt7921e_sae_find_token(&sta.sae, auth->body, auth->body_length, &length);
        if(!token || ++sta.comebacks > JOIN_COMEBACKS || send_commit(token, length, now) < 0)
            fail(-EACCES);
        return;
    }
    if(sta.phase == PHASE_CONFIRM) {            /* it has not got our Confirm */
        if(send_confirm(now) < 0)
            fail(-EIO);
        return;
    }
    if(auth->status != (sta.sae.h2e ? MT7921E_STATUS_SAE_H2E : MT7921E_STATUS_OK) ||
       mt7921e_sae_process_commit(&sta.sae, auth->body, auth->body_length) < 0) {
        printk(KERN_WARNING "mt7921e: SAE commit refused (status %u)\n", (unsigned) auth->status);
        fail(-EACCES);
    } else if(send_confirm(now) < 0) {
        fail(-EIO);
    }
}

static void authentication_received(const uint8_t *frame, size_t length, uint64_t now) {
    mt7921e_auth_t auth;
    int sae = sta.rsn.akm == MT7921E_AKM_SAE;
    if(sta.state != WIFI_CONNECT_AUTHENTICATING ||
       mt7921e_auth_parse(frame, length, sta_caps.mac_address, sta.bss.bssid, &auth) < 0 ||
       auth.algorithm != (sae ? MT7921E_AUTH_SAE : MT7921E_AUTH_OPEN))
        return;
    if(sae && auth.transaction == 1U) {
        sae_commit_received(&auth, now);
        return;
    }
    if(auth.transaction != 2U || (sae && sta.phase != PHASE_CONFIRM))
        return;
    if(auth.status != MT7921E_STATUS_OK ||
       (sae && mt7921e_sae_check_confirm(&sta.sae, auth.body, auth.body_length) < 0)) {
        printk(KERN_WARNING "mt7921e: authentication refused (status %u)%s\n", (unsigned) auth.status,
               sae ? ": wrong password?" : "");
        fail(-EACCES);
        return;
    }
    if(sae) {
        memcpy(sta.pmk, sta.sae.pmk, sizeof(sta.pmk));
        memzero_explicit(&sta.sae, sizeof(sta.sae));
    }
    start_association(now);
}

/* The records of the firmware for the rates of 802.11a/b/g of the AP. */
static void set_legacy_rates(mt7921e_mcu_station_config_t *station) {
    static const uint8_t rates[] = { 2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108 };
    for(unsigned i = 0; i < sta.bss.supported_rates_length; i++) {
        uint8_t rate = sta.bss.supported_rates[i];
        for(unsigned j = station->band == 2U ? 4U : 0U; j < sizeof(rates); j++) {
            if((rate & 127U) != rates[j])
                continue;
            station->legacy_rates |= (uint16_t) (1U << (j < 4U ? j : j + 2U));
            if(rate & 128U)
                station->basic_rates |= (uint16_t) (1U << (station->band == 2U ? j - 4U : j));
        }
    }
}

/* The channel, the widest that both sides use, and the modes of the BSS. */
static int set_phy(mt7921e_mcu_station_config_t *station, const mt7921e_phy_info_t *peer) {
    mt7921e_phy_info_t *phy = &station->phy;
    mt7921e_mcu_bss_config_t *bss = &sta.bss_config;
    mt7921e_layout_t layout = mt7921e_phy_layout(peer, &sta.limits, sta_settings.country,
                                                 sta.bss.band, sta.bss.channel);
    mt7921e_phy_negotiate(phy, peer, &sta.limits, sta.bss.band, layout.width);
    if(!phy->ht.present)
        return 0;
    if(!phy->vht.present && layout.width == MT7921E_WIDTH_80) {
        /* A MCS map without common streams: only the 40 MHz of HT are left. */
        mt7921e_phy_limits_t narrow = sta.limits;
        narrow.max_width = MT7921E_WIDTH_40;
        layout = mt7921e_phy_layout(peer, &narrow, sta_settings.country, sta.bss.band, sta.bss.channel);
    }
    bss->center_channel = layout.center;
    bss->channel_width = layout.width;
    if(layout.width != MT7921E_WIDTH_20) {
        mt7921e_mcu_channel_t channel = current_channel();
        if(mt7921e_mcu_set_channel(&channel, MCU_TIMEOUT_MS) < 0) {
            bss->center_channel = bss->primary_channel;
            bss->channel_width = MT7921E_WIDTH_20;
            channel = current_channel();
            if(mt7921e_mcu_set_channel(&channel, MCU_TIMEOUT_MS) < 0)
                return -1;
            mt7921e_phy_negotiate(phy, peer, &sta.limits, sta.bss.band, MT7921E_WIDTH_20);
        }
    }
    station->band = sta.bss.band;
    station->width = bss->channel_width;
    int rcpi = 2 * (sta.bss.rssi_dbm + 110);
    station->rcpi = (uint8_t) (rcpi < 0 ? 0 : rcpi > 220 ? 220 : rcpi);
    set_legacy_rates(station);
    if(station->band == 1U) {
        bss->phy_mode |= 0x08U | (phy->he.present ? 0x40U : 0U);
        bss->non_ht_basic_phy = 0x03U;
    } else {
        bss->phy_mode |= 0x10U | (phy->vht.present ? 0x20U : 0U) | (phy->he.present ? 0x80U : 0U);
        bss->non_ht_basic_phy = 0x08U;
    }
    bss->he = phy->he.present;
    bss->he_color = phy->he.color;
    bss->he_tx_mcs = phy->he.tx_mcs;
    return 0;
}

static void connected(uint64_t now) {
    static const char *const security[] = { "open", "WPA2", "WPA3" };
    open_port();
    mt7921e_link_start(&sta.link, now);
    sta.beacon_new = 0;
    set_state(WIFI_CONNECT_CONNECTED, 0, 0);
    printk(KERN_INFO "mt7921e: connected: channel %u, %u MHz, Wi-Fi %u, %s%s\n",
           (unsigned) sta.bss.channel, 20U << sta.bss_config.channel_width,
           (unsigned) mt7921e_phy_generation(&sta.station.phy),
           security[sta.open_network ? 0 : sta.rsn.akm == MT7921E_AKM_SAE ? 2 : 1],
           sta.rsn.pmf ? ", protected management" : "");
}

/* The firmware lets data pass from now on. */
static int secure_port(void) {
    mt7921e_mcu_station_config_t station = sta.station;
    station.connection_state = MT7921E_MCU_CONN_STATE_PORT_SECURE;
    station.newly_created = 0U;
    return mt7921e_mcu_update_station(&station, MCU_TIMEOUT_MS);
}

static void association_received(const uint8_t *frame, size_t length, uint64_t now) {
    if(sta.state != WIFI_CONNECT_ASSOCIATING || sta.station_created)
        return;
    static mt7921e_assoc_response_t response;
    int parsed = mt7921e_assoc_parse_response(frame, length, sta_caps.mac_address, sta.bss.bssid, &response);
    if(parsed == 0 && response.status_code == 0U && sta.open_network &&
       (response.has_rsn || (response.capability & CAPABILITY_PRIVACY)))
        parsed = MT7921E_ASSOC_BAD_RSN;
    if(parsed < 0) {
        printk(KERN_WARNING "mt7921e: bad association response (%u bytes, error %d)\n",
               (unsigned) length, parsed);
        fail(-EINVAL);
        return;
    }
    if(response.status_code == MT7921E_STATUS_TRY_LATER && ++sta.comebacks <= JOIN_COMEBACKS) {
        /* The AP asks the station that it still knows with this address (SA Query). */
        uint64_t wait = response.comeback * 1024000ULL;
        sta.retry_at = now + (wait && wait < 5000U * MS ? wait : 1000U * MS);
        sta.tries = 0;
        return;
    }
    if(response.status_code != MT7921E_STATUS_OK) {
        printk(KERN_WARNING "mt7921e: association refused (status %u)\n", (unsigned) response.status_code);
        fail(-ECONNREFUSED);
        return;
    }

    mt7921e_mcu_station_config_t *station = &sta.station;
    memset(station, 0, sizeof(*station));
    station->bss_index = sta.resources.bss_index;
    station->omac_index = sta.resources.omac_index;
    station->wlan_index = sta.resources.station_wlan_index;
    station->association_id = response.association_id;
    memcpy(station->peer_address, sta.bss.bssid, 6U);
    station->connection_state = MT7921E_MCU_CONN_STATE_CONNECT;
    station->newly_created = 1U;
    /* Without an admission for best effort there is nothing to send with. */
    station->qos = sta.bss.qos && response.qos && !response.edca[0].acm &&
                   mt7921e_mcu_set_edca(sta.resources.bss_index, sta.bss_config.wmm_index,
                                        response.edca, MCU_TIMEOUT_MS) == 0;
    sta.bss_config.qos = station->qos;
    tx.acm = 0;
    for(unsigned i = 0; i < 4U; i++)
        tx.acm |= (uint8_t) (response.edca[i].acm << i);
    if((station->qos && set_phy(station, &response.phy) < 0) ||
       mt7921e_mcu_configure_association(&sta.resources, &sta.bss_config, station, MCU_TIMEOUT_MS) < 0) {
        fail(-EIO);
        return;
    }
    sta.station_created = 1;
    station->newly_created = 0U;
    if(station->phy.he.present && response.phy.he.has_mu_edca)
        (void) mt7921e_mcu_set_mu_edca(sta.resources.bss_index, sta.bss_config.wmm_index,
                                       response.phy.he.mu_edca, MCU_TIMEOUT_MS);
    if(sta.open_network) {
        if(secure_port() < 0)
            fail(-EIO);
        else
            connected(now);
        return;
    }
    sta.keys = KEYS_WAIT_M1;
    sta.deadline = now + HANDSHAKE_NS;
    set_state(WIFI_CONNECT_WPA2, 0, 0);
}

static void join_timer(uint64_t now) {
    if(now < sta.retry_at)
        return;
    if(sta.tries >= JOIN_TRIES) {
        fail(-ETIMEDOUT);
        return;
    }
    uint8_t tries = sta.tries + 1U;
    /* A Confirm that is repeated has to be a new one. */
    if(sta.state == WIFI_CONNECT_AUTHENTICATING && sta.phase == PHASE_CONFIRM)
        (void) send_confirm(now);
    else
        send_request(now);
    sta.tries = tries;
}

/* ------------------------------------------------------------------------- */
/* Keys                                                                      */
/* ------------------------------------------------------------------------- */

/* Message 1, also repeated: with the same ANonce it gets the same SNonce, so
 * that a message 3 for an earlier answer is still valid. */
static void message1_received(const mt7921e_eapol_key_t *key) {
    uint8_t frame[MT7921E_WPA2_M2_MPDU_MAX], ptk[MT7921E_WPA2_PTK_SIZE];
    uint64_t replay = 0;
    if(sta.keys != KEYS_WAIT_M1 && sta.keys != KEYS_WAIT_M3)
        return;
    if(sta.keys == KEYS_WAIT_M1 || memcmp(sta.anonce, key->nonce, sizeof(sta.anonce)))
        get_random_bytes(sta.snonce, sizeof(sta.snonce));
    int length = mt7921e_wpa2_process_message1(&sta.rsn, key, sta.pmk, sta.bss.bssid, sta_caps.mac_address,
                                               sta.snonce, sta.has_replay, sta.replay, next_sequence(),
                                               frame, sizeof(frame), &replay, ptk);
    if(length < 0) {
        printk(KERN_WARNING "mt7921e: key message 1 refused (key info 0x%04x)\n", (unsigned) key->key_info);
    } else if(send_frame(frame, (size_t) length) == 0) {
        memcpy(sta.ptk, ptk, sizeof(sta.ptk));
        memcpy(sta.anonce, key->nonce, sizeof(sta.anonce));
        sta.replay = replay;
        sta.has_replay = 1;
        sta.keys = KEYS_WAIT_M3;
    }
    memzero_explicit(ptk, sizeof(ptk));
}

/*
 * The group keys of a message. One that is in use already stays as it is: to
 * install it again would accept old frames once more.
 */
static int install_group_keys(const mt7921e_wpa2_keys_t *keys) {
    unsigned id = keys->gtk_id;
    if(!(sta.gtk_valid & (1U << id)) || memcmp(sta.gtk[id], keys->gtk, sizeof(keys->gtk))) {
        if(mt7921e_mcu_install_ccmp_key(sta.resources.bss_index, sta.resources.interface_wlan_index,
                                        MT7921E_MCU_MUAR_BMC, (uint8_t) id, keys->gtk, MCU_TIMEOUT_MS) < 0)
            return -1;
        memcpy(sta.gtk[id], keys->gtk, sizeof(keys->gtk));
        sta.gtk_valid |= (uint8_t) (1U << id);
        mt7921e_ccmp_pn_start(&sta.group_pn[id], keys->gtk_pn);
    }
    sta.gtk_id = (uint8_t) id;
    if(sta.rsn.pmf && keys->has_igtk) {
        unsigned slot = keys->igtk_id - 4U;
        if(!sta.igtk.valid[slot] || memcmp(sta.igtk.key[slot], keys->igtk, sizeof(keys->igtk))) {
            memcpy(sta.igtk.key[slot], keys->igtk, sizeof(keys->igtk));
            sta.igtk.ipn[slot] = keys->igtk_pn;
            sta.igtk.valid[slot] = 1;
        }
    }
    return 0;
}

static void message3_received(const mt7921e_eapol_key_t *key) {
    uint8_t frame[MT7921E_WPA2_M4_MPDU_MAX];
    mt7921e_wpa2_keys_t keys;
    if(sta.keys < KEYS_WAIT_M3)
        return;
    if(mt7921e_wpa2_validate_message3(&sta.rsn, key, sta.ptk, sta.anonce, sta.replay) < 0) {
        printk(KERN_WARNING "mt7921e: key message 3 refused (key info 0x%04x): flags, nonce, replay or MIC\n",
               (unsigned) key->key_info);
        return;
    }
    if(sta.keys == KEYS_WAIT_M3) {
        int ok = mt7921e_wpa2_extract_keys(key, sta.ptk + 16, &sta.bss.rsn, &keys) == 0 &&
                 (!sta.rsn.pmf || keys.has_igtk);
        if(!ok)
            printk(KERN_WARNING "mt7921e: key message 3: no usable group keys, or not the RSN of the beacon\n");
        else if(mt7921e_mcu_install_ccmp_key(sta.resources.bss_index, sta.resources.station_wlan_index,
                                             sta.resources.omac_index, 0U, sta.ptk + 32, MCU_TIMEOUT_MS) < 0 ||
                install_group_keys(&keys) < 0) {
            printk(KERN_WARNING "mt7921e: the firmware did not take the keys\n");
            ok = 0;
        }
        memzero_explicit(&keys, sizeof(keys));
        if(!ok)
            return;
    }
    /* Later the AP repeats message 3 when it has missed message 4. */
    sta.replay = key->replay_counter;
    int length = mt7921e_wpa2_build_message4(&sta.rsn, sta.ptk, sta.bss.bssid, sta_caps.mac_address,
                                             sta.replay, next_sequence(), frame, sizeof(frame));
    if(length > 0)
        (void) send_frame(frame, (size_t) length);
    if(sta.keys == KEYS_WAIT_M3)
        sta.keys = KEYS_WAIT_PORT;
}

/* The access point changes the group keys from time to time. */
static void group_message1_received(const mt7921e_eapol_key_t *key) {
    uint8_t frame[MT7921E_WPA2_M4_MPDU_MAX];
    mt7921e_wpa2_keys_t keys;
    if(sta.keys != KEYS_READY ||
       mt7921e_wpa2_validate_group_message1(&sta.rsn, key, sta.ptk, sta.replay) < 0)
        return;
    if(mt7921e_wpa2_extract_keys(key, sta.ptk + 16, NULL, &keys) == 0 && install_group_keys(&keys) == 0) {
        sta.replay = key->replay_counter;
        int length = mt7921e_wpa2_build_group_message2(&sta.rsn, sta.ptk, sta.bss.bssid, sta_caps.mac_address,
                                                       sta.replay, next_sequence(), frame, sizeof(frame));
        if(length > 0)
            (void) send_frame(frame, (size_t) length);
    }
    memzero_explicit(&keys, sizeof(keys));
}

static void key_worker(uint64_t now) {
    static uint8_t frame[MT7921E_WPA2_RX_FRAME_MAX];
    size_t length = 0;
    mt7921e_eapol_key_t key;
    while(mt7921e_wpa2_rx_dequeue(frame, sizeof(frame), &length) == 1) {
        if(sta.keys != KEYS_NONE && mt7921e_wpa2_parse_rx_key(frame, length, &key) == 1) {
            if(!(key.key_info & MT7921E_EAPOL_KEY_INFO_MIC))
                message1_received(&key);
            else if(key.key_info & MT7921E_EAPOL_KEY_INFO_PAIRWISE)
                message3_received(&key);
            else
                group_message1_received(&key);
        }
        memzero_explicit(frame, length);
    }
    if(sta.state != WIFI_CONNECT_WPA2)
        return;
    if(sta.keys == KEYS_WAIT_PORT && secure_port() == 0) {
        sta.keys = KEYS_READY;
        memzero_explicit(sta.pmk, sizeof(sta.pmk));
        memzero_explicit(sta.ptk + 32, sizeof(sta.ptk) - 32U);
        connected(now);
    } else if(now >= sta.deadline) {
        printk(KERN_WARNING "mt7921e: no complete key handshake (state %u)\n", (unsigned) sta.keys);
        fail(-ETIMEDOUT);
    }
}

/* ------------------------------------------------------------------------- */
/* Block Ack                                                                 */
/* ------------------------------------------------------------------------- */

static uint16_t largest_window(void) {
    return sta.station.phy.he.present ? MT7921E_BA_WINDOW_HE : MT7921E_BA_WINDOW_HT;
}

static int set_block_ack(unsigned tid, int transmit, int enable, uint16_t start, uint16_t window) {
    mt7921e_mcu_ba_config_t config = {
        .bss_index = sta.resources.bss_index, .omac_index = sta.resources.omac_index,
        .wlan_index = sta.resources.station_wlan_index, .tid = (uint8_t) tid,
        .transmit = (uint8_t) transmit, .enable = (uint8_t) enable, .start = start, .window = window,
    };
    memcpy(config.peer, sta.bss.bssid, sizeof(config.peer));
    return mt7921e_mcu_set_block_ack(&config, MCU_TIMEOUT_MS);
}

static int send_block_ack(const mt7921e_ba_t *ba) {
    uint8_t body[MT7921E_BA_FRAME_MAX];
    int length = mt7921e_ba_build(body, ba);
    return send_action(body, (size_t) length);
}

/* The access point wants to send A-MPDUs. */
static void block_ack_requested(const mt7921e_ba_t *request) {
    mt7921e_ba_t answer = *request;
    mt7921e_reorder_t *reorder = &sta.reorder[request->tid];
    uint16_t window = largest_window();
    if(request->window && request->window < window)
        window = request->window;
    answer.action = MT7921E_BA_ADD_RESPONSE;
    answer.window = window;
    answer.amsdu = 0;
    answer.status = MT7921E_STATUS_OK;
    if(reorder->active)
        (void) set_block_ack(request->tid, 0, 0, 0, 0);
    mt7921e_reorder_stop(reorder);
    if(!sta.station.phy.ht.present || !request->immediate ||
       set_block_ack(request->tid, 0, 1, request->start, window) < 0)
        answer.status = 37U;                    /* declined */
    else
        mt7921e_reorder_start(reorder, request->start, window);
    (void) send_block_ack(&answer);
}

static void block_ack_answered(const mt7921e_ba_t *answer) {
    block_ack_t *ba = &sta.ba[answer->tid];
    if(ba->state != BA_ASKED || ba->token != answer->token)
        return;
    if(answer->status != MT7921E_STATUS_OK || !answer->immediate) {
        ba->state = BA_REFUSED;
        return;
    }
    uint16_t window = largest_window();
    if(answer->window && answer->window < window)
        window = answer->window;
    /* The agreement starts with the next frame: none may pass meanwhile. */
    hold_data(1);
    uint64_t flags = spin_lock_irqsave(&tx.lock);
    uint16_t start = tx.sequence[answer->tid];
    spin_unlock_irqrestore(&tx.lock, flags);
    ba->state = set_block_ack(answer->tid, 1, 1, start, window) == 0 ? BA_ON : BA_REFUSED;
    hold_data(sta.quiet);
}

static void block_ack_deleted(const mt7921e_ba_t *message) {
    if(message->originator) {
        if(sta.reorder[message->tid].active)
            (void) set_block_ack(message->tid, 0, 0, 0, 0);
        mt7921e_reorder_stop(&sta.reorder[message->tid]);
    } else if(sta.ba[message->tid].state != BA_OFF) {
        if(sta.ba[message->tid].state == BA_ON)
            (void) set_block_ack(message->tid, 1, 0, 0, 0);
        sta.ba[message->tid].state = BA_OFF;
        sta.ba[message->tid].tries = 0;
    }
}

static void deliver(uint8_t *frame, size_t length, const mt7921e_dma_rx_security_t *security);

static void block_ack_timer(uint64_t now) {
    for(unsigned tid = 0; tid < MT7921E_BA_TIDS; tid++)
        mt7921e_reorder_expire(&sta.reorder[tid], now, tid < 4U ? REORDER_NS : REORDER_FAST_NS, deliver);
    if(!sta.station.phy.ht.present || sta.switch_channel)
        return;
    uint8_t wanted = __atomic_load_n(&tx.ba_wanted, __ATOMIC_RELAXED);
    for(unsigned tid = 0; tid < MT7921E_BA_TIDS; tid++) {
        block_ack_t *ba = &sta.ba[tid];
        if(ba->state == BA_ASKED && now >= ba->deadline)
            ba->state = ba->tries < BA_TRIES ? BA_OFF : BA_REFUSED;
        if(ba->state != BA_OFF || !(wanted & (1U << tid)))
            continue;
        uint64_t flags = spin_lock_irqsave(&tx.lock);
        uint16_t start = tx.sequence[tid];
        spin_unlock_irqrestore(&tx.lock, flags);
        if(++sta.ba_token == 0U)
            sta.ba_token = 1U;
        const mt7921e_ba_t request = {
            .action = MT7921E_BA_ADD_REQUEST, .token = sta.ba_token, .tid = (uint8_t) tid,
            .immediate = 1, .window = largest_window(), .start = start,
        };
        ba->token = sta.ba_token;
        ba->tries++;
        ba->deadline = now + BA_RESPONSE_NS;
        ba->state = BA_ASKED;
        (void) send_block_ack(&request);
    }
}

/* ------------------------------------------------------------------------- */
/* The channel of the access point changes                                   */
/* ------------------------------------------------------------------------- */

static int tune(uint8_t channel, mt7921e_layout_t layout) {
    sta.bss.channel = channel;
    sta.bss_config.primary_channel = channel;
    sta.bss_config.center_channel = layout.center;
    sta.bss_config.channel_width = layout.width;
    mt7921e_mcu_channel_t to = current_channel();
    return mt7921e_mcu_set_channel(&to, MCU_TIMEOUT_MS) < 0 ||
           mt7921e_mcu_set_bss_channel(&sta.bss_config, MCU_TIMEOUT_MS) < 0 ? -1 : 0;
}

static void channel_switch_announced(const mt7921e_csa_t *csa, uint64_t now) {
    if(sta.state != WIFI_CONNECT_CONNECTED || !csa->present ||
       (!sta.switch_channel && csa->channel == sta.bss.channel))
        return;
    if(csa->quiet && !sta.quiet) {
        sta.quiet = 1;
        hold_data(1);
    }
    sta.switch_channel = csa->channel;
    sta.switch_at = now + csa->count * (uint64_t) sta.bss.beacon_interval * 1024000ULL;
}

static void channel_timer(uint64_t now) {
    if(sta.switch_channel && now >= sta.switch_at) {
        uint8_t channel = sta.switch_channel;
        /* Only 20 MHz at first: the beacons there tell the new width. */
        if((channel > 14U) != (sta.bss.band == 2U) ||
           !mt7921e_reg_can_connect(sta_settings.country, sta_caps.band_5ghz,
                                    (mt7921e_scan_channel_t) { sta.bss.band, channel }) ||
           tune(channel, (mt7921e_layout_t) { MT7921E_WIDTH_20, channel }) < 0) {
            printk(KERN_WARNING "mt7921e: the access point moves to channel %u: can't follow\n",
                   (unsigned) channel);
            finish(WIFI_CONNECT_FAILED, -ECONNRESET, 0);
            return;
        }
        printk(KERN_INFO "mt7921e: following the access point to channel %u\n", (unsigned) channel);
        sta.switch_channel = sta.quiet = 0;
        sta.beacon_new = 0;
        mt7921e_link_start(&sta.link, now);
        hold_data(0);
        set_state(WIFI_CONNECT_CONNECTED, 0, 0);
    }
    if(!sta.beacon_new)
        return;
    sta.beacon_new = 0;
    if(sta.beacon.csa.present) {
        /* An announcement is repeated in each beacon, with a smaller count. */
        channel_switch_announced(&sta.beacon.csa, now);
        return;
    }
    if(!sta.station.phy.ht.present || sta.switch_channel || sta.beacon.ht.primary_channel != sta.bss.channel)
        return;
    /* The access point made its channel narrower, or wide again. */
    mt7921e_phy_limits_t limits = sta.limits;
    limits.max_width = sta.station.width;
    mt7921e_layout_t layout = mt7921e_phy_layout(&sta.beacon, &limits, sta_settings.country,
                                                 sta.bss.band, sta.bss.channel);
    if(layout.width == sta.bss_config.channel_width && layout.center == sta.bss_config.center_channel)
        return;
    if(tune(sta.bss.channel, layout) < 0)
        fail(-EIO);
    else
        set_state(WIFI_CONNECT_CONNECTED, 0, 0);
}

/* ------------------------------------------------------------------------- */
/* Management frames of a joined access point                                */
/* ------------------------------------------------------------------------- */

static void query_association(uint8_t action, uint16_t id) {
    const uint8_t body[4] = { CATEGORY_SA_QUERY, action, (uint8_t) id, (uint8_t) (id >> 8) };
    (void) send_action(body, sizeof(body));
}

static void link_ended(const uint8_t *frame) {
    unsigned reason = sta_le16(frame + 24);
    printk(KERN_WARNING "mt7921e: the access point ended the association, reason %u%s\n", reason,
           reason == 15U ? " (handshake timeout: wrong passphrase?)" : reason == 14U ? " (MIC failure)" : "");
    finish(WIFI_CONNECT_FAILED, -ECONNRESET, 0);
}

/*
 * With protected management frames anyone else can't end the link. But an AP that
 * was restarted has no keys: it answers our data with an unprotected "not
 * associated". So we ask, protected, and a real association gives an answer.
 */
static int accept_management(const uint8_t *frame, size_t length,
                             const mt7921e_dma_rx_security_t *security, uint64_t now) {
    if(!management_protected() || !mt7921e_rsn_is_robust(frame, length))
        return 1;
    if(frame[4] & 1U)
        return mt7921e_rsn_check_group_mgmt(&sta.igtk, frame, length) == 0;
    if(frame[1] & 0x40U) {
        if(security->cipher_mode != MT7921E_RX_CIPHER_CCMP || !security->decrypted ||
           security->packet_number <= sta.management_pn)
            return 0;
        sta.management_pn = security->packet_number;
        return 1;
    }
    uint8_t subtype = frame[0] >> 4;
    unsigned reason = sta_le16(frame + 24);
    if((subtype == 12U || subtype == 10U) && (reason == REASON_CLASS2 || reason == REASON_CLASS3) &&
       sta.state == WIFI_CONNECT_CONNECTED && !sta.querying) {
        sta.querying = 1;
        get_random_bytes(&sta.query_id, sizeof(sta.query_id));
        sta.query_retry = now;
        sta.query_deadline = now + SA_QUERY_NS;
    }
    return 0;
}

static void action_received(const uint8_t *body, size_t length, uint64_t now) {
    mt7921e_ba_t ba;
    if(length < 2U || !sta.station_created)
        return;
    if(body[0] == CATEGORY_BLOCK_ACK && mt7921e_ba_parse(body, length, &ba) == 0) {
        if(ba.action == MT7921E_BA_ADD_REQUEST)
            block_ack_requested(&ba);
        else if(ba.action == MT7921E_BA_ADD_RESPONSE)
            block_ack_answered(&ba);
        else
            block_ack_deleted(&ba);
    } else if(body[0] == CATEGORY_SA_QUERY && length >= 4U && management_protected()) {
        if(body[1] == 0U)
            query_association(1U, sta_le16(body + 2));
        else if(sta_le16(body + 2) == sta.query_id)
            sta.querying = 0;
    } else if(body[0] == CATEGORY_SPECTRUM && body[1] == 4U) {
        mt7921e_phy_info_t info = { 0 };
        if(mt7921e_phy_parse_all(&info, body + 2, length - 2U) == 0)
            channel_switch_announced(&info.csa, now);
    } else if(body[0] == CATEGORY_PUBLIC && body[1] == 4U && length >= 6U) {
        const mt7921e_csa_t csa = { 1, body[2] == 1U, body[4], body[5] };
        channel_switch_announced(&csa, now);
    }
}

static void management_worker(uint64_t now) {
    static received_t current;      /* its place in the queue can be taken meanwhile */
    while(received_count) {
        const received_t *entry = &received[received_head];
        const uint8_t *frame = current.data;
        size_t length = entry->length;
        memcpy(&current, entry, __builtin_offsetof(received_t, data) + length);
        received_head = (received_head + 1U) % FRAME_QUEUE;
        received_count--;
        uint8_t subtype = frame[0] >> 4;
        if(length < 26U || !accept_management(frame, length, &current.security, now))
            continue;
        if(subtype == 11U)
            authentication_received(frame, length, now);
        else if(subtype == 1U)
            association_received(frame, length, now);
        else if(subtype == 13U)
            action_received(frame + 24, length - 24U, now);
        /* Before the association a leftover of an earlier one means nothing. */
        else if((subtype == 12U || subtype == 10U) && sta.state >= WIFI_CONNECT_ASSOCIATING)
            link_ended(frame);
        if(sta.state == WIFI_CONNECT_IDLE || sta.state == WIFI_CONNECT_FAILED)
            return;
    }
}

static void link_timer(uint64_t now) {
    if(sta.querying && now >= sta.query_deadline) {
        printk(KERN_WARNING "mt7921e: the access point doesn't know this association any more\n");
        finish(WIFI_CONNECT_FAILED, -ECONNRESET, 0);
        return;
    }
    if(sta.querying && now >= sta.query_retry) {
        sta.query_retry = now + SA_QUERY_RETRY_NS;
        query_association(0U, sta.query_id);
    }
    int away = mt7921e_scan_status() == MT7921E_SCAN_ACTIVE;
    mt7921e_link_verdict_t verdict = mt7921e_link_check(&sta.link, now, away);
    if(verdict == MT7921E_LINK_LOST) {
        printk(KERN_WARNING "mt7921e: no beacons and no answer from the access point: link lost\n");
        finish(WIFI_CONNECT_FAILED, -ETIMEDOUT, 0);
    } else if(verdict == MT7921E_LINK_PROBE) {
        uint8_t probe[128];
        int length = mt7921e_probe_build_request(probe, sizeof(probe), sta_caps.mac_address, sta.bss.bssid,
                                                 next_sequence(), sta.bss.ssid, sta.bss.ssid_length,
                                                 sta.bss.supported_rates, sta.bss.supported_rates_length);
        if(length > 0)
            (void) send_frame(probe, (size_t) length);
    }
}

void mt7921e_beacon_loss(uint8_t bss_index) {
    if(sta.state == WIFI_CONNECT_CONNECTED && sta.resources.bss_index == bss_index)
        mt7921e_link_suspect(&sta.link, clock_ns());
}

void mt7921e_sta_worker(uint64_t now) {
    if(sta.state == WIFI_CONNECT_IDLE || sta.state == WIFI_CONNECT_FAILED)
        return;
    management_worker(now);
    if(sta.state == WIFI_CONNECT_WPA2 || sta.state == WIFI_CONNECT_CONNECTED)
        key_worker(now);
    if(sta.state == WIFI_CONNECT_AUTHENTICATING || sta.state == WIFI_CONNECT_ASSOCIATING)
        join_timer(now);
    if(sta.state == WIFI_CONNECT_CONNECTED)
        channel_timer(now);
    if(sta.state == WIFI_CONNECT_CONNECTED)
        block_ack_timer(now);
    if(sta.state == WIFI_CONNECT_CONNECTED)
        link_timer(now);
}

/* ------------------------------------------------------------------------- */
/* Received data                                                             */
/* ------------------------------------------------------------------------- */

static size_t is_qos_data(const uint8_t *frame, size_t length) {
    return (frame[0] & 0xf0U) == 0x80U && length >= 26U;
}

/* Encrypted frames: of the right key, and newer than the last one. */
static int accept_protected(const uint8_t *frame, size_t length, const mt7921e_dma_rx_security_t *security) {
    uint8_t tid = is_qos_data(frame, length) ? frame[24] & 15U : MT7921E_CCMP_NON_QOS_TID;
    if(sta.keys < KEYS_WAIT_PORT || security->cipher_mode != MT7921E_RX_CIPHER_CCMP ||
       !security->decrypted || !security->packet_number)
        return 0;
    if(!(frame[4] & 1U))
        return security->key_id == 0U &&
               mt7921e_ccmp_pn_accept(&sta.pairwise_pn, tid, security->packet_number) == 0;
    unsigned id = security->key_id & 3U;
    return (sta.gtk_valid & (1U << id)) &&
           mt7921e_ccmp_pn_accept(&sta.group_pn[id], tid, security->packet_number) == 0;
}

static void deliver_aggregate(const uint8_t *frame, size_t length) {
    size_t offset = 0;
    if(!sta.station.phy.ht.present ||
       mt7921e_net_amsdu_begin(frame, length, sta.bss.bssid, sta_caps.mac_address, &offset) <= 0)
        return;
    while(offset < length) {
        size_t bytes = 0;
        netbuf_t *nb = netbuf_alloc(ETH_HLEN + 1500U, NETBUF_HEADROOM);
        if(!nb)
            return;
        if(mt7921e_net_amsdu_next(frame, length, &offset, sta_caps.mac_address, nb->data,
                                  ETH_HLEN + 1500U, &bytes) != 1 || !netbuf_put(nb, bytes)) {
            netbuf_free(nb);
            return;
        }
        netdev_rx(sta_dev, nb);
    }
}

/* A data MPDU whose turn it is. */
static void deliver(uint8_t *frame, size_t length, const mt7921e_dma_rx_security_t *security) {
    int protected = (frame[1] & 0x40U) != 0;
    if(sta.open_network && (protected || security->cipher_mode))
        return;
    if(protected) {
        if(!accept_protected(frame, length, security))
            return;
        frame[1] &= (uint8_t) ~0x40U;           /* the hardware has removed IV and MIC */
    } else if(security->cipher_mode) {
        return;
    }
    int ready = (sta.open_network || protected) && sta.state == WIFI_CONNECT_CONNECTED &&
                (sta_dev->flags & IFF_UP) && sta_dev->carrier;
    if(is_qos_data(frame, length) && (frame[24] & 0x80U)) {
        if(ready)
            deliver_aggregate(frame, length);
        return;
    }
    /* Decode straight into the network stack's final packet buffer. */
    size_t bytes = 0;
    netbuf_t *nb = netbuf_alloc(ETH_HLEN + 1500U, NETBUF_HEADROOM);
    if(!nb)
        return;
    if(mt7921e_net_mpdu_to_ethernet(frame, length, sta.bss.bssid, sta_caps.mac_address,
                                    nb->data, ETH_HLEN + 1500U, &bytes) == 0) {
        if(nb->data[12] == 0x88U && nb->data[13] == 0x8eU) {
            /* Message 1 can come before the association response is handled. */
            if(!sta.open_network)
                (void) mt7921e_wpa2_rx_enqueue(frame, length);
        } else if(ready && netbuf_put(nb, bytes)) {
            netdev_rx(sta_dev, nb);
            return;
        }
    }
    netbuf_free(nb);
}

void mt7921e_sta_receive(uint8_t *frame, size_t length, const mt7921e_dma_rx_security_t *security) {
    if(sta.state < WIFI_CONNECT_ASSOCIATING || sta.state == WIFI_CONNECT_FAILED ||
       length < 20U || memcmp(frame + 10, sta.bss.bssid, 6))
        return;
    uint8_t type = (frame[0] >> 2) & 3U;
    uint64_t now = clock_ns();
    if(type == 1U) {
        /* Block Ack request: the sender has given up what came before. */
        if(frame[0] >> 4 == 8U && !memcmp(frame + 4, sta_caps.mac_address, 6))
            mt7921e_reorder_advance(&sta.reorder[(frame[17] >> 4) & 7U], sta_le16(frame + 18) >> 4, now, deliver);
        return;
    }
    if(type != 2U || length < 24U)
        return;
    if(sta.state == WIFI_CONNECT_CONNECTED)
        mt7921e_link_heard(&sta.link, now, 0);
    if(is_qos_data(frame, length) && !(frame[4] & 1U)) {
        mt7921e_reorder_t *reorder = &sta.reorder[frame[24] & 7U];
        int genuine = sta.open_network || ((frame[1] & 0x40U) && security->decrypted);
        if(reorder->active && genuine) {
            mt7921e_reorder_receive(reorder, sta_le16(frame + 22) >> 4, frame, length, security, now, deliver);
            return;
        }
    }
    deliver(frame, length, security);
}
