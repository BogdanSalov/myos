/*
 * Building and parsing of the management frames of an association
 * (mt7921e_assoc.h). No state is kept here; the join itself is in mt7921e.c.
 */
#include <types.h>
#include <shared/string.h>
#include <drivers/net/mt7921e_assoc.h>

#define FC_ASSOC_REQUEST  0x0000U
#define FC_ASSOC_RESPONSE 0x0010U
#define FC_PROBE_REQUEST  0x0040U
#define FC_AUTH           0x00b0U
#define FC_DEAUTH         0x00c0U
#define FC_ACTION         0x00d0U
#define FC_TYPE_SUBTYPE   0x00fcU
#define FC_PROTECTED      0x4000U
#define FC_TO_FROM_DS     0x0300U
#define HEADER_SIZE       24U

#define CAPABILITY_PRIVACY  0x0010U
#define CAPABILITY_SPECTRUM 0x0100U

static uint16_t assoc_le16(const uint8_t *p) {
    return (uint16_t) (p[0] | (uint16_t) p[1] << 8);
}

static void assoc_put16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t) value;
    p[1] = (uint8_t) (value >> 8);
}

static int header(uint8_t *p, size_t capacity, uint16_t control, const uint8_t *local,
                  const uint8_t *bssid, uint16_t sequence) {
    if(!p || !local || !bssid || (local[0] & 1U) || (bssid[0] & 1U) || capacity < HEADER_SIZE)
        return -1;
    memset(p, 0, HEADER_SIZE);
    assoc_put16(p, control);
    memcpy(p + 4, bssid, 6);
    memcpy(p + 10, local, 6);
    memcpy(p + 16, bssid, 6);
    assoc_put16(p + 22, (uint16_t) ((sequence & 0x0fffU) << 4));
    return 0;
}

static int response_header(const uint8_t *p, size_t length, uint16_t subtype,
                           const uint8_t *local, const uint8_t *bssid) {
    if(!p || !local || !bssid || length < HEADER_SIZE)
        return -1;
    uint16_t control = assoc_le16(p);
    if((control & FC_TYPE_SUBTYPE) != subtype || (control & (FC_PROTECTED | FC_TO_FROM_DS)) ||
       memcmp(p + 4, local, 6) || memcmp(p + 10, bssid, 6) || memcmp(p + 16, bssid, 6))
        return -1;
    return 0;
}

static size_t put_element(uint8_t *p, size_t pos, uint8_t id, const void *body, size_t length) {
    p[pos] = id;
    p[pos + 1U] = (uint8_t) length;
    memcpy(p + pos + 2U, body, length);
    return pos + 2U + length;
}

/* SSID and rates, the start of association and probe requests. */
static size_t put_ssid_rates(uint8_t *p, size_t pos, const void *ssid, size_t ssid_length,
                             const uint8_t *rates, size_t rates_length) {
    size_t supported = rates_length > 8U ? 8U : rates_length;
    pos = put_element(p, pos, 0U, ssid, ssid_length);
    pos = put_element(p, pos, 1U, rates, supported);
    if(rates_length > supported)
        pos = put_element(p, pos, 50U, rates + supported, rates_length - supported);
    return pos;
}

int mt7921e_auth_build(void *frame, size_t capacity, const uint8_t local[6], const uint8_t bssid[6],
                       uint16_t sequence, const mt7921e_auth_t *auth) {
    uint8_t *p = frame;
    if(capacity < HEADER_SIZE + 6U + auth->body_length ||
       header(p, capacity, FC_AUTH, local, bssid, sequence) < 0)
        return -1;
    assoc_put16(p + 24, auth->algorithm);
    assoc_put16(p + 26, auth->transaction);
    assoc_put16(p + 28, auth->status);
    if(auth->body_length)
        memcpy(p + 30, auth->body, auth->body_length);
    return (int) (30U + auth->body_length);
}

int mt7921e_auth_parse(const void *frame, size_t length, const uint8_t local[6],
                       const uint8_t bssid[6], mt7921e_auth_t *auth) {
    const uint8_t *p = frame;
    if(length < 30U || response_header(p, length, FC_AUTH, local, bssid) < 0)
        return -1;
    *auth = (mt7921e_auth_t) { assoc_le16(p + 24), assoc_le16(p + 26), assoc_le16(p + 28),
                               p + 30, length - 30U };
    return 0;
}

int mt7921e_assoc_build_request(void *frame, size_t capacity, const mt7921e_assoc_request_t *r) {
    /* Information element of WMM: no U-APSD. Extended channel switch is the
     * only extended capability that the driver has. */
    static const uint8_t wmm[] = { 0x00, 0x50, 0xf2, 2, 0, 1, 0 };
    static const uint8_t extended[8] = { 0x04 };
    static const uint8_t power[2] = { 0, 20 };      /* dBm */
    uint8_t *p = frame;
    if(!r->ssid || !r->ssid_length || r->ssid_length > 32U || !r->rates || !r->rates_length ||
       r->rates_length > MT7921E_ASSOC_MAX_RATES || (r->phy_length && !r->qos) ||
       r->channel_count > 64U)
        return -1;
    int spectrum = r->channel_count != 0U && (r->capability & CAPABILITY_SPECTRUM);
    size_t most = HEADER_SIZE + 4U + 2U + 32U + 4U + MT7921E_ASSOC_MAX_RATES +
                  (spectrum ? 6U + 2U * r->channel_count : 0U) +
                  (r->rsn ? r->rsn->ie_length : 0U) + r->phy_length + 10U + 2U + sizeof(wmm);
    if(most > capacity || header(p, capacity, FC_ASSOC_REQUEST, r->local, r->bssid, r->sequence) < 0)
        return -1;
    uint16_t capability = r->capability;
    if(!spectrum)
        capability &= (uint16_t) ~CAPABILITY_SPECTRUM;
    if(r->rsn)
        capability |= CAPABILITY_PRIVACY;
    assoc_put16(p + 24, capability);
    assoc_put16(p + 26, r->listen_interval);
    size_t pos = put_ssid_rates(p, 28U, r->ssid, r->ssid_length, r->rates, r->rates_length);
    if(spectrum) {
        pos = put_element(p, pos, 33U, power, sizeof(power));
        p[pos++] = 36U;
        p[pos++] = (uint8_t) (2U * r->channel_count);
        for(size_t i = 0; i < r->channel_count; i++) {
            p[pos++] = r->channels[i];
            p[pos++] = 1U;
        }
    }
    if(r->rsn) {
        memcpy(p + pos, r->rsn->ie, r->rsn->rsne_length);
        pos += r->rsn->rsne_length;
    }
    if(r->phy_length) {
        memcpy(p + pos, r->phy, r->phy_length);
        pos += r->phy_length;
        pos = put_element(p, pos, 127U, extended, sizeof(extended));
    }
    if(r->rsn && r->rsn->ie_length > r->rsn->rsne_length) {
        memcpy(p + pos, r->rsn->ie + r->rsn->rsne_length, r->rsn->ie_length - r->rsn->rsne_length);
        pos += r->rsn->ie_length - r->rsn->rsne_length;
    }
    if(r->qos)
        pos = put_element(p, pos, 221U, wmm, sizeof(wmm));
    return (int) pos;
}

/* Directed at the one access point: it answers with a unicast probe response. */
int mt7921e_probe_build_request(void *frame, size_t capacity, const uint8_t source[6],
                                const uint8_t bssid[6], uint16_t sequence,
                                const void *ssid, size_t ssid_length,
                                const uint8_t *rates, size_t rates_length) {
    if(!ssid || !ssid_length || ssid_length > 32U || !rates || !rates_length ||
       rates_length > MT7921E_ASSOC_MAX_RATES ||
       capacity < HEADER_SIZE + 2U + ssid_length + 4U + rates_length ||
       header(frame, capacity, FC_PROBE_REQUEST, source, bssid, sequence) < 0)
        return -1;
    return (int) put_ssid_rates(frame, HEADER_SIZE, ssid, ssid_length, rates, rates_length);
}

int mt7921e_deauth_build(void *frame, size_t capacity, const uint8_t local[6], const uint8_t bssid[6],
                         uint16_t sequence, uint16_t reason) {
    if(capacity < MT7921E_DEAUTH_SIZE || header(frame, capacity, FC_DEAUTH, local, bssid, sequence) < 0)
        return -1;
    assoc_put16((uint8_t *) frame + 24, reason);
    return (int) MT7921E_DEAUTH_SIZE;
}

int mt7921e_action_build(void *frame, size_t capacity, const uint8_t local[6], const uint8_t bssid[6],
                         uint16_t sequence, int protect, const uint8_t *body, size_t length) {
    if(capacity < HEADER_SIZE + length ||
       header(frame, capacity, FC_ACTION | (protect ? FC_PROTECTED : 0U), local, bssid, sequence) < 0)
        return -1;
    memcpy((uint8_t *) frame + HEADER_SIZE, body, length);
    return (int) (HEADER_SIZE + length);
}

int mt7921e_wmm_parse(const uint8_t *ie, size_t length, mt7921e_edca_ac_t out[4]) {
    static const uint8_t prefix[] = { 0x00, 0x50, 0xf2, 2, 1, 1 };
    if(!ie || !out || length != 24U || memcmp(ie, prefix, sizeof(prefix)))
        return -1;
    mt7921e_edca_ac_t ac[4] = { 0 };
    unsigned seen = 0;
    for(unsigned i = 0; i < 4U; i++) {
        const uint8_t *p = ie + 8U + i * 4U;
        unsigned index = (p[0] >> 5) & 3U, min = p[1] & 15U, max = p[1] >> 4;
        if((seen & (1U << index)) || min > max || (p[0] & 15U) < 2U)
            return -1;
        seen |= 1U << index;
        ac[index].aifsn = p[0] & 15U;
        ac[index].acm = (p[0] & 16U) != 0;
        ac[index].cw_min = (uint16_t) ((1U << min) - 1U);
        ac[index].cw_max = (uint16_t) ((1U << max) - 1U);
        ac[index].txop = assoc_le16(p + 2);
    }
    memcpy(out, ac, sizeof(ac));
    return 0;
}

int mt7921e_assoc_parse_response(const void *frame, size_t length, const uint8_t local[6],
                                 const uint8_t bssid[6], mt7921e_assoc_response_t *out) {
    const uint8_t *p = frame;
    if(!out || length < 30U || response_header(p, length, FC_ASSOC_RESPONSE, local, bssid) < 0)
        return MT7921E_ASSOC_BAD_HEADER;
    memset(out, 0, sizeof(*out));
    out->capability = assoc_le16(p + 24);
    out->status_code = assoc_le16(p + 26);
    out->association_id = assoc_le16(p + 28) & 0x3fffU;
    if(!out->status_code && (!out->association_id || out->association_id > 2007U))
        return MT7921E_ASSOC_BAD_AID;

    /* The response need not repeat the RSN element of the beacon. */
    for(size_t pos = 30U; pos < length; ) {
        if(length - pos < 2U || p[pos + 1U] > length - pos - 2U)
            return MT7921E_ASSOC_TRUNCATED_IE;
        uint8_t id = p[pos], size = p[pos + 1U];
        const uint8_t *body = p + pos + 2U;
        pos += 2U + size;
        if(id == 48U) {
            mt7921e_rsn_info_t rsn = { 0 };
            mt7921e_rsn_parse(&rsn, id, body, size);
            if(out->has_rsn || !rsn.usable)
                return MT7921E_ASSOC_BAD_RSN;
            out->has_rsn = 1;
        } else if(id == 56U && size == 5U && body[0] == 3U) {
            out->comeback = assoc_le16(body + 1) | (uint32_t) assoc_le16(body + 3) << 16;
        } else if(id == 221U && mt7921e_wmm_parse(body, size, out->edca) == 0) {
            out->qos = 1;           /* accepted WMM, with all four categories */
        } else {
            mt7921e_phy_parse(&out->phy, id, body, size);
        }
    }
    return 0;
}
