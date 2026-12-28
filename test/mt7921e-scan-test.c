/* Scanning of the MT7921 driver, run by test/wifi-host-test.sh.
 * Only the scan state and wire parsers run. The MCU transport is mocked.
 */
#include "../kernel/drivers/net/mt7921e.c"

#define CHECK(expr) do { if(!(expr)) return __LINE__; } while(0)

static mt7921e_hw_scan_request_t sent;
static uint64_t now;
static int submit_error, busy_attempts;

uint64_t spin_lock_irqsave(spinlock_t *lock) { (void)lock; return 0; }
void spin_unlock_irqrestore(spinlock_t *lock, uint64_t flags) { (void)lock; (void)flags; }
uint64_t clock_ns(void) { return now; }
int sleep_ms(uint32_t ms) { now += ms * NSEC_PER_MSEC; return 0; }
void printk(char *fmt, ...) { (void)fmt; }
uint8_t mt7921e_mcu_scan_done_sequence(void) { return 0; }
void netdev_event_post(netdev_t *dev, uint32_t events) { (void)dev; (void)events; }
void mt7921e_link_heard(mt7921e_link_t *link, uint64_t at, int beacon) { (void)link; (void)at; (void)beacon; }

int mt7921e_mcu_send_no_response(uint8_t command, uint8_t ext, uint8_t flags,
                                const void *data, size_t length, uint32_t timeout) {
    if(command != 0x03U || ext || flags != MT7921E_MCU_F_SET || length != sizeof(sent) || !timeout)
        return -1;
    if(busy_attempts > 0) {
        busy_attempts--;
        return -EBUSY;
    }
    memcpy(&sent, data, length);
    return submit_error;
}

static int receive_beacon(void) {
    /* RX_EVENT with flag 1 is a normal MCU frame. Use a beacon with no legacy rates. */
    uint8_t packet[24 + 39] = {0};
    packet[3] = 7U << 3;
    CHECK(mt7921e_rx_packet_type(packet, sizeof(packet)) == MT7921E_RX_EVENT);
    packet[2] = 1U;
    CHECK(mt7921e_rx_packet_type(packet, sizeof(packet)) == MT7921E_RX_MPDU);
    CHECK(mt7921e_rx_packet_type(packet, 3) == MT7921E_RX_OTHER);
    packet[13] = 6U;
    packet[24] = 0x80;
    packet[24 + 16] = 0x02;
    packet[24 + 32] = 100;
    packet[24 + 37] = 1;
    packet[24 + 38] = 'A';

    const uint8_t *mpdu;
    size_t length;
    int8_t rssi;
    uint8_t channel;
    CHECK(mt7921e_rx_decode(packet, sizeof(packet), &mpdu, &length, &rssi, &channel, NULL) > 0);
    CHECK(mpdu == packet + 24 && length == 39 && channel == 6);
    mt7921e_mgmt_receive(mpdu, length, rssi, channel);
    return 0;
}

static int receive_protected_data(void) {
    uint8_t packet[24 + 16 + 24] = {0};
    packet[3] = 2U << 3; /* Normal MPDU. */
    packet[5] = 1U << 3; /* RXD group 1. */
    packet[6] = MT7921E_RX_CIPHER_CCMP;
    for(uint8_t i = 0; i < 6; i++)
        packet[24 + i] = i + 1U;
    mt7921e_dma_rx_security_t security;
    const uint8_t *mpdu;
    size_t length;
    int8_t rssi;
    uint8_t channel;
    CHECK(mt7921e_rx_decode(packet, sizeof(packet), &mpdu, &length, &rssi, &channel, &security) > 0);
    CHECK(mpdu == packet + 40 && length == 24 && security.decrypted != 0);
    CHECK(security.cipher_mode == 4 && security.packet_number == 0x060504030201ULL);
    return 0;
}

static int receive_join_response(uint8_t subtype) {
    uint8_t packet[24 + 30] = {0};
    packet[2] = 1U;
    packet[3] = 7U << 3; /* MPDU delivered via RX_EVENT outside a scan. */
    packet[24] = subtype;
    const uint8_t *mpdu;
    size_t length;
    int8_t rssi;
    uint8_t channel, queued[30];
    CHECK(mt7921e_rx_decode(packet, sizeof(packet), &mpdu, &length,
                            &rssi, &channel, NULL) > 0);
    mt7921e_mgmt_receive(mpdu, length, rssi, channel);
    CHECK(mt7921e_assoc_rx_dequeue(queued, sizeof(queued), &length) == 1);
    CHECK(length == sizeof(queued) && queued[0] == subtype);
    CHECK(mt7921e_assoc_rx_dequeue(queued, sizeof(queued), &length) == 0);
    return 0;
}

static int scan_rsn_policy(void) {
    uint8_t beacon[] = {
        [0] = 0x80, [16] = 2, [34] = 0x10, [36] = 0, 1, 'A',
        48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4,
        1, 0, 0, 15, 172, 2, 0, 0
    };
    mt7921e_scan_result_t bss;
    CHECK(mt7921e_scan_rx_frame(beacon, sizeof(beacon), -40, 6) == 1);
    CHECK(mt7921e_scan_result_get(0, &bss) == 0 && bss.wpa2_psk_ccmp);
    beacon[58] = 1; /* A weaker beacon now advertises only enterprise WPA2. */
    CHECK(mt7921e_scan_rx_frame(beacon, sizeof(beacon), -50, 6) == 1);
    CHECK(mt7921e_scan_result_get(0, &bss) == 0 && !bss.wpa2_psk_ccmp);
    beacon[58] = 2;
    beacon[52] = 2; /* TKIP instead of pairwise CCMP */
    CHECK(mt7921e_scan_rx_frame(beacon, sizeof(beacon), -30, 6) == 1);
    CHECK(mt7921e_scan_result_get(0, &bss) == 0 && !bss.wpa2_psk_ccmp);
    beacon[52] = 4;
    beacon[59] = 0x40; /* MFPR: protected management frames required. */
    CHECK(mt7921e_scan_rx_frame(beacon, sizeof(beacon), -30, 6) == 1);
    CHECK(mt7921e_scan_result_get(0, &bss) == 0 && !bss.wpa2_psk_ccmp);
    beacon[59] = 0x80; /* MFPC only: PMF optional. */
    CHECK(mt7921e_scan_rx_frame(beacon, sizeof(beacon), -30, 6) == 1);
    CHECK(mt7921e_scan_result_get(0, &bss) == 0 && bss.wpa2_psk_ccmp);
    mt7921e_scan_results_clear();
    return 0;
}

static int scan_table_eviction(void) {
    uint8_t beacon[39] = {[0] = 0x80, [16] = 2, [37] = 1, [38] = 'A'};
    mt7921e_scan_result_t bss;
    for(unsigned i = 0; i < 64U; i++) {
        beacon[17] = (uint8_t)i;
        CHECK(mt7921e_scan_rx_frame(beacon, sizeof(beacon), -20, 6) == 1);
    }
    CHECK(mt7921e_scan_result_count() == 64U);
    /* Replace the oldest entry with a weaker, hidden network. */
    beacon[17] = 64U;
    beacon[37] = 0;
    CHECK(mt7921e_scan_rx_frame(beacon, 38U, -80, 11) == 1);
    CHECK(mt7921e_scan_result_count() == 64U);
    CHECK(mt7921e_scan_result_get(0, &bss) == 0);
    CHECK(bss.bssid[1] == 64U && bss.ssid_length == 0U &&
          bss.rssi_dbm == -80 && bss.channel == 11U);
    /* A second update of the new BSS must not create a duplicate. */
    beacon[37] = 1;
    beacon[38] = 'B';
    CHECK(mt7921e_scan_rx_frame(beacon, sizeof(beacon), -85, 11) == 1);
    CHECK(mt7921e_scan_result_count() == 64U);
    CHECK(mt7921e_scan_result_get(0, &bss) == 0 && bss.ssid_length == 1U &&
          bss.ssid[0] == 'B' && bss.rssi_dbm == -80);
    mt7921e_scan_results_clear();
    return 0;
}

int main(void) {
    CHECK(scan_rsn_policy() == 0);
    CHECK(scan_table_eviction() == 0);
    uint8_t assoc[128], ap[6]={2}, local[6]={4}, rate=2;
    int open_len=mt7921e_assoc_build_request(assoc,sizeof(assoc),ap,local,ap,1U,"A",1U,&rate,1U,1U,10U);
    CHECK(open_len==34 && assoc[24]==1U && assoc[25]==0U);
    CHECK(mt7921e_assoc_build_request(assoc,sizeof(assoc),ap,local,ap,1U,"A",1U,&rate,1U,0x11U,10U)==open_len+22);
    CHECK(receive_join_response(0xb0U) == 0);
    CHECK(receive_join_response(0x10U) == 0);
    CHECK(receive_protected_data() == 0);
    mt7921e_ready = 1;
    wifi_scan_request_t request = {.ssid_count = 1};
    busy_attempts = 1;
    CHECK(mt7921e_scan_start_request(&request) == 0 && busy_attempts == 0);
    CHECK(sent.scan_type == 0 && sent.ssid_type == 1 && sent.ssids_count == 0);
    CHECK(sent.probe_request_count == 0 && sent.scan_function == 32);
    for(unsigned i = 0; i < sizeof(sent.bssid); i++)
        CHECK(sent.bssid[i] == 0xffU);
    CHECK(sent.channel_type == 4 && sent.channels_count == 13 && sent.extended_channels_count == 0);
    for(unsigned i = 0; i < sent.channels_count; i++)
        CHECK(sent.channels[i].band == 1 && sent.channels[i].channel == i + 1);
    CHECK(mt7921e_scan_start_request(&request) == -EBUSY);

    mt7921e_scan_progress(0, now);
    CHECK(mt7921e_scan_status() == MT7921E_SCAN_ACTIVE);
    CHECK(receive_beacon() == 0 && mt7921e_scan_result_count() == 1);
    mt7921e_scan_progress(sent.sequence, now);
    CHECK(mt7921e_scan_status() == MT7921E_SCAN_COMPLETE);
    CHECK(receive_beacon() == 0 && mt7921e_scan_result_count() == 1);

    request.channel_count = 1;
    request.channels[0] = (wifi_scan_channel_t){2, 36};
    CHECK(mt7921e_scan_start_request(&request) == -EINVAL);
    request.channels[0] = (wifi_scan_channel_t){1, 14};
    CHECK(mt7921e_scan_start_request(&request) == -EINVAL);
    request.channels[0].channel = 11;
    CHECK(mt7921e_scan_start_request(&request) == 0);
    CHECK(sent.scan_type == 1 && sent.probe_request_count == 2 &&
          sent.channels_count == 1 && sent.channels[0].channel == 11);
    CHECK(mt7921e_scan_result_count() == 0);
    now += MT7921E_SCAN_TIMEOUT_NS;
    mt7921e_scan_progress(0, now);
    CHECK(mt7921e_scan_status() == MT7921E_SCAN_FAILED);

    request.channels[0].channel = 13;
    CHECK(mt7921e_scan_start_request(&request) == 0 && sent.scan_type == 0);
    mt7921e_scan_progress(sent.sequence, now);

    mt7921e_capabilities.band_5ghz = 1;
    request.channels[0] = (wifi_scan_channel_t){2, 37};
    CHECK(mt7921e_scan_start_request(&request) == -EINVAL);
    request.channels[0].channel = 36;
    CHECK(mt7921e_scan_start_request(&request) == 0 && sent.scan_type == 0);
    mt7921e_scan_progress(sent.sequence, now);
    request.channel_count = 0;
    CHECK(mt7921e_scan_start_request(&request) == 0 && sent.scan_type == 0);
    CHECK(sent.channels_count == 32 && sent.extended_channels_count == 6);
    CHECK(sent.channels[13].band == 2 && sent.channels[13].channel == 36);
    CHECK(sent.extended_channels[0].channel == 144 && sent.extended_channels[5].channel == 165);
    CHECK(mt7921e_reg_channel("00", 1, (mt7921e_scan_channel_t){2, 52}) ==
          (MT7921E_CHAN_RADAR | MT7921E_CHAN_NO_IR));
    mt7921e_scan_progress(sent.sequence, now);

    CHECK(!mt7921e_reg_can_connect("00", 1, (mt7921e_scan_channel_t){1, 13}));
    CHECK(!mt7921e_reg_can_connect("00", 1, (mt7921e_scan_channel_t){2, 36}));
    CHECK(mt7921e_reg_can_connect("UA", 1, (mt7921e_scan_channel_t){1, 13}));
    CHECK(mt7921e_reg_can_connect("UA", 1, (mt7921e_scan_channel_t){2, 36}));
    CHECK(mt7921e_reg_can_connect("UA", 1, (mt7921e_scan_channel_t){2, 165}));
    CHECK(!mt7921e_reg_can_connect("UA", 1, (mt7921e_scan_channel_t){2, 52}));
    CHECK(!mt7921e_reg_can_connect("UA", 0, (mt7921e_scan_channel_t){2, 36}));
    CHECK(mt7921e_reg_channel("UA", 1, (mt7921e_scan_channel_t){2, 144}) < 0);
    CHECK(mt7921e_management_rate(2) == 75U);
    memcpy(mt7921e_country, "UA", 2);
    request.channel_count = 1;
    request.channels[0] = (wifi_scan_channel_t){2, 36};
    CHECK(mt7921e_scan_start_request(&request) == 0 && sent.scan_type == 1);
    mt7921e_scan_progress(sent.sequence, now);
    request.channels[0].channel = 52;
    CHECK(mt7921e_scan_start_request(&request) == 0 && sent.scan_type == 0);
    mt7921e_scan_progress(sent.sequence, now);

    submit_error = -1;
    CHECK(mt7921e_scan_start_request(&request) == -EIO && mt7921e_scan_status() == MT7921E_SCAN_FAILED);

    uint8_t payload[MT7921E_MCU_BSS_BASIC_PAYLOAD_SIZE];
    const mt7921e_mcu_bss_config_t idle = {
        .active = 1, .connection_state = MT7921E_MCU_BSS_STATE_DISCONNECTED,
        .wlan_index = MT7921E_WTBL_INTERFACE_LAST
    };
    CHECK(MT7921E_MCU_UNI_BSS_INFO_UPDATE == 2);
    CHECK(mt7921e_mcu_build_bss_basic(payload, sizeof(payload), &idle) == 36);
    CHECK(payload[6] == 32 && payload[8] == 1 && payload[16] == 1 && payload[24] == 19);

    return 0;
}
