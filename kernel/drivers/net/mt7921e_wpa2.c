/*
 * WPA2 EAPOL receive framing.
 *
 * This parser deliberately does not change connection state or trust a key
 * message. The handshake layer must verify replay counters and MICs before
 * accepting key material.
 */
#include <types.h>
#include <shared/string.h>
#include <drivers/net/mt7921e_wpa2.h>
#include <drivers/net/mt7921e_crypto.h>
#include <proc/spinlock.h>

#define FC_TYPE_MASK       0x000cU
#define FC_TYPE_DATA       0x0008U
#define FC_SUBTYPE_MASK    0x00f0U
#define FC_SUBTYPE_QOS     0x0080U
#define FC_TO_DS           0x0100U
#define FC_FROM_DS         0x0200U
#define FC_PROTECTED       0x4000U
#define FC_ORDER            0x8000U
#define EAPOL_ETHERTYPE    0x888eU
#define EAPOL_TYPE_KEY     3U
#define EAPOL_HEADER_SIZE  4U
#define EAPOL_KEY_FIXED    95U

static uint16_t get_le16(const uint8_t *p) {
    return (uint16_t) p[0] | ((uint16_t) p[1] << 8);
}

static uint16_t get_be16(const uint8_t *p) {
    return ((uint16_t) p[0] << 8) | p[1];
}

static uint64_t get_be64(const uint8_t *p) {
    uint64_t value = 0;
    for(unsigned i = 0; i < 8; i++)
        value = (value << 8) | p[i];
    return value;
}



int mt7921e_wpa2_validate_message1(
    const mt7921e_rsn_t *rsn, const mt7921e_eapol_key_t *key, int have_previous_replay,
    uint64_t previous_replay_counter, uint64_t *replay_counter,
    uint8_t anonce[32]) {
    if(replay_counter != NULL)
        *replay_counter = 0U;
    if(anonce != NULL)
        memset(anonce, 0, 32U);
    if(rsn == NULL || key == NULL || replay_counter == NULL || anonce == NULL ||
       (have_previous_replay != 0 && have_previous_replay != 1) ||
       key->eapol == NULL || key->eapol_length != EAPOL_HEADER_SIZE +
                                                   EAPOL_KEY_FIXED +
                                                   key->key_data_length ||
       key->eapol_version < 1U || key->eapol_version > 3U ||
       key->descriptor_type != 2U ||
       key->key_length != 16U || key->nonce == NULL)
        return -1;
    /*
     * M1 Key Data is not MIC-protected and carries at most a PMKID KDE,
     * which many APs send even for PSK. It is ignored, not rejected.
     */

    uint16_t info = key->key_info;
    /*
     * M1 is version | pairwise | ACK (0x008a for WPA2); Secure may be set when
     * the AP rekeys the PTK. Anything else (MIC, install, error) is not M1.
     */
    if((info & ~MT7921E_EAPOL_KEY_INFO_SECURE) !=
       (mt7921e_wpa2_key_version(rsn) | MT7921E_EAPOL_KEY_INFO_PAIRWISE | MT7921E_EAPOL_KEY_INFO_ACK))
        return -1;

    if(have_previous_replay &&
       key->replay_counter <= previous_replay_counter)
        return -1;

    uint8_t nonce_bits = 0;
    for(unsigned i = 0; i < 32U; i++)
        nonce_bits |= key->nonce[i];
    if(nonce_bits == 0U)
        return -1;

    memcpy(anonce, key->nonce, 32U);
    *replay_counter = key->replay_counter;
    return 0;
}

int mt7921e_wpa2_build_eapol_mpdu(
    void *output, size_t capacity,
    const uint8_t authenticator[6], const uint8_t supplicant[6],
    uint16_t sequence_number, const void *eapol, size_t eapol_length) {
    const size_t header_length = MT7921E_WPA2_80211_HEADER_SIZE;
    const size_t llc_length = MT7921E_WPA2_LLC_HEADER_SIZE;
    if(output == NULL || authenticator == NULL || supplicant == NULL ||
       eapol == NULL || eapol_length < EAPOL_HEADER_SIZE ||
       eapol_length > 0xffffU - header_length - llc_length ||
       capacity < header_length + llc_length + eapol_length ||
       sequence_number > 0x0fffU)
        return -1;

    const uint8_t *packet = (const uint8_t *) eapol;
    if(packet[0] < 1U || packet[0] > 3U || packet[1] != EAPOL_TYPE_KEY ||
       get_be16(packet + 2U) != eapol_length - EAPOL_HEADER_SIZE)
        return -1;

    uint8_t auth_bits = 0;
    uint8_t supp_bits = 0;
    for(unsigned i = 0; i < 6U; i++) {
        auth_bits |= authenticator[i];
        supp_bits |= supplicant[i];
    }
    if(auth_bits == 0U || supp_bits == 0U ||
       (authenticator[0] & 1U) != 0U || (supplicant[0] & 1U) != 0U ||
       memcmp(authenticator, supplicant, 6U) == 0)
        return -1;

    uint8_t *frame = (uint8_t *) output;
    memset(frame, 0, header_length + llc_length);
    frame[0] = 0x08U; /* Data */
    frame[1] = 0x01U; /* ToDS */
    memcpy(frame + 4U, authenticator, 6U); /* Addr1: AP receiver */
    memcpy(frame + 10U, supplicant, 6U);   /* Addr2: station transmitter */
    memcpy(frame + 16U, authenticator, 6U);/* Addr3: EAPOL destination */
    frame[22] = (uint8_t) (sequence_number << 4);
    frame[23] = (uint8_t) (sequence_number >> 4);

    static const uint8_t llc[MT7921E_WPA2_LLC_HEADER_SIZE] = {
        0xaaU, 0xaaU, 0x03U, 0x00U, 0x00U, 0x00U, 0x88U, 0x8eU
    };
    memcpy(frame + header_length, llc, sizeof(llc));
    memcpy(frame + header_length + llc_length, eapol, eapol_length);
    return (int) (header_length + llc_length + eapol_length);
}


/*
 * Complete the first station-side WPA2 transition. This deliberately stops
 * after M2: M3 must be MIC-verified and its encrypted key data unwrapped
 * before any pairwise/group key is installed or the controlled port is opened.
 */
int mt7921e_wpa2_process_message1(
    const mt7921e_rsn_t *rsn, const mt7921e_eapol_key_t *key,
    const uint8_t pmk[32], const uint8_t authenticator[6],
    const uint8_t supplicant[6], const uint8_t snonce[32],
    int have_previous_replay, uint64_t previous_replay_counter,
    uint16_t sequence_number,
    void *mpdu, size_t mpdu_capacity, uint64_t *replay_counter,
    uint8_t ptk[64]) {
    uint8_t anonce[32];
    uint8_t eapol[MT7921E_WPA2_EAPOL_M2_MAX];
    uint64_t accepted_replay = 0U;
    int frame_length = -1;

    if(mpdu != NULL && mpdu_capacity != 0U)
        memset(mpdu, 0, mpdu_capacity);
    if(replay_counter != NULL)
        *replay_counter = 0U;
    if(ptk != NULL)
        mt7921e_crypto_wipe(ptk, 64U);
    memset(anonce, 0, sizeof(anonce));
    memset(eapol, 0, sizeof(eapol));

    if(key == NULL || pmk == NULL || authenticator == NULL ||
       supplicant == NULL || snonce == NULL || mpdu == NULL || replay_counter == NULL ||
       ptk == NULL || mpdu_capacity < MT7921E_WPA2_M2_MPDU_MAX ||
       sequence_number > 0x0fffU)
        goto out;

    if(mt7921e_wpa2_validate_message1(rsn, key, have_previous_replay,
                                      previous_replay_counter,
                                      &accepted_replay, anonce) < 0)
        goto out;

    int eapol_length = mt7921e_wpa2_build_message2(
        rsn, pmk, authenticator, supplicant, anonce, snonce, accepted_replay, eapol, ptk);
    if(eapol_length < 0)
        goto out;

    frame_length = mt7921e_wpa2_build_eapol_mpdu(
        mpdu, mpdu_capacity, authenticator, supplicant,
        sequence_number, eapol, (size_t)eapol_length);
    if(frame_length < 0) {
        frame_length = -1;
        goto out;
    }

    *replay_counter = accepted_replay;

out:
    if(frame_length < 0) {
        if(mpdu != NULL && mpdu_capacity != 0U)
            mt7921e_crypto_wipe(mpdu, mpdu_capacity);
        if(replay_counter != NULL)
            *replay_counter = 0U;
        if(ptk != NULL)
            mt7921e_crypto_wipe(ptk, 64U);
    }
    mt7921e_crypto_wipe(anonce, sizeof(anonce));
    mt7921e_crypto_wipe(eapol, sizeof(eapol));
    return frame_length;
}


int mt7921e_wpa2_parse_rx_key(const void *mpdu, size_t mpdu_length,
                              mt7921e_eapol_key_t *key) {
    if(key == NULL)
        return -1;
    memset(key, 0, sizeof(*key));
    if(mpdu == NULL || mpdu_length < 24U)
        return -1;

    const uint8_t *frame = (const uint8_t *) mpdu;
    uint16_t fc = get_le16(frame);
    if((fc & 0x0003U) != 0 || (fc & FC_TYPE_MASK) != FC_TYPE_DATA)
        return 0;

    unsigned to_ds = (fc & FC_TO_DS) != 0;
    unsigned from_ds = (fc & FC_FROM_DS) != 0;
    if(!from_ds || to_ds)
        return 0; /* Only AP -> station direction is accepted here. */
    if(fc & FC_PROTECTED)
        return 0; /* EAPOL handshake messages are not CCMP protected. */

    unsigned subtype = fc & FC_SUBTYPE_MASK;
    size_t header_length = 24U;
    if(to_ds && from_ds)
        header_length += 6U;
    if(subtype & FC_SUBTYPE_QOS)
        header_length += 2U;
    if((fc & FC_ORDER) && (subtype & FC_SUBTYPE_QOS))
        header_length += 4U;
    if(header_length > mpdu_length)
        return -1;

    /* LLC/SNAP: AA AA 03 00 00 00, EtherType 0x888e. */
    if(mpdu_length - header_length < 8U)
        return 0;
    const uint8_t *llc = frame + header_length;
    if(llc[0] != 0xaa || llc[1] != 0xaa || llc[2] != 0x03 ||
       llc[3] != 0x00 || llc[4] != 0x00 || llc[5] != 0x00 ||
       get_be16(llc + 6U) != EAPOL_ETHERTYPE)
        return 0;

    const uint8_t *eapol = llc + 8U;
    size_t available = mpdu_length - header_length - 8U;
    if(available < EAPOL_HEADER_SIZE)
        return -1;
    uint16_t body_length = get_be16(eapol + 2U);
    if((size_t) body_length > available - EAPOL_HEADER_SIZE)
        return -1;
    if(eapol[1] != EAPOL_TYPE_KEY)
        return 0;
    if(eapol[0] < 1U || eapol[0] > 3U)
        return -1;
    if(body_length < EAPOL_KEY_FIXED)
        return -1;

    const uint8_t *body = eapol + EAPOL_HEADER_SIZE;
    uint16_t key_data_length = get_be16(body + 93U);
    if((size_t) key_data_length != (size_t) body_length - EAPOL_KEY_FIXED)
        return -1;

    key->eapol = eapol;
    key->eapol_length = EAPOL_HEADER_SIZE + body_length;
    key->eapol_version = eapol[0];
    if(body[0] != 2U) /* RSN (WPA2) key descriptor. */
        return 0;
    key->descriptor_type = body[0];
    key->key_info = get_be16(body + 1U);
    key->key_length = get_be16(body + 3U);
    key->replay_counter = get_be64(body + 5U);
    key->nonce = body + 13U;
    key->key_iv = body + 45U;
    key->key_rsc = body + 61U;
    key->key_id = body + 69U;
    key->mic = body + 77U;
    key->key_data = body + EAPOL_KEY_FIXED;
    key->key_data_length = key_data_length;
    return 1;
}


/*
 * EAPOL-Key frames are copied out of the DMA-owned RX buffer before it is
 * reused. The queue is deliberately small and never overwrites an older
 * handshake message; a full queue is reported to the caller.
 */
typedef struct {
    size_t length;
    uint8_t data[MT7921E_WPA2_RX_FRAME_MAX];
} mt7921e_wpa2_rx_slot_t;

static mt7921e_wpa2_rx_slot_t mt7921e_wpa2_rx_queue[MT7921E_WPA2_RX_QUEUE_DEPTH];
static unsigned mt7921e_wpa2_rx_head;
static unsigned mt7921e_wpa2_rx_tail;
static unsigned mt7921e_wpa2_rx_count;
static spinlock_t mt7921e_wpa2_rx_lock = SPINLOCK_INIT("mt7921e EAPOL RX");
#define MT7921E_WPA2_RX_LOCK() spin_lock_irqsave(&mt7921e_wpa2_rx_lock)
#define MT7921E_WPA2_RX_UNLOCK(flags) spin_unlock_irqrestore(&mt7921e_wpa2_rx_lock, (flags))

int mt7921e_wpa2_rx_enqueue(const void *mpdu, size_t mpdu_length) {
    mt7921e_eapol_key_t parsed;
    if(mpdu == NULL || mpdu_length == 0U ||
       mpdu_length > MT7921E_WPA2_RX_FRAME_MAX)
        return -1;

    int parsed_result = mt7921e_wpa2_parse_rx_key(mpdu, mpdu_length, &parsed);
    if(parsed_result <= 0)
        return parsed_result;

    uint64_t flags = MT7921E_WPA2_RX_LOCK();
    if(mt7921e_wpa2_rx_count == MT7921E_WPA2_RX_QUEUE_DEPTH) {
        MT7921E_WPA2_RX_UNLOCK(flags);
        return -1;
    }

    mt7921e_wpa2_rx_slot_t *slot =
        &mt7921e_wpa2_rx_queue[mt7921e_wpa2_rx_tail];
    memcpy(slot->data, mpdu, mpdu_length);
    slot->length = mpdu_length;
    mt7921e_wpa2_rx_tail =
        (mt7921e_wpa2_rx_tail + 1U) % MT7921E_WPA2_RX_QUEUE_DEPTH;
    mt7921e_wpa2_rx_count++;
    MT7921E_WPA2_RX_UNLOCK(flags);
    return 1;
}

int mt7921e_wpa2_rx_dequeue(void *mpdu, size_t capacity, size_t *mpdu_length) {
    if(mpdu_length != NULL)
        *mpdu_length = 0U;
    if(mpdu == NULL || mpdu_length == NULL)
        return -1;

    uint64_t flags = MT7921E_WPA2_RX_LOCK();
    if(mt7921e_wpa2_rx_count == 0U) {
        MT7921E_WPA2_RX_UNLOCK(flags);
        return 0;
    }

    mt7921e_wpa2_rx_slot_t *slot =
        &mt7921e_wpa2_rx_queue[mt7921e_wpa2_rx_head];
    *mpdu_length = slot->length;
    if(capacity < slot->length) {
        MT7921E_WPA2_RX_UNLOCK(flags);
        return -2; /* Keep the frame queued so the worker can retry. */
    }

    memcpy(mpdu, slot->data, slot->length);
    memset(slot->data, 0, slot->length);
    slot->length = 0U;
    mt7921e_wpa2_rx_head =
        (mt7921e_wpa2_rx_head + 1U) % MT7921E_WPA2_RX_QUEUE_DEPTH;
    mt7921e_wpa2_rx_count--;
    MT7921E_WPA2_RX_UNLOCK(flags);
    return 1;
}

void mt7921e_wpa2_rx_queue_clear(void) {
    uint64_t flags = MT7921E_WPA2_RX_LOCK();
    for(unsigned i = 0; i < MT7921E_WPA2_RX_QUEUE_DEPTH; i++) {
        memset(mt7921e_wpa2_rx_queue[i].data, 0,
               sizeof(mt7921e_wpa2_rx_queue[i].data));
        mt7921e_wpa2_rx_queue[i].length = 0U;
    }
    mt7921e_wpa2_rx_head = 0U;
    mt7921e_wpa2_rx_tail = 0U;
    mt7921e_wpa2_rx_count = 0U;
    MT7921E_WPA2_RX_UNLOCK(flags);
}


/*
 * Message 4, and message 2 of the group key handshake, confirm that the keys
 * are installed: the caller has validated the message with them before.
 */
static int build_key_reply(
    const mt7921e_rsn_t *rsn, uint16_t key_info, const uint8_t kck[16], const uint8_t authenticator[6],
    const uint8_t supplicant[6], uint64_t replay_counter,
    uint16_t sequence_number, void *mpdu, size_t mpdu_capacity) {
    uint8_t eapol[MT7921E_WPA2_M4_EAPOL_SIZE];
    int result = -1;

    memset(eapol, 0, sizeof(eapol));
    if(mpdu != NULL && mpdu_capacity != 0U)
        mt7921e_crypto_wipe(mpdu, mpdu_capacity);
    if(rsn == NULL || kck == NULL || authenticator == NULL || supplicant == NULL ||
       mpdu == NULL || mpdu_capacity < MT7921E_WPA2_M4_MPDU_MAX ||
       sequence_number > 0x0fffU)
        goto out;

    uint8_t auth_bits = 0U, supp_bits = 0U;
    for(unsigned i = 0; i < 6U; i++) {
        auth_bits |= authenticator[i];
        supp_bits |= supplicant[i];
    }
    if(auth_bits == 0U || supp_bits == 0U ||
       (authenticator[0] & 1U) != 0U || (supplicant[0] & 1U) != 0U ||
       memcmp(authenticator, supplicant, 6U) == 0)
        goto out;

    eapol[0] = 2U;
    eapol[1] = 3U;
    eapol[2] = 0U;
    eapol[3] = 95U;
    eapol[4] = 2U;
    key_info |= mt7921e_wpa2_key_version(rsn);
    eapol[5] = (uint8_t)(key_info >> 8);
    eapol[6] = (uint8_t)key_info;
    eapol[7] = 0U; /* The key length is zero. */
    eapol[8] = 0U;
    for(unsigned i = 0; i < 8U; i++)
        eapol[9U + i] = (uint8_t)(replay_counter >> (56U - 8U * i));
    if(mt7921e_wpa2_eapol_mic(rsn, kck, eapol, sizeof(eapol),
                              eapol + 4U + 77U) < 0)
        goto out;

    result = mt7921e_wpa2_build_eapol_mpdu(
        mpdu, mpdu_capacity, authenticator, supplicant,
        sequence_number, eapol, sizeof(eapol));
    if(result < 0) {
        result = -1;
        goto out;
    }

out:
    if(result < 0 && mpdu != NULL && mpdu_capacity != 0U)
        mt7921e_crypto_wipe(mpdu, mpdu_capacity);
    mt7921e_crypto_wipe(eapol, sizeof(eapol));
    return result;
}

int mt7921e_wpa2_build_message4(
    const mt7921e_rsn_t *rsn, const uint8_t kck[16], const uint8_t authenticator[6],
    const uint8_t supplicant[6], uint64_t replay_counter,
    uint16_t sequence_number, void *mpdu, size_t mpdu_capacity) {
    return build_key_reply(rsn, MT7921E_EAPOL_KEY_INFO_PAIRWISE | MT7921E_EAPOL_KEY_INFO_MIC |
                           MT7921E_EAPOL_KEY_INFO_SECURE, kck, authenticator, supplicant,
                           replay_counter, sequence_number, mpdu, mpdu_capacity);
}

int mt7921e_wpa2_build_group_message2(
    const mt7921e_rsn_t *rsn, const uint8_t kck[16], const uint8_t authenticator[6],
    const uint8_t supplicant[6], uint64_t replay_counter,
    uint16_t sequence_number, void *mpdu, size_t mpdu_capacity) {
    int length = build_key_reply(rsn, MT7921E_EAPOL_KEY_INFO_MIC | MT7921E_EAPOL_KEY_INFO_SECURE,
                                 kck, authenticator, supplicant, replay_counter,
                                 sequence_number, mpdu, mpdu_capacity);
    if(length > 0)
        ((uint8_t *)mpdu)[1] |= 0x40U; /* the pairwise key is in use by now */
    return length;
}

/*
 * M3: pairwise | install | ack | MIC | encrypted key data. Secure is set by
 * RSN authenticators but not required; error/request/SMK must be 0. Message 1
 * of the group key handshake is the same without pairwise and install.
 */
#define MT7921E_WPA2_M3_KEY_INFO 0x11c8U
#define MT7921E_WPA2_GROUP_KEY_INFO 0x1180U
#define MT7921E_WPA2_KEY_INFO_MASK 0x3dcfU
#define MT7921E_WPA2_EAPOL_MIC_OFFSET 81U
#define MT7921E_WPA2_M3_EAPOL_MAX 1024U
#define MT7921E_WPA2_M3_WRAPPED_MAX 256U

static int validate_key_message(const mt7921e_rsn_t *rsn, const mt7921e_eapol_key_t *key,
                                uint16_t key_info, const uint8_t kck[16],
                                uint64_t previous_replay) {
    uint8_t packet[MT7921E_WPA2_M3_EAPOL_MAX];
    if(rsn == NULL || key == NULL || kck == NULL ||
       key->eapol == NULL || key->nonce == NULL ||
       key->mic == NULL || key->key_data == NULL ||
       key->eapol_length < 4U + EAPOL_KEY_FIXED + 8U ||
       key->eapol_length > sizeof(packet) ||
       key->eapol_version < 1U || key->eapol_version > 3U ||
       key->descriptor_type != 2U ||
       (key->key_info & MT7921E_WPA2_KEY_INFO_MASK) !=
           (key_info | mt7921e_wpa2_key_version(rsn)) ||
       key->replay_counter <= previous_replay ||
       key->key_data_length == 0U ||
       (key->key_data_length & 7U) != 0U ||
       key->key_data_length > MT7921E_WPA2_M3_WRAPPED_MAX ||
       key->eapol_length != 4U + EAPOL_KEY_FIXED + key->key_data_length ||
       key->mic != key->eapol + MT7921E_WPA2_EAPOL_MIC_OFFSET ||
       key->key_data != key->eapol + 4U + EAPOL_KEY_FIXED ||
       get_be16(key->eapol + 2U) != key->eapol_length - 4U ||
       get_be16(key->eapol + 4U + 93U) != key->key_data_length)
        return -1;

    memcpy(packet, key->eapol, key->eapol_length);
    memset(packet + MT7921E_WPA2_EAPOL_MIC_OFFSET, 0, 16U);
    int valid = mt7921e_wpa2_eapol_mic_verify(
        rsn, kck, packet, key->eapol_length, key->mic) == 0;
    mt7921e_crypto_wipe(packet, sizeof(packet));
    return valid ? 0 : -1;
}

int mt7921e_wpa2_validate_message3(const mt7921e_rsn_t *rsn, const mt7921e_eapol_key_t *key,
                                  const uint8_t kck[16],
                                  const uint8_t expected_anonce[32],
                                  uint64_t previous_replay) {
    if(key == NULL || key->nonce == NULL || expected_anonce == NULL || key->key_length != 16U ||
       memcmp(key->nonce, expected_anonce, 32U) != 0)
        return -1;
    return validate_key_message(rsn, key, MT7921E_WPA2_M3_KEY_INFO, kck, previous_replay);
}

int mt7921e_wpa2_validate_group_message1(const mt7921e_rsn_t *rsn, const mt7921e_eapol_key_t *key,
                                         const uint8_t kck[16], uint64_t previous_replay) {
    return validate_key_message(rsn, key, MT7921E_WPA2_GROUP_KEY_INFO, kck, previous_replay);
}

static uint64_t get_le48(const uint8_t *p) {
    uint64_t value = 0;
    for(unsigned i = 6U; i > 0U; i--)
        value = value << 8 | p[i - 1U];
    return value;
}

/* One element (or KDE) of the unwrapped key data; -1 when it must not be there. */
static int take_key_element(mt7921e_wpa2_keys_t *keys, const uint8_t *ie, size_t total,
                            const mt7921e_rsn_info_t *ap) {
    static const uint8_t kde[3] = { 0x00U, 0x0fU, 0xacU };
    if(ap != NULL && ie[0] == 48U) {
        /* A beacon is not authenticated: one that offered less than the access
         * point really has would be an attack on the choice made from it. */
        keys->rsne_checked = total == ap->rsne_length && memcmp(ie, ap->rsne, total) == 0;
        return keys->rsne_checked ? 0 : -1;
    }
    if(ap != NULL && ie[0] == 244U)
        return total == ap->rsnxe_length && memcmp(ie, ap->rsnxe, total) == 0 ? 0 : -1;
    if(ie[0] != 0xddU || total < 6U || memcmp(ie + 2, kde, sizeof(kde)) != 0)
        return 0; /* vendor elements: authentic, but not needed here */
    if(ie[5] == 1U) {
        /* GTK KDE: key id and TX bit, reserved, 16-byte CCMP group key. */
        if(total != 24U || (ie[6] & 0xf8U) != 0U || ie[7] != 0U || keys->has_gtk)
            return -1;
        keys->gtk_id = ie[6] & 0x03U;
        memcpy(keys->gtk, ie + 8U, 16U);
        keys->has_gtk = 1U;
    } else if(ie[5] == 9U) {
        /* IGTK KDE: key id (4 or 5), packet number, key. */
        unsigned id = get_le16(ie + 6U);
        if(total != 30U || id < 4U || id > 5U || keys->has_igtk)
            return -1;
        keys->igtk_id = (uint8_t)id;
        keys->igtk_pn = get_le48(ie + 8U);
        memcpy(keys->igtk, ie + 14U, 16U);
        keys->has_igtk = 1U;
    }
    return 0;
}

/* Caller must first validate the message. */
int mt7921e_wpa2_extract_keys(const mt7921e_eapol_key_t *key, const uint8_t kek[16],
                              const mt7921e_rsn_info_t *ap, mt7921e_wpa2_keys_t *keys) {
    uint8_t plaintext[MT7921E_WPA2_M3_WRAPPED_MAX - 8U];
    size_t plaintext_length = 0U;
    int result = -1;

    if(keys != NULL) memset(keys, 0, sizeof(*keys));
    if(key == NULL || kek == NULL || keys == NULL ||
       key->key_data == NULL || key->key_data_length < 24U ||
       key->key_data_length > MT7921E_WPA2_M3_WRAPPED_MAX ||
       (key->key_data_length & 7U) != 0U)
        return -1;

    if(mt7921e_aes128_key_unwrap(kek, key->key_data,
                                  key->key_data_length,
                                  plaintext, sizeof(plaintext),
                                  &plaintext_length) < 0)
        goto out;

    size_t offset = 0U;
    while(offset < plaintext_length) {
        size_t remaining = plaintext_length - offset;
        /* WPA key-data padding: 0xdd followed only by zero octets. */
        if(plaintext[offset] == 0xddU && (remaining < 2U || plaintext[offset + 1U] == 0U)) {
            uint8_t padding_bits = 0U;
            for(size_t i = offset + 1U; i < plaintext_length; i++)
                padding_bits |= plaintext[i];
            if(padding_bits != 0U) goto out;
            break;
        }
        if(remaining < 2U) goto out;
        size_t total = plaintext[offset + 1U] + 2U;
        if(total > remaining || take_key_element(keys, plaintext + offset, total, ap) < 0)
            goto out;
        offset += total;
    }
    keys->gtk_pn = get_le48(key->key_rsc);
    if(keys->has_gtk && (ap == NULL || keys->rsne_checked))
        result = 0;

out:
    if(result < 0)
        mt7921e_crypto_wipe(keys, sizeof(*keys));
    mt7921e_crypto_wipe(plaintext, sizeof(plaintext));
    return result;
}
