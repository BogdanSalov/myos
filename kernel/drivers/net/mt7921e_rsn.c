/*
 * Security of an association: the RSN element, the choice between WPA2 and
 * WPA3, protected management frames (mt7921e_rsn.h). The handshake with these
 * parameters is in mt7921e_wpa2.c, SAE in mt7921e_sae.c.
 */
#include <types.h>
#include <shared/string.h>
#include <crypto/aes.h>
#include <crypto/blake2s.h>
#include <drivers/net/mt7921e_rsn.h>

#define RSN_CAP_MFPR (1U << 6)
#define RSN_CAP_MFPC (1U << 7)
#define SUITE_CCMP 4U
#define SUITE_BIP_CMAC 6U
#define RSNXE_SAE_H2E (1U << 5)

const mt7921e_rsn_t mt7921e_rsn_wpa2 = {
    .akm = MT7921E_AKM_PSK, .rsne_length = 22, .ie_length = 22,
    .ie = { 48, 20, 1, 0, 0x00, 0x0f, 0xac, SUITE_CCMP, 1, 0, 0x00, 0x0f, 0xac, SUITE_CCMP,
            1, 0, 0x00, 0x0f, 0xac, MT7921E_AKM_PSK, 0, 0 }
};

static uint16_t rsn_le16(const uint8_t *p) {
    return (uint16_t) (p[0] | (uint16_t) p[1] << 8);
}

/* The type of a suite of the standard, 0 for one of a vendor. */
static uint8_t rsn_suite(const uint8_t *p) {
    return p[0] == 0x00 && p[1] == 0x0f && p[2] == 0xac ? p[3] : 0;
}

static void rsn_parse_rsne(mt7921e_rsn_info_t *info, const uint8_t *p, size_t n) {
    int ccmp = 0;
    if(n < 18U || n + 2U > MT7921E_RSNE_MAX || rsn_le16(p) != 1U || rsn_suite(p + 2) != SUITE_CCMP)
        return;
    size_t pos = 6U;
    unsigned count = rsn_le16(p + pos);
    pos += 2U;
    if(count == 0U || count > (n - pos) / 4U)
        return;
    for(; count; count--, pos += 4U)
        ccmp |= rsn_suite(p + pos) == SUITE_CCMP;
    if(!ccmp || n - pos < 2U)
        return;
    count = rsn_le16(p + pos);
    pos += 2U;
    if(count == 0U || count > (n - pos) / 4U)
        return;
    for(; count; count--, pos += 4U) {
        uint8_t akm = rsn_suite(p + pos);
        info->psk |= akm == MT7921E_AKM_PSK;
        info->psk_sha256 |= akm == MT7921E_AKM_PSK_SHA256;
        info->sae |= akm == MT7921E_AKM_SAE;
    }
    /* Every field from here on may be missing. */
    if(n - pos >= 2U) {
        uint16_t caps = rsn_le16(p + pos);
        pos += 2U;
        info->pmf = caps & RSN_CAP_MFPR ? MT7921E_PMF_REQUIRED :
                    caps & RSN_CAP_MFPC ? MT7921E_PMF_CAPABLE : MT7921E_PMF_NONE;
        if(n - pos >= 2U) {
            count = rsn_le16(p + pos);
            pos += 2U;
            if(count > (n - pos) / 16U)
                return;
            pos += count * 16U;
            /* Another cipher for group management frames can't be checked here. */
            if(n - pos >= 4U && rsn_suite(p + pos) != SUITE_BIP_CMAC) {
                if(info->pmf == MT7921E_PMF_REQUIRED)
                    return;
                info->pmf = MT7921E_PMF_NONE;
            }
        } else if(n != pos) {
            return;
        }
    } else if(n != pos) {
        return;
    }
    info->rsne[0] = 48U;
    info->rsne[1] = (uint8_t) n;
    memcpy(info->rsne + 2, p, n);
    info->rsne_length = (uint8_t) (n + 2U);
    info->usable = info->psk || info->psk_sha256 || info->sae;
}

void mt7921e_rsn_parse(mt7921e_rsn_info_t *info, uint8_t id, const uint8_t *body, size_t length) {
    if(id == 48U) {
        rsn_parse_rsne(info, body, length);
    } else if(id == 244U && length >= 1U && length + 2U <= MT7921E_RSNXE_MAX) {
        info->h2e = (body[0] & RSNXE_SAE_H2E) != 0;
        info->rsnxe[0] = id;
        info->rsnxe[1] = (uint8_t) length;
        memcpy(info->rsnxe + 2, body, length);
        info->rsnxe_length = (uint8_t) (length + 2U);
    }
}

int mt7921e_rsn_choose(mt7921e_rsn_t *rsn, const mt7921e_rsn_info_t *info, int wpa3) {
    *rsn = mt7921e_rsn_wpa2;
    if(!info->usable)
        return -1;
    /* WPA3 always protects management frames. With WPA2 that is done only for
     * an access point that demands it. */
    if(wpa3 && info->sae && info->pmf != MT7921E_PMF_NONE)
        rsn->akm = MT7921E_AKM_SAE;
    else if(info->pmf == MT7921E_PMF_REQUIRED && info->psk_sha256)
        rsn->akm = MT7921E_AKM_PSK_SHA256;
    else if(!info->psk)
        return -1;
    rsn->pmf = rsn->akm == MT7921E_AKM_SAE || info->pmf == MT7921E_PMF_REQUIRED;
    rsn->ie[19] = rsn->akm;
    if(rsn->pmf) {
        static const uint8_t group_mgmt[6] = { 0, 0, 0x00, 0x0f, 0xac, SUITE_BIP_CMAC };
        rsn->ie[20] = RSN_CAP_MFPC | (info->pmf == MT7921E_PMF_REQUIRED ? RSN_CAP_MFPR : 0U);
        memcpy(rsn->ie + 22, group_mgmt, sizeof(group_mgmt));
        rsn->ie[1] = 26U;
        rsn->rsne_length = 28U;
    }
    rsn->ie_length = rsn->rsne_length;
    if(rsn->akm == MT7921E_AKM_SAE && info->h2e) {
        rsn->h2e = 1;
        rsn->ie[rsn->ie_length++] = 244U;
        rsn->ie[rsn->ie_length++] = 1U;
        rsn->ie[rsn->ie_length++] = RSNXE_SAE_H2E;
    }
    return 0;
}

int mt7921e_rsn_is_robust(const uint8_t *frame, size_t length) {
    uint8_t subtype = frame[0] >> 4;
    if(subtype == 12U || subtype == 10U)
        return 1;
    if(subtype != 13U && subtype != 14U)
        return 0;
    if(length < 25U || (frame[1] & 0x40U))
        return 1;
    /* Public, HT, unprotected WNM, self-protected, vendor-specific, ... */
    uint8_t category = frame[24];
    return category != 4U && category != 7U && category != 11U && category != 15U &&
           category != 20U && category != 21U && category != 127U;
}

int mt7921e_rsn_check_group_mgmt(mt7921e_igtk_t *igtk, const uint8_t *frame, size_t length) {
    /* Management MIC element: id, length, key id, packet number, 8 bytes of MIC. */
    static const uint8_t no_mic[8] = { 0 };
    if(length < 24U + 18U)
        return -1;
    const uint8_t *mmie = frame + length - 18U;
    unsigned id = rsn_le16(mmie + 2);
    if(mmie[0] != 76U || mmie[1] != 16U || id < 4U || id > 5U || !igtk->valid[id - 4U])
        return -1;
    uint64_t ipn = 0;
    for(unsigned i = 0; i < 6U; i++)
        ipn |= (uint64_t) mmie[4U + i] << (8U * i);
    if(ipn <= igtk->ipn[id - 4U])
        return -1;
    /* Retry, power management and more data may change on the way. */
    uint8_t control[2] = { frame[0], (uint8_t) (frame[1] & ~0x38U) }, mac[16], difference = 0;
    const aes_cmac_part_t parts[4] = {
        { control, 2U }, { frame + 4, 18U }, { frame + 24, length - 24U - 8U }, { no_mic, 8U }
    };
    aes128_cmac(igtk->key[id - 4U], parts, 4U, mac);
    for(unsigned i = 0; i < 8U; i++)
        difference |= mac[i] ^ mmie[10U + i];
    memzero_explicit(mac, sizeof(mac));
    if(difference)
        return -1;
    igtk->ipn[id - 4U] = ipn;
    return 0;
}
