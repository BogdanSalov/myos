/*
 * MT7921E 802.11 scan-result parser and bounded BSS table.
 *
 * This file owns the management-frame parsing and result policy. The RX
 * descriptor path supplies a complete 802.11 MPDU, its RSSI, and channel.
 */
#include <types.h>
#include <drivers/net/mt7921e.h>
#include <drivers/net/mt7921e_assoc.h>
#include <shared/string.h>
#include <proc/spinlock.h>

#define MT7921E_BSS_TABLE_SIZE 64U
#define WLAN_FC_TYPE_MASK      0x000cU
#define WLAN_FC_SUBTYPE_MASK   0x00f0U
#define WLAN_STYPE_PROBE_RESP  0x0050U
#define WLAN_STYPE_BEACON      0x0080U
#define WLAN_CAPABILITY_PRIVACY 0x0010U
#define WLAN_EID_SSID          0U
#define WLAN_EID_SUPPORTED_RATES 1U
#define WLAN_EID_DS_PARAMS     3U
#define WLAN_EID_TIM            5U
#define WLAN_EID_RSN           48U
#define WLAN_EID_EXT_RATES      50U
#define WLAN_EID_VENDOR       221U
#define WLAN_EID_RSNXE        244U

static spinlock_t bss_lock = SPINLOCK_INIT("mt7921e bss");
static mt7921e_scan_result_t bss_table[MT7921E_BSS_TABLE_SIZE];
static uint64_t bss_age[MT7921E_BSS_TABLE_SIZE];
static uint64_t bss_clock;
static uint32_t bss_entries;

static uint16_t get_le16(const uint8_t *p) {
    return (uint16_t) p[0] | ((uint16_t) p[1] << 8);
}

static int suite_is(const uint8_t *suite, uint8_t oui0, uint8_t oui1,
                    uint8_t oui2, uint8_t type) {
    return suite[0] == oui0 && suite[1] == oui1 &&
           suite[2] == oui2 && suite[3] == type;
}

/* Parse the AKM list in an RSN or WPA information element. */
static void parse_security_suites(const uint8_t *data, size_t length,
                                  int wpa2, uint8_t *security) {
    if(length < 2U + 4U + 2U || get_le16(data) != 1U)
        return;
    size_t pos = 2U + 4U; /* version and group cipher */
    uint16_t pairwise_count = get_le16(data + pos);
    pos += 2U;
    if(pairwise_count == 0U || pairwise_count > (length - pos) / 4U)
        return;
    pos += (size_t) pairwise_count * 4U;
    if(length - pos < 2U)
        return;
    uint16_t akm_count = get_le16(data + pos);
    pos += 2U;
    if(akm_count > (length - pos) / 4U)
        return;

    for(uint16_t i = 0; i < akm_count; i++) {
        const uint8_t *suite = data + pos + (size_t) i * 4U;
        if(wpa2) {
            if(suite_is(suite, 0x00, 0x0f, 0xac, 2) ||
               suite_is(suite, 0x00, 0x0f, 0xac, 6) ||
               suite_is(suite, 0x00, 0x0f, 0xac, 1))
                *security |= MT7921E_SECURITY_WPA2;
            if(suite_is(suite, 0x00, 0x0f, 0xac, 8) ||
               suite_is(suite, 0x00, 0x0f, 0xac, 9))
                *security |= MT7921E_SECURITY_WPA3;
        } else {
            if(suite_is(suite, 0x00, 0x50, 0xf2, 2) ||
               suite_is(suite, 0x00, 0x50, 0xf2, 1))
                *security |= MT7921E_SECURITY_WPA;
        }
    }
}

static int bssid_valid(const uint8_t *bssid) {
    uint8_t any = 0;
    for(unsigned i = 0; i < 6; i++)
        any |= bssid[i];
    return any != 0 && (bssid[0] & 1U) == 0;
}

int mt7921e_scan_rx_frame(const void *frame, size_t frame_length,
                          int8_t rssi_dbm, uint8_t rx_channel) {
    if(frame == NULL || frame_length < 36U)
        return -1;

    const uint8_t *p = (const uint8_t *) frame;
    uint16_t fc = get_le16(p);
    if((fc & 0x0003U) != 0 || (fc & WLAN_FC_TYPE_MASK) != 0)
        return 0;
    uint16_t subtype = fc & WLAN_FC_SUBTYPE_MASK;
    if(subtype != WLAN_STYPE_BEACON && subtype != WLAN_STYPE_PROBE_RESP)
        return 0;

    const uint8_t *bssid = p + 16U;
    if(!bssid_valid(bssid))
        return 0;

    /* Management header (24) + timestamp (8) + interval (2) + capability (2). */
    uint16_t beacon_interval = get_le16(p + 32U);
    uint16_t capability = get_le16(p + 34U);
    mt7921e_scan_result_t result;
    memset(&result, 0, sizeof(result));
    memcpy(result.bssid, bssid, 6);
    result.rssi_dbm = rssi_dbm;
    result.beacon_interval = beacon_interval;
    result.capability = capability;
    if(rx_channel > 180U) {
        result.band = 3U;
        result.channel = (uint8_t) ((rx_channel - 181U) * 4U + 1U);
    } else {
        result.channel = rx_channel;
        result.band = rx_channel == 0 ? 0U :
                      (rx_channel <= 14U ? 1U : 2U);
    }

    if(capability & WLAN_CAPABILITY_PRIVACY)
        result.security = MT7921E_SECURITY_WEP;

    int ssid_seen = 0, rsn_seen = 0;
    uint8_t rates_seen = 0U;
    size_t pos = 36U;
    while(pos < frame_length) {
        if(frame_length - pos < 2U)
            return -1;
        uint8_t id = p[pos];
        uint8_t ie_length = p[pos + 1U];
        pos += 2U;
        if((size_t) ie_length > frame_length - pos)
            return -1;
        const uint8_t *ie = p + pos;

        if(id == WLAN_EID_SSID) {
            if(ie_length > MT7921E_SCAN_MAX_SSID_LEN)
                return -1;
            if(!ssid_seen) {
                result.ssid_length = ie_length;
                if(ie_length)
                    memcpy(result.ssid, ie, ie_length);
                ssid_seen = 1;
            }
        } else if(id == WLAN_EID_SUPPORTED_RATES ||
                  id == WLAN_EID_EXT_RATES) {
            uint8_t rate_bit = id == WLAN_EID_SUPPORTED_RATES ? 1U : 2U;
            if(ie_length == 0U || rates_seen & rate_bit ||
               ie_length > sizeof(result.supported_rates) -
                           result.supported_rates_length)
                return -1;
            memcpy(result.supported_rates + result.supported_rates_length,
                   ie, ie_length);
            result.supported_rates_length =
                (uint8_t)(result.supported_rates_length + ie_length);
            rates_seen |= rate_bit;
        } else if(id == WLAN_EID_TIM && ie_length >= 4U) {
            if(ie[1] != 0U)
                result.dtim_period = ie[1];
        } else if(id == WLAN_EID_DS_PARAMS && ie_length == 1U) {
            uint8_t channel = ie[0];
            if(result.band <= 1U && channel >= 1U && channel <= 14U) {
                result.channel = channel;
                result.band = 1U;
            }
        } else if(id == WLAN_EID_RSN) {
            if(rsn_seen)
                return -1;
            rsn_seen = 1;
            mt7921e_rsn_parse(&result.rsn, id, ie, ie_length);
            result.security &= (uint8_t) ~MT7921E_SECURITY_WEP;
            parse_security_suites(ie, ie_length, 1, &result.security);
            if((result.security & (MT7921E_SECURITY_WPA2 |
                                   MT7921E_SECURITY_WPA3)) == 0)
                result.security |= MT7921E_SECURITY_UNKNOWN;
        } else if(id == WLAN_EID_VENDOR && ie_length >= 4U &&
                  ie[0] == 0x00 && ie[1] == 0x50 && ie[2] == 0xf2 &&
                  ie[3] == 0x02) {
            /* WMM information/parameter element: AP advertises QoS. */
            if(ie_length >= 6U)
                result.qos = 1U;
        } else if(id == WLAN_EID_VENDOR && ie_length >= 4U &&
                  ie[0] == 0x00 && ie[1] == 0x50 && ie[2] == 0xf2 &&
                  ie[3] == 0x01) {
            result.security &= (uint8_t) ~MT7921E_SECURITY_WEP;
            parse_security_suites(ie + 4U, ie_length - 4U, 0,
                                  &result.security);
            if((result.security & MT7921E_SECURITY_WPA) == 0)
                result.security |= MT7921E_SECURITY_UNKNOWN;
        }
        else if(id == WLAN_EID_RSNXE)
            mt7921e_rsn_parse(&result.rsn, id, ie, ie_length);
        else
            mt7921e_phy_parse(&result.phy, id, ie, ie_length);
        pos += ie_length;
    }
    /* Beacons of 5 GHz have no DS element, the one of HT names the channel:
     * with a wide channel a frame can be heard beside the primary one. */
    if(result.band == 2U && result.phy.ht.primary_channel >= 36U)
        result.channel = result.phy.ht.primary_channel;
    /* Legacy rates are needed for association, not for listing a BSS. */
    if(!ssid_seen)
        return -1;

    uint64_t flags = spin_lock_irqsave(&bss_lock);
    int slot = -1;
    int free_slot = -1;
    uint64_t oldest_age = ~(uint64_t)0;
    int oldest_slot = 0;
    for(unsigned i = 0; i < MT7921E_BSS_TABLE_SIZE; i++) {
        if(bss_table[i].valid &&
           memcmp(bss_table[i].bssid, result.bssid, 6) == 0) {
            slot = (int) i;
            break;
        }
        if(!bss_table[i].valid && free_slot < 0)
            free_slot = (int) i;
        if(bss_table[i].valid && bss_age[i] < oldest_age) {
            oldest_age = bss_age[i];
            oldest_slot = (int) i;
        }
    }
    /* Only merge metadata from the same BSSID. An evicted slot is a
     * completely new network, regardless of its old SSID or RSSI. */
    int same_bss = slot >= 0;
    if(!same_bss)
        slot = free_slot >= 0 ? free_slot : oldest_slot;
    if(!bss_table[slot].valid)
        bss_entries++;

    if(same_bss && !result.supported_rates_length) {
        result.supported_rates_length = bss_table[slot].supported_rates_length;
        memcpy(result.supported_rates, bss_table[slot].supported_rates,
               sizeof(result.supported_rates));
    }

    /* Keep the freshest metadata, but do not replace a stronger RSSI sample. */
    if(!same_bss) {
        bss_table[slot] = result;
    } else {
        if(result.rssi_dbm >= bss_table[slot].rssi_dbm) {
            uint8_t old_ssid_length = bss_table[slot].ssid_length;
            uint8_t old_ssid[MT7921E_SCAN_MAX_SSID_LEN];
            if(result.ssid_length == 0 && old_ssid_length) {
                memcpy(old_ssid, bss_table[slot].ssid, old_ssid_length);
                result.ssid_length = old_ssid_length;
                memcpy(result.ssid, old_ssid, old_ssid_length);
            }
            bss_table[slot] = result;
        } else {
            /* Preserve strongest RSSI, but refresh all association metadata. */
            bss_table[slot].channel = result.channel;
            bss_table[slot].band = result.band;
            bss_table[slot].security = result.security;
            bss_table[slot].rsn = result.rsn;
            bss_table[slot].beacon_interval = result.beacon_interval;
            bss_table[slot].dtim_period = result.dtim_period;
            bss_table[slot].capability = result.capability;
            bss_table[slot].qos = result.qos;
            bss_table[slot].phy = result.phy;
            bss_table[slot].supported_rates_length =
                result.supported_rates_length;
            memcpy(bss_table[slot].supported_rates,
                   result.supported_rates, sizeof(result.supported_rates));
            if(result.ssid_length) {
                bss_table[slot].ssid_length = result.ssid_length;
                memcpy(bss_table[slot].ssid, result.ssid,
                       result.ssid_length);
            }
        }
    }
    bss_table[slot].valid = 1;
    bss_age[slot] = ++bss_clock;
    spin_unlock_irqrestore(&bss_lock, flags);
    return 1;
}

uint32_t mt7921e_scan_result_count(void) {
    uint64_t flags = spin_lock_irqsave(&bss_lock);
    uint32_t count = bss_entries;
    spin_unlock_irqrestore(&bss_lock, flags);
    return count;
}

int mt7921e_scan_result_get(uint32_t index, mt7921e_scan_result_t *result) {
    if(result == NULL)
        return -1;
    uint64_t flags = spin_lock_irqsave(&bss_lock);
    uint32_t seen = 0;
    int found = 0;
    for(unsigned i = 0; i < MT7921E_BSS_TABLE_SIZE; i++) {
        if(!bss_table[i].valid)
            continue;
        if(seen++ == index) {
            *result = bss_table[i];
            found = 1;
            break;
        }
    }
    spin_unlock_irqrestore(&bss_lock, flags);
    return found ? 0 : -1;
}

void mt7921e_scan_results_clear(void) {
    uint64_t flags = spin_lock_irqsave(&bss_lock);
    memset(bss_table, 0, sizeof(bss_table));
    memset(bss_age, 0, sizeof(bss_age));
    bss_entries = 0;
    bss_clock = 0;
    spin_unlock_irqrestore(&bss_lock, flags);
}
