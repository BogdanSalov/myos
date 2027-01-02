/*
 * WPA2 of the MT7921 driver: frames, keys, CCMP and the handshake of kernel/drivers/net/
 * mt7921e_*.c. Run by test/wifi-host-test.sh
 */

#include <string.h>
#include <drivers/net/mt7921e_crypto.h>
#include <drivers/net/mt7921e_ccmp.h>
#include <drivers/net/mt7921e_link.h>
#include <drivers/net/mt7921e_wpa2.h>
#include <drivers/net/mt7921e_tx.h>
#include <drivers/net/mt7921e_assoc.h>
#include <drivers/net/mt7921e_ba.h>
#include <drivers/net/mt7921e_mcu_sta.h>
#include <drivers/net/mt7921e_mcu.h>
#include <drivers/net/mt7921e_resources.h>
#include <drivers/net/mt7921e_net.h>
#include <proc/spinlock.h>

int printf(const char *format, ...);
void *malloc(size_t size);
void free(void *memory);
void *kmalloc(size_t size) { return malloc(size); }
void kfree(void *memory) { free(memory); }

/* Message 2 with the 22 bytes of the WPA2 RSNE. */
#define WPA2_M2_SIZE (99U + 22U)

static int failed;

static void check(const char *what, int ok) {
    if(!ok) {
        printf("%s: FAILED\n", what);
        failed++;
    }
}

// One thread: a lock that is taken twice would never be free again
uint64_t spin_lock_irqsave(spinlock_t *lock) {
    check("the lock is free", !lock->locked);
    lock->locked = 1;
    return 0;
}

void spin_unlock_irqrestore(spinlock_t *lock, uint64_t flags) {
    (void) flags;
    lock->locked = 0;
}

static int decode_hex(const char *hex, uint8_t *out, size_t length) {
    for(size_t i = 0; i < length; i++) {
        unsigned value = 0;
        for(unsigned j = 0; j < 2; j++) {
            char c = hex[i * 2U + j];
            unsigned digit;
            if(c >= '0' && c <= '9')
                digit = (unsigned) (c - '0');
            else if(c >= 'a' && c <= 'f')
                digit = (unsigned) (c - 'a' + 10);
            else if(c >= 'A' && c <= 'F')
                digit = (unsigned) (c - 'A' + 10);
            else
                return -1;
            value = (value << 4) | digit;
        }
        out[i] = (uint8_t) value;
    }
    return 0;
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) |
           ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

int main(void) {
    uint8_t net_bssid[6]={0x02,0x10,0x20,0x30,0x40,0x50};
    uint8_t net_station[6]={0x02,0x60,0x70,0x80,0x90,0xa0};
    uint8_t net_peer[6]={0x02,0xb0,0xc0,0xd0,0xe0,0xf0};
    uint8_t ethernet[64]={0}, net_frame[96]={0}, restored[64]={0};
    size_t net_frame_len=0U, restored_len=0U;
    memcpy(ethernet,net_peer,6U);
    memcpy(ethernet+6U,net_station,6U);
    ethernet[12]=0x08U; ethernet[13]=0x00U;
    for(unsigned i=14U;i<34U;i++) ethernet[i]=(uint8_t)(i*3U);
    int ethernet_to_qos =
        mt7921e_net_ethernet_to_mpdu(ethernet,34U,net_bssid,net_station,
            1U,5U,0x123U,1,net_frame,sizeof(net_frame),&net_frame_len)==0 &&
        net_frame_len==26U+8U+20U &&
        net_frame[0]==0x88U && net_frame[1]==0x41U &&
        memcmp(net_frame+4U,net_bssid,6U)==0 &&
        memcmp(net_frame+10U,net_station,6U)==0 &&
        memcmp(net_frame+16U,net_peer,6U)==0 &&
        net_frame[22U]==0x30U && net_frame[23U]==0x12U &&
        net_frame[24U]==5U && net_frame[25U]==0U &&
        memcmp(net_frame+26U,"\xaa\xaa\x03\x00\x00\x00\x08\x00",8U)==0 &&
        memcmp(net_frame+34U,ethernet+14U,20U)==0;
    check("MT7921 Ethernet-to-QoS 802.11 encapsulation",ethernet_to_qos);

    uint8_t rx_net_frame[64]={0};
    rx_net_frame[0]=0x88U; rx_net_frame[1]=0x02U; /* QoS data, FromDS, unprotected */
    memcpy(rx_net_frame+4U,net_station,6U);
    memcpy(rx_net_frame+10U,net_bssid,6U);
    memcpy(rx_net_frame+16U,net_peer,6U);
    rx_net_frame[22U]=0x10U; rx_net_frame[23U]=0U;
    rx_net_frame[24U]=0U; rx_net_frame[25U]=0U;
    memcpy(rx_net_frame+26U,"\xaa\xaa\x03\x00\x00\x00\x08\x00",8U);
    for(unsigned i=0U;i<20U;i++) rx_net_frame[34U+i]=(uint8_t)(0xf0U-i);
    int qos_to_ethernet =
        mt7921e_net_mpdu_to_ethernet(rx_net_frame,54U,net_bssid,net_station,
            restored,sizeof(restored),&restored_len)==0 &&
        restored_len==34U &&
        memcmp(restored,net_station,6U)==0 &&
        memcmp(restored+6U,net_peer,6U)==0 &&
        restored[12U]==0x08U && restored[13U]==0x00U &&
        memcmp(restored+14U,rx_net_frame+34U,20U)==0;
    check("MT7921 QoS 802.11 decapsulation to Ethernet-II",qos_to_ethernet);

    uint8_t invalid_eth[64];
    memcpy(invalid_eth,ethernet,sizeof(invalid_eth));
    invalid_eth[6U]^=1U;
    int spoof_rejected =
        mt7921e_net_ethernet_to_mpdu(invalid_eth,34U,net_bssid,net_station,
            0U,0U,1U,1,net_frame,sizeof(net_frame),&net_frame_len)<0;
    check("MT7921 Ethernet TX rejects a forged source MAC",spoof_rejected);

    rx_net_frame[1]|=0x04U; /* More Fragments */
    int fragment_rejected =
        mt7921e_net_mpdu_to_ethernet(rx_net_frame,54U,net_bssid,net_station,
            restored,sizeof(restored),&restored_len)<0;
    check("MT7921 Ethernet RX rejects fragmented MPDUs",fragment_rejected);
    rx_net_frame[1]&=(uint8_t)~0x04U;
    rx_net_frame[24U]=0x80U; /* QoS Control bit 7: A-MSDU present */
    int amsdu_rejected =
        mt7921e_net_mpdu_to_ethernet(rx_net_frame,54U,net_bssid,net_station,
            restored,sizeof(restored),&restored_len)<0;
    check("MT7921 Ethernet RX rejects unsupported A-MSDU",amsdu_rejected);
    mt7921e_crypto_wipe(ethernet,sizeof(ethernet));
    mt7921e_crypto_wipe(net_frame,sizeof(net_frame));
    mt7921e_crypto_wipe(restored,sizeof(restored));
    mt7921e_crypto_wipe(rx_net_frame,sizeof(rx_net_frame));
    mt7921e_crypto_wipe(invalid_eth,sizeof(invalid_eth));
    static const char pmk_hex[] =
        "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e";
    uint8_t pmk[MT7921E_WPA2_PMK_SIZE];
    uint8_t expected_pmk[MT7921E_WPA2_PMK_SIZE];
    int vector_ok = decode_hex(pmk_hex, expected_pmk, sizeof(expected_pmk)) == 0 &&
        mt7921e_wpa2_derive_pmk("password", 8, "IEEE", 4, pmk) == 0 &&
        memcmp(pmk, expected_pmk, sizeof(pmk)) == 0;
    check("WPA2 PBKDF2-HMAC-SHA1 known vector", vector_ok);

    memset(pmk, 0xa5, sizeof(pmk));
    int invalid_ok = mt7921e_wpa2_derive_pmk("short", 5, "IEEE", 4, pmk) < 0;
    for(size_t i = 0; i < sizeof(pmk); i++)
        invalid_ok = invalid_ok && pmk[i] == 0;
    check("WPA2 rejects short passphrase and clears output", invalid_ok);

    uint8_t test_pmk[32], aa[6], spa[6], anonce[32], snonce[32];
    uint8_t ptk[MT7921E_WPA2_PTK_SIZE], expected_ptk[MT7921E_WPA2_PTK_SIZE];
    for(unsigned i = 0; i < sizeof(test_pmk); i++)
        test_pmk[i] = (uint8_t) i;
    if(decode_hex("001122334455", aa, sizeof(aa)) < 0 ||
       decode_hex("66778899aabb", spa, sizeof(spa)) < 0)
        vector_ok = 0;
    for(unsigned i = 0; i < sizeof(anonce); i++) {
        anonce[i] = (uint8_t) i;
        snonce[i] = (uint8_t) (i + 32U);
    }
    static const char ptk_hex[] =
        "79c315817da2ce917e3264eeac39f908edafe78205ab10e5fa4d85505235f696"
        "ad89092024c34524f07b21e1f7baf3b476e2b3f064f810eb140708be968d02f3";
    int ptk_ok = decode_hex(ptk_hex, expected_ptk, sizeof(expected_ptk)) == 0 &&
        mt7921e_wpa2_derive_ptk(&mt7921e_rsn_wpa2, test_pmk, aa, spa, anonce, snonce, ptk) == 0 &&
        memcmp(ptk, expected_ptk, sizeof(ptk)) == 0;
    check("WPA2 PRF-512 PTK known vector", ptk_ok);
    int ordering_ok =
        mt7921e_wpa2_derive_ptk(&mt7921e_rsn_wpa2, test_pmk, spa, aa, snonce, anonce, ptk) == 0 &&
        memcmp(ptk, expected_ptk, sizeof(ptk)) == 0;
    check("WPA2 PTK is independent of input ordering", ordering_ok);

    uint8_t mic[16], expected_mic[16];
    static const char mic_hex[] = "8f7dbf60410e0f22e3c8469be296671c";
    static const char eapol[] = "test EAPOL frame";
    int mic_ok = decode_hex(mic_hex, expected_mic, sizeof(expected_mic)) == 0 &&
        mt7921e_wpa2_eapol_mic(&mt7921e_rsn_wpa2, ptk, eapol, sizeof(eapol) - 1U, mic) == 0 &&
        memcmp(mic, expected_mic, sizeof(mic)) == 0 &&
        mt7921e_wpa2_eapol_mic_verify(&mt7921e_rsn_wpa2, ptk, eapol, sizeof(eapol) - 1U,
                                      expected_mic) == 0;
    check("WPA2 EAPOL-Key HMAC-SHA1-128 MIC", mic_ok);

    uint8_t m2[MT7921E_WPA2_EAPOL_M2_MAX];
    uint8_t m2_ptk[MT7921E_WPA2_PTK_SIZE];
    const uint64_t m1_replay = 0x0102030405060708ULL;
    int m2_length = mt7921e_wpa2_build_message2(
        &mt7921e_rsn_wpa2, test_pmk, aa, spa, anonce, snonce, m1_replay, m2, m2_ptk);
    uint8_t m2_mic[16];
    memcpy(m2_mic, m2 + 4U + 77U, sizeof(m2_mic));
    uint8_t m2_check[WPA2_M2_SIZE];
    memcpy(m2_check, m2, sizeof(m2_check));
    memset(m2_check + 4U + 77U, 0, sizeof(m2_mic));
    static const uint8_t replay_bytes[8] =
        {1U,2U,3U,4U,5U,6U,7U,8U};
    int m2_ok = m2_length == (int) WPA2_M2_SIZE &&
        memcmp(m2_ptk, expected_ptk, sizeof(m2_ptk)) == 0 &&
        m2[0] == 2U && m2[1] == 3U && m2[2] == 0U && m2[3] == 117U &&
        m2[4] == 2U && m2[5] == 1U && m2[6] == 0x0aU &&
        m2[7] == 0U && m2[8] == 0U &&
        m2[4U + 93U] == 0U && m2[4U + 94U] == 22U &&
        memcmp(m2 + 4U + 95U, mt7921e_rsn_wpa2.ie,
               22U) == 0 &&
        memcmp(m2 + 4U + 5U, replay_bytes, sizeof(replay_bytes)) == 0 &&
        memcmp(m2 + 4U + 13U, snonce, sizeof(snonce)) == 0 &&
        mt7921e_wpa2_eapol_mic_verify(&mt7921e_rsn_wpa2, m2_ptk, m2_check, sizeof(m2_check),
                                      m2_mic) == 0;
    check("WPA2 message 2 builder, PTK and MIC", m2_ok);

    uint8_t m2_mpdu[MT7921E_WPA2_80211_HEADER_SIZE +
                    MT7921E_WPA2_LLC_HEADER_SIZE +
                    WPA2_M2_SIZE];
    uint8_t m2_txd[MT7921E_TXD_SIZE];
    int m2_mpdu_length = mt7921e_wpa2_build_eapol_mpdu(
        m2_mpdu, sizeof(m2_mpdu), aa, spa, 0x123U, m2, WPA2_M2_SIZE);
    int m2_tx_ready = m2_mpdu_length == (int) sizeof(m2_mpdu) &&
        m2_mpdu[0] == 0x08U && m2_mpdu[1] == 0x01U &&
        memcmp(m2_mpdu + 4U, aa, 6U) == 0 &&
        memcmp(m2_mpdu + 10U, spa, 6U) == 0 &&
        memcmp(m2_mpdu + 16U, aa, 6U) == 0 &&
        m2_mpdu[22] == 0x30U && m2_mpdu[23] == 0x12U &&
        mt7921e_txwi_build(m2_txd, m2_mpdu, sizeof(m2_mpdu),
                           &(mt7921e_tx_info_t){.wlan_index=0x13U,.own_mac_index=3U}) == 0;
    check("WPA2 message 2 802.11 ToDS encapsulation and TXD", m2_tx_ready);
    int m2_bad_sequence = mt7921e_wpa2_build_eapol_mpdu(
        m2_mpdu, sizeof(m2_mpdu), aa, spa, 0x1000U, m2, WPA2_M2_SIZE) < 0;
    check("WPA2 EAPOL MPDU rejects invalid sequence number",
          m2_bad_sequence);

    memset(m2, 0xa5, sizeof(m2));
    int m2_reject_zero_nonce = mt7921e_wpa2_build_message2(
        &mt7921e_rsn_wpa2, test_pmk, aa, spa, anonce, (const uint8_t[32]){0},
        m1_replay, m2, m2_ptk) < 0;
    int m2_cleared = 1;
    for(size_t i = 0; i < sizeof(m2); i++)
        m2_cleared = m2_cleared && m2[i] == 0;
    check("WPA2 message 2 rejects zero SNonce and clears secrets",
          m2_reject_zero_nonce && m2_cleared);

    /* Rebuild the valid packet after the negative test wiped its output. */
    m2_length = mt7921e_wpa2_build_message2(
        &mt7921e_rsn_wpa2, test_pmk, aa, spa, anonce, snonce, m1_replay, m2, m2_ptk);

    mic[0] ^= 1U;
    int reject_ok = mt7921e_wpa2_eapol_mic_verify(
        &mt7921e_rsn_wpa2, ptk, eapol, sizeof(eapol) - 1U, mic) < 0;
    check("WPA2 EAPOL MIC rejects tampering", reject_ok);

    /*
     * Synthetic AP->station QoS data MPDU containing a minimal RSN EAPOL-Key.
     * This validates framing/length handling only; it is not a handshake.
     */
    uint8_t mpdu[26U + 8U + 4U + 95U];
    memset(mpdu, 0, sizeof(mpdu));
    mpdu[0] = 0x88; /* QoS data */
    mpdu[1] = 0x02; /* FromDS */
    mpdu[26] = 0xaa; mpdu[27] = 0xaa; mpdu[28] = 0x03;
    mpdu[29] = 0x00; mpdu[30] = 0x00; mpdu[31] = 0x00;
    mpdu[32] = 0x88; mpdu[33] = 0x8e;
    size_t eapol_offset = 26U + 8U;
    mpdu[eapol_offset + 0U] = 2U; /* EAPOL version */
    mpdu[eapol_offset + 1U] = 3U; /* EAPOL-Key */
    mpdu[eapol_offset + 2U] = 0U;
    mpdu[eapol_offset + 3U] = 95U;
    size_t body = eapol_offset + 4U;
    mpdu[body] = 2U; /* RSN key descriptor */
    mpdu[body + 1U] = 0U;
    mpdu[body + 1U] = 0U;
    mpdu[body + 2U] = 0x8aU; /* descriptor v2 + pairwise + ACK */
    mpdu[body + 3U] = 0U;
    mpdu[body + 4U] = 16U; /* CCMP-128 key length */
    mpdu[body + 12U] = 7U; /* replay counter */
    memset(mpdu + body + 13U, 0x5a, 32U); /* ANonce */
    mt7921e_eapol_key_t parsed;
    int parse_ok = mt7921e_wpa2_parse_rx_key(
        mpdu, sizeof(mpdu), &parsed) == 1 &&
        parsed.eapol_version == 2U && parsed.descriptor_type == 2U &&
        parsed.key_info == 0x008aU && parsed.replay_counter == 7U &&
        parsed.key_data_length == 0U;
    check("WPA2 EAPOL-Key AP-to-station QoS frame parser", parse_ok);

    /* Exercise the DMA-to-handshake EAPOL handoff queue. */
    mt7921e_wpa2_rx_queue_clear();
    size_t queued_length = 0U;
    uint8_t queued_frame[MT7921E_WPA2_RX_FRAME_MAX];
    int rx_queue_ok = mt7921e_wpa2_rx_enqueue(mpdu, sizeof(mpdu)) == 1 &&
        mt7921e_wpa2_rx_dequeue(queued_frame, sizeof(queued_frame),
                                &queued_length) == 1 &&
        queued_length == sizeof(mpdu) &&
        memcmp(queued_frame, mpdu, sizeof(mpdu)) == 0 &&
        mt7921e_wpa2_rx_dequeue(queued_frame, sizeof(queued_frame),
                                &queued_length) == 0;
    check("WPA2 RX queue preserves complete EAPOL-Key MPDUs", rx_queue_ok);

    int rx_queue_retry_ok = mt7921e_wpa2_rx_enqueue(mpdu, sizeof(mpdu)) == 1 &&
        mt7921e_wpa2_rx_dequeue(queued_frame, 1U, &queued_length) == -2 &&
        queued_length == sizeof(mpdu) &&
        mt7921e_wpa2_rx_dequeue(queued_frame, sizeof(queued_frame),
                                &queued_length) == 1 &&
        queued_length == sizeof(mpdu);
    check("WPA2 RX queue retains frame after undersized dequeue", rx_queue_retry_ok);
    mt7921e_wpa2_rx_queue_clear();

    uint64_t m1_replay_out = 0;
    uint8_t m1_anonce[32];
    int m1_valid = mt7921e_wpa2_validate_message1(
        &mt7921e_rsn_wpa2, &parsed, 0, 0U, &m1_replay_out, m1_anonce) == 0 &&
        m1_replay_out == 7U && m1_anonce[0] == 0x5aU &&
        m1_anonce[31] == 0x5aU;
    check("WPA2 message 1 validates flags, key length and ANonce", m1_valid);
    uint8_t handshake_mpdu[MT7921E_WPA2_M2_MPDU_MAX];
    uint8_t handshake_ptk[MT7921E_WPA2_PTK_SIZE];
    uint64_t handshake_replay = 0U;
    uint8_t handshake_anonce[32], handshake_expected_ptk[64];
    memset(handshake_anonce, 0x5a, sizeof(handshake_anonce));
    int handshake_vector_ok = mt7921e_wpa2_derive_ptk(
        &mt7921e_rsn_wpa2, test_pmk, aa, spa, handshake_anonce, snonce,
        handshake_expected_ptk) == 0;
    int handshake_m2_length = mt7921e_wpa2_process_message1(
        &mt7921e_rsn_wpa2, &parsed, test_pmk, aa, spa, snonce, 0, 0U, 0x124U,
        handshake_mpdu, sizeof(handshake_mpdu),
        &handshake_replay, handshake_ptk);
    uint8_t handshake_m2_check[WPA2_M2_SIZE], handshake_m2_mic[16];
    memcpy(handshake_m2_check, handshake_mpdu + 32U, sizeof(handshake_m2_check));
    memcpy(handshake_m2_mic, handshake_m2_check + 4U + 77U,
           sizeof(handshake_m2_mic));
    memset(handshake_m2_check + 4U + 77U, 0, sizeof(handshake_m2_mic));
    int handshake_m2_ok = handshake_vector_ok &&
        handshake_m2_length == (int)(32U + WPA2_M2_SIZE) &&
        handshake_replay == 7U &&
        memcmp(handshake_ptk, handshake_expected_ptk, sizeof(handshake_ptk)) == 0 &&
        handshake_mpdu[0] == 0x08U && handshake_mpdu[1] == 0x01U &&
        mt7921e_wpa2_eapol_mic_verify(
            &mt7921e_rsn_wpa2, handshake_ptk, handshake_m2_check, sizeof(handshake_m2_check),
            handshake_m2_mic) == 0;
    check("WPA2 M1-to-M2 transition builds authenticated station MPDU",
          handshake_m2_ok);
    int handshake_replay_reject =
        mt7921e_wpa2_process_message1(
            &mt7921e_rsn_wpa2, &parsed, test_pmk, aa, spa, snonce, 1, 7U, 0x124U,
            handshake_mpdu, sizeof(handshake_mpdu),
            &handshake_replay, handshake_ptk) < 0 &&
        handshake_replay == 0U;
    int handshake_failure_wipes = 1;
    for(size_t i = 0; i < sizeof(handshake_ptk); i++)
        handshake_failure_wipes = handshake_failure_wipes &&
                                  handshake_ptk[i] == 0U;
    check("WPA2 M1-to-M2 transition rejects replay and wipes PTK",
          handshake_replay_reject && handshake_failure_wipes);

    memset(m1_anonce, 0xa5, sizeof(m1_anonce));
    m1_replay_out = 0xa5a5a5a5a5a5a5a5ULL;
    int m1_replay_reject = mt7921e_wpa2_validate_message1(
        &mt7921e_rsn_wpa2, &parsed, 1, 7U, &m1_replay_out, m1_anonce) < 0;
    int m1_failure_clears = m1_replay_out == 0U;
    for(size_t i = 0; i < sizeof(m1_anonce); i++)
        m1_failure_clears = m1_failure_clears && m1_anonce[i] == 0U;
    check("WPA2 message 1 rejects replay and clears outputs",
          m1_replay_reject && m1_failure_clears);
    mpdu[body + 1U] = 1U; /* MIC flag is invalid in message 1. */
    int m1_flag_reject = mt7921e_wpa2_parse_rx_key(
        mpdu, sizeof(mpdu), &parsed) == 1 &&
        mt7921e_wpa2_validate_message1(
            &mt7921e_rsn_wpa2, &parsed, 0, 0U, &m1_replay_out, m1_anonce) < 0;
    check("WPA2 message 1 rejects unexpected MIC flag", m1_flag_reject);
    mpdu[body + 1U] = 4U; /* Error flag is not legal in M1. */
    int m1_reserved_reject = mt7921e_wpa2_parse_rx_key(
        mpdu, sizeof(mpdu), &parsed) == 1 &&
        mt7921e_wpa2_validate_message1(
            &mt7921e_rsn_wpa2, &parsed, 0, 0U, &m1_replay_out, m1_anonce) < 0;
    check("WPA2 message 1 rejects error/reserved flags", m1_reserved_reject);
    mpdu[body + 1U] = 0U;

    /* Many APs put a PMKID KDE in M1 Key Data even for PSK: accept it. */
    uint8_t m1_pmkid[sizeof(mpdu) + 22U];
    memcpy(m1_pmkid, mpdu, sizeof(mpdu));
    m1_pmkid[eapol_offset + 3U] = 95U + 22U;
    m1_pmkid[body + 94U] = 22U;
    static const uint8_t pmkid_kde[6] = {0xddU, 20U, 0x00U, 0x0fU, 0xacU, 4U};
    memcpy(m1_pmkid + body + 95U, pmkid_kde, sizeof(pmkid_kde));
    memset(m1_pmkid + body + 95U + sizeof(pmkid_kde), 0x3c, 16U);
    int m1_pmkid_ok = mt7921e_wpa2_parse_rx_key(
        m1_pmkid, sizeof(m1_pmkid), &parsed) == 1 &&
        parsed.key_data_length == 22U &&
        mt7921e_wpa2_validate_message1(
            &mt7921e_rsn_wpa2, &parsed, 0, 0U, &m1_replay_out, m1_anonce) == 0 &&
        m1_replay_out == 7U;
    check("WPA2 message 1 accepts a PMKID KDE in key data", m1_pmkid_ok);

    mpdu[eapol_offset + 3U] = 96U; /* body claims one byte beyond MPDU */
    int truncated_ok = mt7921e_wpa2_parse_rx_key(
        mpdu, sizeof(mpdu), &parsed) < 0;
    check("WPA2 EAPOL parser rejects truncated body", truncated_ok);
    mpdu[eapol_offset + 3U] = 95U;
    mpdu[body + 93U] = 0U;
    mpdu[body + 94U] = 1U; /* claims one byte of missing key data */
    int key_data_ok = mt7921e_wpa2_parse_rx_key(
        mpdu, sizeof(mpdu), &parsed) < 0;
    check("WPA2 EAPOL parser validates key-data length", key_data_ok);

    /* Open-system authentication and WPA2-PSK/CCMP association framing. */
    static const uint8_t local_mac[6] = {0x02,0x11,0x22,0x33,0x44,0x55};
    static const uint8_t ap_mac[6] = {0x02,0xaa,0xbb,0xcc,0xdd,0xee};
    static const uint8_t assoc_ssid[] = {'M','y','N','e','t'};
    static const uint8_t assoc_rates[] = {0x82,0x84,0x8b,0x96};
    uint8_t mgmt[128];
    int auth_length = mt7921e_auth_build(mgmt, sizeof(mgmt), local_mac, ap_mac, 7U,
        &(mt7921e_auth_t){.transaction=1U});
    int auth_build_ok = auth_length == 30 &&
        mgmt[0] == 0xb0U && mgmt[1] == 0U &&
        mgmt[22] == 0x70U && mgmt[23] == 0U &&
        mgmt[24] == 0U && mgmt[26] == 1U;
    check("MT7921 open-system authentication request builder", auth_build_ok);

    memset(mgmt, 0, sizeof(mgmt));
    mgmt[0] = 0xb0U;
    memcpy(mgmt + 4, local_mac, 6);
    memcpy(mgmt + 10, ap_mac, 6);
    memcpy(mgmt + 16, ap_mac, 6);
    mgmt[24] = 0U; mgmt[26] = 2U; mgmt[28] = 0U;
    mt7921e_auth_t auth;
    int auth_parse_ok = mt7921e_auth_parse(mgmt, 32U, local_mac, ap_mac, &auth) == 0 &&
        auth.algorithm == MT7921E_AUTH_OPEN && auth.transaction == 2U &&
        auth.status == 0U && auth.body == mgmt + 30 && auth.body_length == 2U;
    check("MT7921 authentication response parser", auth_parse_ok);
    mt7921e_assoc_request_t assoc_request = {
        .local = local_mac, .bssid = ap_mac, .sequence = 8U,
        .ssid = assoc_ssid, .ssid_length = sizeof(assoc_ssid),
        .rates = assoc_rates, .rates_length = sizeof(assoc_rates),
        .capability = 0x0431U, .listen_interval = 10U, .rsn = &mt7921e_rsn_wpa2
    };
    int assoc_length = mt7921e_assoc_build_request(mgmt, sizeof(mgmt), &assoc_request);
    int assoc_build_ok = assoc_length == 24 + 4 + 2 + 5 + 2 + 4 + 22 &&
        mgmt[0] == 0U && mgmt[1] == 0U &&
        mgmt[28] == 0U && mgmt[29] == sizeof(assoc_ssid) &&
        memcmp(mgmt + 30, assoc_ssid, sizeof(assoc_ssid)) == 0 &&
        mgmt[35] == 1U && mgmt[36] == sizeof(assoc_rates) &&
        mgmt[41] == 48U && mgmt[42] == 20U;
    check("MT7921 WPA2 association request builder", assoc_build_ok);

    /* Synthetic successful association response with canonical RSN IE. */
    memset(mgmt, 0, sizeof(mgmt));
    mgmt[0] = 0x10U;
    memcpy(mgmt + 4, local_mac, 6);
    memcpy(mgmt + 10, ap_mac, 6);
    memcpy(mgmt + 16, ap_mac, 6);
    mgmt[24] = 0x31U; mgmt[25] = 0x04U;
    mgmt[26] = 0U; mgmt[27] = 0U;
    mgmt[28] = 1U; mgmt[29] = 0xc0U;
    static const uint8_t rsn_ie[22] = {
        48U,20U,1U,0U,0x00,0x0f,0xac,0x04,1U,0U,
        0x00,0x0f,0xac,0x04,1U,0U,0x00,0x0f,0xac,0x02,0U,0U
    };
    memcpy(mgmt + 30, rsn_ie, sizeof(rsn_ie));
    mt7921e_assoc_response_t assoc_response;
    int assoc_parse_ok = mt7921e_assoc_parse_response(
        mgmt, 52U, local_mac, ap_mac, &assoc_response) == 0 &&
        assoc_response.status_code == 0U &&
        assoc_response.association_id == 1U &&
        assoc_response.has_rsn == 1U;
    check("MT7921 association response validates WPA2 RSN IE",
          assoc_parse_ok);
    int assoc_missing_rsn = mt7921e_assoc_parse_response(
        mgmt, 30U, local_mac, ap_mac, &assoc_response) == 0 &&
        assoc_response.has_rsn == 0U && assoc_response.association_id == 1U;
    check("MT7921 association response accepts omitted RSN IE",
          assoc_missing_rsn);
    mgmt[28] = 0U;
    check("MT7921 rejects successful association without a valid AID",
          mt7921e_assoc_parse_response(mgmt, 30U, local_mac, ap_mac, &assoc_response) ==
              MT7921E_ASSOC_BAD_AID);
    mgmt[28] = 1U;
    mgmt[49] = 1U; /* 802.1X instead of PSK */
    check("MT7921 rejects incompatible RSN in association response",
          mt7921e_assoc_parse_response(mgmt, 52U, local_mac, ap_mac, &assoc_response) ==
              MT7921E_ASSOC_BAD_RSN);
    mgmt[49] = 2U;
    mgmt[31] = 21U;
    int assoc_bad_ie_length = mt7921e_assoc_parse_response(
        mgmt, 52U, local_mac, ap_mac, &assoc_response) ==
              MT7921E_ASSOC_TRUNCATED_IE;
    check("MT7921 association response rejects truncated IE",
          assoc_bad_ie_length);

    /* Connac2 unified BSS_INFO_BASIC and STA_REC_BASIC wire payloads. */
    mt7921e_mcu_bss_config_t bss_cfg;
    memset(&bss_cfg, 0, sizeof(bss_cfg));
    bss_cfg.bss_index = 2U;
    bss_cfg.omac_index = 3U;
    bss_cfg.band_index = 0U;
    bss_cfg.hardware_bss_index = 2U;
    bss_cfg.wmm_index = 1U;
    bss_cfg.active = 1U;
    bss_cfg.dtim_period = 2U;
    bss_cfg.phy_mode = 0x0cU;
    bss_cfg.wlan_index = 0x013U;
    bss_cfg.beacon_interval = 100U;
    bss_cfg.non_ht_basic_phy = 0x0003U;
    memcpy(bss_cfg.bssid, ap_mac, sizeof(ap_mac));
    uint8_t mcu_payload[MT7921E_MCU_BSS_BASIC_PAYLOAD_SIZE];
    int bss_payload_length = mt7921e_mcu_build_bss_basic(
        mcu_payload, sizeof(mcu_payload), &bss_cfg);
    int bss_payload_ok = bss_payload_length == 36 &&
        mcu_payload[0] == 2U && mcu_payload[4] == 0U &&
        mcu_payload[6] == 32U && mcu_payload[8] == 1U &&
        mcu_payload[9] == 3U && mcu_payload[10] == 2U &&
        mcu_payload[12] == 1U && mcu_payload[14] == 1U &&
        mcu_payload[16] == MT7921E_MCU_BSS_STATE_CONNECTED &&
        memcmp(mcu_payload + 18, ap_mac, 6U) == 0 &&
        mcu_payload[24] == 0x13U && mcu_payload[25] == 0x00U &&
        mcu_payload[26] == 100U && mcu_payload[27] == 0U &&
        mcu_payload[30] == 0x13U && mcu_payload[31] == 0x00U;
    check("MT7921 BSS_INFO_BASIC payload layout", bss_payload_ok);
    bss_cfg.connection_state = MT7921E_MCU_BSS_STATE_DISCONNECTED;
    int bss_disconnect_state_ok = mt7921e_mcu_build_bss_basic(
        mcu_payload, sizeof(mcu_payload), &bss_cfg) == 36 &&
        mcu_payload[16] == MT7921E_MCU_BSS_STATE_DISCONNECTED;
    check("MT7921 BSS builder encodes disconnected state independently",
          bss_disconnect_state_ok);
    bss_cfg.connection_state = MT7921E_MCU_BSS_STATE_CONNECTED;
    const mt7921e_mcu_bss_config_t scan_bss = {
        .active = 1U,
        .connection_state = MT7921E_MCU_BSS_STATE_DISCONNECTED,
        .wlan_index = MT7921E_WTBL_INTERFACE_LAST
    };
    check("MT7921 unassociated scan BSS payload",
          mt7921e_mcu_build_bss_basic(mcu_payload, sizeof(mcu_payload), &scan_bss) == 36 &&
          mcu_payload[0] == 0U && mcu_payload[6] == 32U && mcu_payload[8] == 1U &&
          mcu_payload[16] == MT7921E_MCU_BSS_STATE_DISCONNECTED &&
          mcu_payload[24] == MT7921E_WTBL_INTERFACE_LAST && mcu_payload[26] == 0U);
    bss_cfg.wlan_index = 0x400U;
    int bss_reject_wlan = mt7921e_mcu_build_bss_basic(
        mcu_payload, sizeof(mcu_payload), &bss_cfg) < 0;
    check("MT7921 BSS builder rejects out-of-range WLAN index", bss_reject_wlan);

    mt7921e_mcu_station_config_t sta_cfg;
    memset(&sta_cfg, 0, sizeof(sta_cfg));
    sta_cfg.bss_index = 2U;
    sta_cfg.omac_index = 3U;
    sta_cfg.wlan_index = 0x345U;
    sta_cfg.association_id = 0x123U;
    sta_cfg.qos = 1U;
    memcpy(sta_cfg.peer_address, ap_mac, sizeof(ap_mac));
    sta_cfg.connection_state = MT7921E_MCU_CONN_STATE_CONNECT;
    sta_cfg.newly_created = 1U;
    int sta_payload_length = mt7921e_mcu_build_sta_basic(
        mcu_payload, sizeof(mcu_payload), &sta_cfg);
    int sta_payload_ok = sta_payload_length == 28 &&
        mcu_payload[0] == 2U && mcu_payload[1] == 0x45U &&
        mcu_payload[2] == 1U && mcu_payload[4] == 1U &&
        mcu_payload[5] == 3U && mcu_payload[6] == 3U &&
        mcu_payload[8] == 0U && mcu_payload[10] == 20U &&
        mcu_payload[12] == 2U && mcu_payload[14] == 1U &&
        mcu_payload[15] == 0U && mcu_payload[16] == 1U &&
        mcu_payload[17] == 1U &&
        mcu_payload[18] == 0x23U && mcu_payload[19] == 0x01U &&
        memcmp(mcu_payload + 20, ap_mac, 6U) == 0 &&
        mcu_payload[26] == 3U && mcu_payload[27] == 0U;
    check("MT7921 STA_REC_BASIC payload and split WLAN index", sta_payload_ok);
    sta_cfg.connection_state = MT7921E_MCU_CONN_STATE_PORT_SECURE;
    sta_cfg.newly_created = 0U;
    int secure_payload_length = mt7921e_mcu_build_sta_basic(
        mcu_payload, sizeof(mcu_payload), &sta_cfg);
    int secure_payload_ok = secure_payload_length == 28 &&
        mcu_payload[16] == MT7921E_MCU_CONN_STATE_PORT_SECURE &&
        mcu_payload[17] == 1U &&
        mcu_payload[18] == 0x23U && mcu_payload[19] == 0x01U &&
        mcu_payload[26] == 1U && mcu_payload[27] == 0U;
    check("MT7921 STA_REC_BASIC controlled-port transition payload",
          secure_payload_ok);
    /* The CONNECT record also resets and fills the peer WTBL (RX match,
     * no RX header translation); PORT_SECURE must not reset it (keys). */
    uint8_t sta_rec[MT7921E_MCU_STA_REC_PAYLOAD_MAX];
    int secure_rec_length = mt7921e_mcu_build_sta_rec(
        sta_rec, sizeof(sta_rec), &sta_cfg);
    sta_cfg.connection_state = MT7921E_MCU_CONN_STATE_CONNECT;
    int sta_rec_length = mt7921e_mcu_build_sta_rec(
        sta_rec, sizeof(sta_rec), &sta_cfg);
    int sta_rec_ok = secure_rec_length == 28 && sta_rec_length == 80 &&
        sta_rec[2] == 2U &&
        sta_rec[28] == MT7921E_MCU_STA_REC_WTBL && sta_rec[30] == 52U &&
        sta_rec[32] == 0x45U &&
        sta_rec[33] == MT7921E_MCU_WTBL_RESET_AND_SET &&
        sta_rec[34] == 3U && sta_rec[36] == 3U &&
        memcmp(sta_rec + 44, ap_mac, 6U) == 0 && sta_rec[50] == 3U &&
        sta_rec[53] == 1U && sta_rec[65] == 1U && sta_rec[67] == 1U &&
        sta_rec[72] == 6U && sta_rec[76] == 1U && sta_rec[78] == 1U;
    check("MT7921 STA_REC_WTBL peer entry on CONNECT only", sta_rec_ok);
    /* Exercise wire layouts of the newly negotiated HT PHY. */
    static const uint8_t ht_ap[28]={45U,26U,0xefU,0x09U,0x17U,255U,255U};
    const mt7921e_phy_limits_t limits={.generation=6U,.ht=1U,.vht=1U,.he=1U,
        .max_width=MT7921E_WIDTH_80,.streams=2U,.tx_ldpc=1U,.rx_ldpc=1U,.tx_stbc=1U,.rx_stbc=1U};
    mt7921e_phy_limits_t one_stream=limits;
    one_stream.streams=1U; one_stream.tx_ldpc=0U;
    mt7921e_phy_info_t ht_peer={0},ht_phy,ht_final;
    check("HT capability and MCS 0-15",mt7921e_phy_parse_all(&ht_peer,ht_ap,sizeof(ht_ap))==0 &&
        ht_peer.ht.present && ht_peer.ht.mcs[1]==255U && mt7921e_phy_generation(&ht_peer)==4U);
    mt7921e_phy_negotiate(&ht_phy,&ht_peer,&limits,2U,MT7921E_WIDTH_40);
    mt7921e_phy_negotiate(&ht_final,&ht_peer,&one_stream,2U,MT7921E_WIDTH_20);
    check("HT negotiation",ht_phy.ht.mcs[1]==255U && (ht_phy.ht.capability&MT7921E_HT_CAP_40MHZ) &&
        ht_final.ht.mcs[0]==255U && ht_final.ht.mcs[1]==0U &&
        !(ht_final.ht.capability&(MT7921E_HT_CAP_40MHZ|MT7921E_HT_CAP_LDPC)));
    mt7921e_mcu_station_config_t ht_sta=sta_cfg;ht_sta.phy=ht_phy;ht_sta.band=2U;ht_sta.width=MT7921E_WIDTH_40;
    ht_sta.rcpi=120U;ht_sta.basic_rates=0x15U;ht_sta.legacy_rates=0x3fc0U;
    check("HT station record includes PHY, RA and nested WTBL HT",mt7921e_mcu_build_sta_rec(sta_rec,sizeof(sta_rec),&ht_sta)==148 &&
        sta_rec[2]==6U && sta_rec[28]==9U && sta_rec[36]==21U && sta_rec[42]==0x18U &&
        sta_rec[48]==1U && sta_rec[64]==7U && sta_rec[76]==13U && sta_rec[78]==72U &&
        sta_rec[82]==5U && sta_rec[128]==2U && sta_rec[132]==1U && sta_rec[140]==13U);
    ht_sta.connection_state=MT7921E_MCU_CONN_STATE_PORT_SECURE;
    check("HT port authorization preserves WTBL and keys",mt7921e_mcu_build_sta_rec(sta_rec,sizeof(sta_rec),&ht_sta)==28);
    uint8_t ht_ch[MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE];
    check("HT40 channel switch",mt7921e_mcu_build_channel_switch(ht_ch,sizeof(ht_ch),&(mt7921e_mcu_channel_t){2U,36U,38U,MT7921E_WIDTH_40,2U,0U})==(int)sizeof(ht_ch) && ht_ch[0]==36U && ht_ch[1]==38U && ht_ch[2]==1U &&
        mt7921e_mcu_build_channel_switch(ht_ch,sizeof(ht_ch),&(mt7921e_mcu_channel_t){2U,36U,40U,MT7921E_WIDTH_40,2U,0U})<0);
    mt7921e_mcu_bss_config_t ht_bss={.bss_index=2U,.channel_band=2U,.primary_channel=36U,.center_channel=38U,.channel_width=MT7921E_WIDTH_40,.spatial_streams=2U};
    uint8_t rlm[MT7921E_MCU_RLM_SIZE];
    check("HT40 RLM width, streams and secondary channel",mt7921e_mcu_build_rlm(rlm,sizeof(rlm),&ht_bss)==20 && rlm[8]==36U && rlm[9]==38U && rlm[11]==1U && rlm[12]==2U && rlm[13]==3U && rlm[16]==1U);
    uint8_t wmm[]={0,0x50,0xf2,2,1,1,0,0,3,0xa4,0,0,0x27,0xa4,0,0,0x42,0x43,94,0,0x62,0x32,47,0};
    mt7921e_edca_ac_t ac[4];uint8_t edca[MT7921E_MCU_EDCA_SIZE];
    check("AP WMM parameters and firmware EDCA",mt7921e_wmm_parse(wmm,sizeof(wmm),ac)==0 && ac[0].cw_min==15U && ac[0].cw_max==1023U && ac[2].txop==94U &&
        mt7921e_mcu_build_edca(edca,sizeof(edca),2U,1U,ac)==44 && edca[4]==94U && edca[40]==2U && edca[41]==1U && edca[42]==1U);
    sta_cfg.connection_state = MT7921E_MCU_CONN_STATE_PORT_SECURE;
    sta_cfg.wlan_index = 0x400U;
    int sta_reject_wlan = mt7921e_mcu_build_sta_basic(
        mcu_payload, sizeof(mcu_payload), &sta_cfg) < 0;
    check("MT7921 station builder rejects out-of-range WLAN index",
          sta_reject_wlan);

    mt7921e_crypto_wipe(pmk, sizeof(pmk));
    mt7921e_crypto_wipe(expected_pmk, sizeof(expected_pmk));
    mt7921e_crypto_wipe(test_pmk, sizeof(test_pmk));
    mt7921e_crypto_wipe(ptk, sizeof(ptk));
    mt7921e_crypto_wipe(expected_ptk, sizeof(expected_ptk));
    mt7921e_crypto_wipe(mic, sizeof(mic));
    mt7921e_crypto_wipe(expected_mic, sizeof(expected_mic));

    /*
     * Connac2 TXD vectors: station-to-AP EAPOL data and authentication
     * management frame. These validate the descriptor only, not radio TX.
     */
    uint8_t tx_mpdu[32];
    const mt7921e_tx_info_t tx_info = {.wlan_index=0x12U,.own_mac_index=1U};
    uint8_t txd[MT7921E_TXD_SIZE];
    memset(tx_mpdu, 0, sizeof(tx_mpdu));
    tx_mpdu[0] = 0x08; tx_mpdu[1] = 0x01; /* Data, ToDS */
    tx_mpdu[4] = 0x02; /* unicast receiver */
    tx_mpdu[24] = 0xaa; tx_mpdu[25] = 0xaa;
    tx_mpdu[26] = 0x03; tx_mpdu[27] = 0x00;
    tx_mpdu[28] = 0x00; tx_mpdu[29] = 0x00;
    tx_mpdu[30] = 0x88; tx_mpdu[31] = 0x8e;
    int tx_data_ok =
        mt7921e_txwi_build(txd, tx_mpdu, sizeof(tx_mpdu), &tx_info) == 0 &&
        read_le32(&txd[0]) == 0x02000040U &&
        read_le32(&txd[4]) == 0x81026012U &&
        read_le32(&txd[8]) == 0x00000020U &&
        read_le32(&txd[12]) == 0x00007800U &&
        read_le32(&txd[16]) == 0U &&
        read_le32(&txd[20]) == 0U &&
        read_le32(&txd[24]) == 0U &&
        read_le32(&txd[28]) == 0x00200000U;
    check("MT7921 Connac2 TXD for station EAPOL frame", tx_data_ok);

    memset(tx_mpdu, 0, 24U);
    tx_mpdu[0] = 0x00; tx_mpdu[1] = 0x00; /* management/authentication */
    tx_mpdu[4] = 0x02; /* unicast receiver */
    int tx_mgmt_ok =
        mt7921e_txwi_build(txd, tx_mpdu, 24U,
            &(mt7921e_tx_info_t){.wlan_index=0x12U,.own_mac_index=1U,.fixed_rate=0x40U}) == 0 &&
        read_le32(&txd[0]) == 0x20000038U &&
        read_le32(&txd[4]) == 0x81026012U &&
        read_le32(&txd[8]) == 0x80002000U &&
        read_le32(&txd[12]) == 0x10007800U &&
        read_le32(&txd[24]) == 0x00400004U;
    check("MT7921 Connac2 TXD for management frame", tx_mgmt_ok);

    tx_mpdu[0] = 0x08; tx_mpdu[1] = 0x00; /* data without ToDS */
    int reject_non_eapol =
        mt7921e_txwi_build(txd, tx_mpdu, sizeof(tx_mpdu), &tx_info) < 0;
    check("MT7921 TXD builder rejects non-EAPOL data", reject_non_eapol);

    /* Protected data uses firmware WTBL CCMP offload, not software ciphertext. */
    memset(tx_mpdu,0,sizeof(tx_mpdu));
    tx_mpdu[0]=0x08U; tx_mpdu[1]=0x41U; /* Data, ToDS, Protected */
    memcpy(tx_mpdu+4U,"\x02\x11\x22\x33\x44\x55",6U);
    memcpy(tx_mpdu+10U,"\x02\xaa\xbb\xcc\xdd\xee",6U);
    memcpy(tx_mpdu+16U,"\x02\x66\x77\x88\x99\xaa",6U);
    tx_mpdu[24]=0x45U; tx_mpdu[25]=0x00U; /* plaintext IP payload */
    int protected_tx_ok =
        mt7921e_txwi_build(txd,tx_mpdu,sizeof(tx_mpdu),&tx_info)==0 &&
        read_le32(&txd[0])==0x02000040U &&
        read_le32(&txd[4])==0x81026012U &&
        read_le32(&txd[8])==0x00000020U &&
        read_le32(&txd[12])==0x00007802U;
    check("MT7921 TXD selects hardware CCMP for protected unicast data",
          protected_tx_ok);
    tx_mpdu[16]=0x01U; /* group destination in Address 3 */
    int protected_group_tx_ok =
        mt7921e_txwi_build(txd,tx_mpdu,sizeof(tx_mpdu),&tx_info)==0 &&
        read_le32(&txd[12])==0x00007802U;
    check("MT7921 TXD uses pairwise unicast to AP for a multicast destination",
          protected_group_tx_ok);
    tx_mpdu[1]=0x01U; /* clear Protected */
    int protected_tx_reject =
        mt7921e_txwi_build(txd,tx_mpdu,sizeof(tx_mpdu),&tx_info)<0;
    check("MT7921 protected TX builder refuses plain data",
          protected_tx_reject);

    /* Firmware resource allocation is atomic and stale handles cannot free reuse. */
    mt7921e_resource_limits_t resource_limits = {
        .bss_first = 2U, .bss_count = 2U,
        .station_wlan_first = 1U, .station_wlan_count = 1U
    };
    mt7921e_resource_limits_t invalid_peer_limits = resource_limits;
    invalid_peer_limits.station_wlan_first = 14U;
    int resource_peer_boundary_rejected =
        mt7921e_resources_init(&invalid_peer_limits) < 0;
    check("MT7921E resource manager reserves peer WTBL indices 14 and above",
          resource_peer_boundary_rejected);

    mt7921e_resource_limits_t global_wcid_limits = resource_limits;
    global_wcid_limits.station_wlan_first = 0U;
    int resource_global_wcid_rejected =
        mt7921e_resources_init(&global_wcid_limits) < 0;
    check("MT7921E resource manager reserves global WTBL index zero",
          resource_global_wcid_rejected);

    mt7921e_resource_handle_t resource_a, resource_b;
    memset(&resource_a, 0, sizeof(resource_a));
    memset(&resource_b, 0, sizeof(resource_b));
    int resource_init_ok = mt7921e_resources_init(&resource_limits) == 0;
    int resource_alloc_ok = resource_init_ok &&
        mt7921e_resources_allocate(&resource_a) == 0 &&
        resource_a.bss_index == 2U && resource_a.omac_index == 2U &&
        resource_a.interface_wlan_index == 17U &&
        resource_a.station_wlan_index == 1U &&
        mt7921e_resources_valid(&resource_a);
    check("MT7921E resource manager allocates a valid BSS/OMAC/WLAN bundle",
          resource_alloc_ok);

    mt7921e_mcu_bss_config_t allocated_bss;
    mt7921e_mcu_station_config_t allocated_peer;
    memset(&allocated_bss, 0, sizeof(allocated_bss));
    memset(&allocated_peer, 0, sizeof(allocated_peer));
    allocated_bss.bss_index = resource_a.bss_index;
    allocated_bss.omac_index = resource_a.omac_index;
    allocated_bss.hardware_bss_index = resource_a.bss_index;
    allocated_bss.wmm_index = (uint8_t)(resource_a.bss_index % MT7921E_RESOURCE_BSS_SPACE);
    allocated_bss.wlan_index = resource_a.interface_wlan_index;
    allocated_bss.active = 1U;
    allocated_bss.connection_state = MT7921E_MCU_BSS_STATE_CONNECTED;
    allocated_bss.beacon_interval = 100U;
    memcpy(allocated_bss.bssid, ap_mac, 6U);
    allocated_peer.bss_index = resource_a.bss_index;
    allocated_peer.omac_index = resource_a.omac_index;
    allocated_peer.wlan_index = resource_a.station_wlan_index;
    allocated_peer.association_id = 1U;
    allocated_peer.connection_state = MT7921E_MCU_CONN_STATE_CONNECT;
    memcpy(allocated_peer.peer_address, ap_mac, 6U);
    int association_resources_ok =
        mt7921e_mcu_association_validate(
            &resource_a, &allocated_bss, &allocated_peer) == 0;
    check("MT7921E association binds hardware-mapped interface and peer WTBL indices",
          association_resources_ok);
    allocated_bss.hardware_bss_index++;
    int association_rejects_bad_hw_bss =
        mt7921e_mcu_association_validate(
            &resource_a, &allocated_bss, &allocated_peer) < 0;
    check("MT7921E association rejects inconsistent hardware BSS mapping",
          association_rejects_bad_hw_bss);
    allocated_bss.hardware_bss_index = resource_a.bss_index;
    allocated_peer.wlan_index = resource_a.interface_wlan_index;
    int association_rejects_interface_as_peer =
        mt7921e_mcu_association_validate(
            &resource_a, &allocated_bss, &allocated_peer) < 0;
    check("MT7921E association rejects interface index reused as peer WTBL",
          association_rejects_interface_as_peer);
    allocated_peer.wlan_index = resource_a.station_wlan_index;

    int resource_exhaust_ok = mt7921e_resources_allocate(&resource_b) == -2 &&
        mt7921e_resources_valid(&resource_a);
    check("MT7921E resource manager reports exhaustion without partial allocation",
          resource_exhaust_ok);

    int resource_release_ok = mt7921e_resources_release(&resource_a) == 0 &&
        !mt7921e_resources_valid(&resource_a) &&
        mt7921e_resources_release(&resource_a) < 0;
    check("MT7921E resource manager rejects double release", resource_release_ok);

    int resource_reuse_ok = mt7921e_resources_allocate(&resource_b) == 0 &&
        resource_b.generation != resource_a.generation &&
        !mt7921e_resources_valid(&resource_a) &&
        mt7921e_resources_valid(&resource_b) &&
        mt7921e_resources_release(&resource_a) < 0 &&
        mt7921e_resources_valid(&resource_b);
    check("MT7921E resource manager prevents stale-handle release after reuse",
          resource_reuse_ok);
    int resource_final_release = mt7921e_resources_release(&resource_b) == 0;
    check("MT7921E resource manager releases the current allocation",
          resource_final_release);

    /* Connac2 STA_REC_KEY_V2 CCMP-128 installation payload. */
    uint8_t ccmp_key[16];
    uint8_t key_payload[MT7921E_MCU_STA_KEY_V2_PAYLOAD_SIZE];
    for(unsigned i = 0; i < sizeof(ccmp_key); i++)
        ccmp_key[i] = (uint8_t)(0xa0U + i);
    int ccmp_payload_length = mt7921e_mcu_build_ccmp_key(
        key_payload, sizeof(key_payload), 2U, 0x0345U, 3U, 1U,
        ccmp_key);
    int ccmp_payload_ok = ccmp_payload_length == 52 &&
        key_payload[0] == 2U && key_payload[1] == 0x45U &&
        key_payload[2] == 1U && key_payload[3] == 0U &&
        key_payload[4] == 1U && key_payload[5] == 3U &&
        key_payload[6] == 3U &&
        key_payload[8] == MT7921E_MCU_STA_KEY_V2 &&
        key_payload[9] == 0U && key_payload[10] == 44U &&
        key_payload[11] == 0U &&
        key_payload[12] == MT7921E_MCU_KEY_ACTION_SET &&
        key_payload[13] == 1U &&
        key_payload[16] == MT7921E_MCU_CIPHER_AES_CCMP &&
        key_payload[17] == 36U && key_payload[18] == 1U &&
        key_payload[19] == 16U &&
        memcmp(key_payload + 20U, ccmp_key, sizeof(ccmp_key)) == 0;
    check("MT7921 STA_REC_KEY_V2 CCMP-128 payload layout", ccmp_payload_ok);
    int ccmp_reject_zero_wcid = mt7921e_mcu_build_ccmp_key(
        key_payload, sizeof(key_payload), 2U, 0U, 3U, 1U,
        ccmp_key) < 0;
    int ccmp_reject_bad_key_id = mt7921e_mcu_build_ccmp_key(
        key_payload, sizeof(key_payload), 2U, 0x0345U, 3U, 4U,
        ccmp_key) < 0;
    check("MT7921 CCMP key builder rejects invalid peer index and key ID",
          ccmp_reject_zero_wcid && ccmp_reject_bad_key_id);
    mt7921e_crypto_wipe(ccmp_key, sizeof(ccmp_key));
    mt7921e_crypto_wipe(key_payload, sizeof(key_payload));

    /* RFC 3394 section 4.1 AES-128 key unwrap known-answer test. */
    static const char rfc3394_wrapped_hex[] =
        "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5";
    static const char rfc3394_plain_hex[] =
        "00112233445566778899aabbccddeeff";
    uint8_t kek[16], wrapped_key[24], unwrapped[16], expected_unwrapped[16];
    size_t unwrapped_length = 0U;
    int rfc3394_vector_ok =
        decode_hex("000102030405060708090a0b0c0d0e0f", kek, sizeof(kek)) == 0 &&
        decode_hex(rfc3394_wrapped_hex, wrapped_key, sizeof(wrapped_key)) == 0 &&
        decode_hex(rfc3394_plain_hex, expected_unwrapped,
                   sizeof(expected_unwrapped)) == 0 &&
        mt7921e_aes128_key_unwrap(kek, wrapped_key, sizeof(wrapped_key),
                                  unwrapped, sizeof(unwrapped),
                                  &unwrapped_length) == 0 &&
        unwrapped_length == sizeof(unwrapped) &&
        memcmp(unwrapped, expected_unwrapped, sizeof(unwrapped)) == 0;
    check("RFC3394 AES-128 unwrap known-answer vector", rfc3394_vector_ok);

    wrapped_key[0] ^= 0x01U;
    memset(unwrapped, 0xa5, sizeof(unwrapped));
    unwrapped_length = 99U;
    int rfc3394_reject_tamper =
        mt7921e_aes128_key_unwrap(kek, wrapped_key, sizeof(wrapped_key),
                                  unwrapped, sizeof(unwrapped),
                                  &unwrapped_length) < 0 &&
        unwrapped_length == 0U;
    for(size_t i = 0; i < sizeof(unwrapped); i++)
        rfc3394_reject_tamper = rfc3394_reject_tamper && unwrapped[i] == 0U;
    check("RFC3394 unwrap rejects corrupted integrity register and wipes output",
          rfc3394_reject_tamper);
    mt7921e_crypto_wipe(kek, sizeof(kek));
    mt7921e_crypto_wipe(wrapped_key, sizeof(wrapped_key));
    mt7921e_crypto_wipe(unwrapped, sizeof(unwrapped));
    mt7921e_crypto_wipe(expected_unwrapped, sizeof(expected_unwrapped));

    /* Synthetic M3: authenticate descriptor-v2 flags and MIC before key use. */
    uint8_t m3_packet[4U + 95U + 24U];
    uint8_t m3_kck[16];
    mt7921e_eapol_key_t m3_key;
    memset(m3_packet, 0, sizeof(m3_packet));
    for(unsigned i = 0; i < sizeof(m3_kck); i++)
        m3_kck[i] = (uint8_t)(0x30U + i);
    m3_packet[0] = 2U;
    m3_packet[1] = 3U;
    m3_packet[2] = 0U;
    m3_packet[3] = 119U;
    m3_packet[4] = 2U;
    m3_packet[5] = 0x13U;
    m3_packet[6] = 0xcaU;
    m3_packet[7] = 0U;
    m3_packet[8] = 16U;
    m3_packet[16] = 11U; /* Replay counter 11, greater than accepted M1=10. */
    m3_packet[17] = 1U;  /* Nonzero ANonce. */
    m3_packet[97] = 0U;
    m3_packet[98] = 24U;
    m3_packet[99] = 0x55U; /* Wrapped Key Data placeholder. */
    memset(&m3_key, 0, sizeof(m3_key));
    m3_key.eapol = m3_packet;
    m3_key.eapol_length = sizeof(m3_packet);
    m3_key.key_data = m3_packet + 99U;
    m3_key.key_data_length = 24U;
    m3_key.eapol_version = 2U;
    m3_key.descriptor_type = 2U;
    m3_key.key_info = 0x13caU;
    m3_key.key_length = 16U;
    m3_key.replay_counter = 11U;
    m3_key.nonce = m3_packet + 17U;
    m3_key.mic = m3_packet + 81U;
    int m3_mic_build_ok = mt7921e_wpa2_eapol_mic(
        &mt7921e_rsn_wpa2, m3_kck, m3_packet, sizeof(m3_packet), m3_packet + 81U) == 0;
    int m3_valid_ok = m3_mic_build_ok &&
        mt7921e_wpa2_validate_message3(&mt7921e_rsn_wpa2, &m3_key, m3_kck, m3_packet + 17U, 10U) == 0;
    check("WPA2 M3 validates descriptor flags, replay counter and MIC", m3_valid_ok);

    m3_packet[81] ^= 0x80U;
    int m3_reject_bad_mic =
        mt7921e_wpa2_validate_message3(&mt7921e_rsn_wpa2, &m3_key, m3_kck, m3_packet + 17U, 10U) < 0;
    m3_packet[81] ^= 0x80U;
    m3_key.replay_counter = 10U;
    int m3_reject_replay =
        mt7921e_wpa2_validate_message3(&mt7921e_rsn_wpa2, &m3_key, m3_kck, m3_packet + 17U, 10U) < 0;
    m3_key.replay_counter = 11U;
    m3_key.key_info &= (uint16_t)~MT7921E_EAPOL_KEY_INFO_ENCRYPTED;
    int m3_reject_unencrypted =
        mt7921e_wpa2_validate_message3(&mt7921e_rsn_wpa2, &m3_key, m3_kck, m3_packet + 17U, 10U) < 0;
    check("WPA2 M3 rejects bad MIC, stale replay and missing encrypted-data flag",
          m3_reject_bad_mic && m3_reject_replay && m3_reject_unencrypted);
    uint8_t wrong_anonce[32];
    memcpy(wrong_anonce, m3_packet + 17U, sizeof(wrong_anonce));
    wrong_anonce[0] ^= 1U;
    int m3_reject_wrong_anonce =
        mt7921e_wpa2_validate_message3(&mt7921e_rsn_wpa2, &m3_key, m3_kck, wrong_anonce, 10U) < 0;
    mt7921e_crypto_wipe(wrong_anonce, sizeof(wrong_anonce));
    check("WPA2 M3 rejects ANonce that differs from accepted M1", m3_reject_wrong_anonce);
    mt7921e_crypto_wipe(m3_packet, sizeof(m3_packet));
    mt7921e_crypto_wipe(m3_kck, sizeof(m3_kck));

    /* WPA2 message 4 echoes M3 replay and authenticates an empty key-data body. */
    uint8_t m4_mpdu[MT7921E_WPA2_M4_MPDU_MAX];
    int m4_length = mt7921e_wpa2_build_message4(
        &mt7921e_rsn_wpa2, m2_ptk, aa, spa, 12U, 7U, m4_mpdu, sizeof(m4_mpdu));
    const uint8_t *m4_eapol = m4_mpdu +
        MT7921E_WPA2_80211_HEADER_SIZE + MT7921E_WPA2_LLC_HEADER_SIZE;
    uint8_t m4_mic[16], m4_copy[MT7921E_WPA2_M4_EAPOL_SIZE];
    memcpy(m4_mic, m4_eapol + 81U, sizeof(m4_mic));
    memcpy(m4_copy, m4_eapol, sizeof(m4_copy));
    memset(m4_copy + 81U, 0, sizeof(m4_mic));
    int m4_ok = m4_length == (int)sizeof(m4_mpdu) &&
        m4_eapol[0] == 2U && m4_eapol[1] == 3U &&
        m4_eapol[2] == 0U && m4_eapol[3] == 95U &&
        m4_eapol[4] == 2U && m4_eapol[5] == 0x03U &&
        m4_eapol[6] == 0x0aU && m4_eapol[7] == 0U &&
        m4_eapol[8] == 0U && m4_eapol[97] == 0U &&
        m4_eapol[98] == 0U && m4_eapol[16] == 12U &&
        mt7921e_wpa2_eapol_mic_verify(&mt7921e_rsn_wpa2, m2_ptk, m4_copy,
                                      sizeof(m4_copy), m4_mic) == 0;
    check("WPA2 message 4 builder flags, replay, empty data and MIC", m4_ok);
    mt7921e_crypto_wipe(m4_mpdu, sizeof(m4_mpdu));
    mt7921e_crypto_wipe(m4_copy, sizeof(m4_copy));

    uint8_t channel_payload[MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE];
    int channel_length = mt7921e_mcu_build_channel_switch(
        channel_payload, sizeof(channel_payload),
        &(mt7921e_mcu_channel_t){1U, 6U, 6U, MT7921E_WIDTH_20, 2U, 0U});
    int channel_ok = channel_length == (int)sizeof(channel_payload) &&
        channel_payload[0] == 6U && channel_payload[1] == 6U &&
        channel_payload[2] == 0U && channel_payload[3] == 2U &&
        channel_payload[4] == 2U && channel_payload[5] == 0U &&
        channel_payload[6] == 0U && channel_payload[10] == 0U;
    check("MT7921E 2.4 GHz 20 MHz channel-switch payload", channel_ok);

    memset(channel_payload, 0xa5, sizeof(channel_payload));
    int invalid_channel = mt7921e_mcu_build_channel_switch(
        channel_payload, sizeof(channel_payload),
        &(mt7921e_mcu_channel_t){1U, 15U, 15U, MT7921E_WIDTH_20, 2U, 0U}) < 0;
    check("MT7921E rejects invalid channel-switch band/channel", invalid_channel);
    int invalid_streams = mt7921e_mcu_build_channel_switch(
        channel_payload, sizeof(channel_payload),
        &(mt7921e_mcu_channel_t){2U, 36U, 36U, MT7921E_WIDTH_20, 0U, 0U}) < 0;
    check("MT7921E rejects zero channel-switch streams", invalid_streams);

    /* RFC 3610, packet vector 1: CCM-128 with an 8-byte authentication tag. */
    uint8_t vector_ccmp_key[16], ccmp_nonce[13], ccmp_aad[8], ccmp_plain[16];
    uint8_t ccmp_expected[24], ccmp_output[24], ccmp_recovered[16];
    int ccmp_vector = decode_hex("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf",
                                  vector_ccmp_key, sizeof(vector_ccmp_key)) == 0 &&
        decode_hex("00000003020100a0a1a2a3a4a5",
                   ccmp_nonce, sizeof(ccmp_nonce)) == 0 &&
        decode_hex("0001020304050607", ccmp_aad, sizeof(ccmp_aad)) == 0 &&
        decode_hex("08090a0b0c0d0e0f1011121314151617",
                   ccmp_plain, sizeof(ccmp_plain)) == 0 &&
        decode_hex("588c979a61c663d2f066d0c2c0f989806ecba536f1675d6f",
                   ccmp_expected, sizeof(ccmp_expected)) == 0 &&
        mt7921e_ccmp128_encrypt(vector_ccmp_key, ccmp_nonce, ccmp_aad,
            sizeof(ccmp_aad), ccmp_plain, sizeof(ccmp_plain),
            ccmp_output, sizeof(ccmp_output)) == (int)sizeof(ccmp_output) &&
        memcmp(ccmp_output, ccmp_expected, sizeof(ccmp_expected)) == 0;
    check("CCMP-128 AES-CCM RFC 3610 known-answer vector", ccmp_vector);

    int ccmp_roundtrip = mt7921e_ccmp128_decrypt(
        vector_ccmp_key, ccmp_nonce, ccmp_aad, sizeof(ccmp_aad),
        ccmp_output, sizeof(ccmp_output), ccmp_recovered,
        sizeof(ccmp_recovered)) == (int)sizeof(ccmp_recovered) &&
        memcmp(ccmp_recovered, ccmp_plain, sizeof(ccmp_plain)) == 0;
    check("CCMP-128 decrypt authenticates and recovers plaintext",
          ccmp_roundtrip);
    ccmp_output[sizeof(ccmp_output)-1U] ^= 1U;
    memset(ccmp_recovered, 0xa5, sizeof(ccmp_recovered));
    int ccmp_tamper = mt7921e_ccmp128_decrypt(
        vector_ccmp_key, ccmp_nonce, ccmp_aad, sizeof(ccmp_aad),
        ccmp_output, sizeof(ccmp_output), ccmp_recovered,
        sizeof(ccmp_recovered)) < 0;
    for(size_t i=0;i<sizeof(ccmp_recovered);i++)
        ccmp_tamper = ccmp_tamper && ccmp_recovered[i] == 0U;
    check("CCMP-128 rejects modified MIC and wipes plaintext", ccmp_tamper);
    /* CCMP packet-number monotonicity is maintained independently per TID. */
    mt7921e_ccmp_pn_state_t pn_state;
    uint64_t tx_pn = 0U, rx_pn = 0U;
    mt7921e_ccmp_pn_init(&pn_state);
    int pn_ok = mt7921e_ccmp_pn_next(&pn_state, &tx_pn) == 0 &&
        tx_pn == 1U &&
        mt7921e_ccmp_pn_accept(&pn_state, 3U, tx_pn) == 0 &&
        mt7921e_ccmp_pn_accept(&pn_state, 3U, tx_pn) < 0 &&
        mt7921e_ccmp_pn_accept(&pn_state, 4U, tx_pn) == 0 &&
        mt7921e_ccmp_pn_next(&pn_state, &rx_pn) == 0 && rx_pn == 2U;
    check("CCMP PN increments and replay state is isolated per TID", pn_ok);
    pn_state.tx_pn = MT7921E_CCMP_PN_MAX;
    check("CCMP PN refuses 48-bit counter wrap",
          mt7921e_ccmp_pn_next(&pn_state, &tx_pn) < 0);

    uint8_t wire_header[8], parsed_key_id = 0xffU;
    uint64_t parsed_pn = 0U;
    int wire_header_ok =
        mt7921e_ccmp_header_build(wire_header, 0x010203040506ULL, 2U) == 0 &&
        wire_header[0] == 6U && wire_header[1] == 5U &&
        wire_header[2] == 0U && wire_header[3] == 0xa0U &&
        wire_header[4] == 4U && wire_header[5] == 3U &&
        wire_header[6] == 2U && wire_header[7] == 1U &&
        mt7921e_ccmp_header_parse(wire_header, &parsed_pn, &parsed_key_id) == 0 &&
        parsed_pn == 0x010203040506ULL && parsed_key_id == 2U;
    check("CCMP ExtIV header encodes and parses 48-bit PN and key ID",
          wire_header_ok);

    uint8_t data_header[26] = {0};
    uint8_t frame_nonce[13], frame_aad[32], frame_tid = 0xffU;
    size_t frame_aad_length = 0U;
    data_header[0] = 0x88U; /* QoS data */
    data_header[1] = 0x01U; /* ToDS */
    for(unsigned i=0;i<18U;i++) data_header[4U+i]=(uint8_t)(0x10U+i);
    data_header[22] = 0x30U;
    data_header[24] = 5U; /* TID 5 */
    int frame_parameters_ok = mt7921e_ccmp_frame_parameters(
        data_header, sizeof(data_header), 0x010203040506ULL,
        frame_nonce, frame_aad, &frame_aad_length, &frame_tid) == 0 &&
        frame_tid == 5U && frame_nonce[0] == 5U &&
        memcmp(frame_nonce+1U, data_header+10U, 6U) == 0 &&
        frame_nonce[7] == 1U && frame_nonce[12] == 6U &&
        frame_aad_length == 24U &&
        frame_aad[0] == 0x88U && frame_aad[1] == 0x01U &&
        frame_aad[20] == 0U && frame_aad[21] == 0U &&
        frame_aad[22] == 5U && frame_aad[23] == 0U;
    check("CCMP builds QoS nonce and canonical three-address AAD",
          frame_parameters_ok);
    /* Complete MPDU protection round-trip, MIC failure and replay rejection. */
    uint8_t plain_mpdu[42] = {0}, protected_mpdu[80], recovered_mpdu[80];
    size_t protected_length = 0U, recovered_length = 0U;
    mt7921e_ccmp_pn_state_t tx_state, rx_state;
    uint8_t roundtrip_key[16] = {
        0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
        0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f
    };
    plain_mpdu[0] = 0x88U; /* QoS data */
    plain_mpdu[1] = 0x01U; /* ToDS */
    memcpy(plain_mpdu+4U, "\x02\x11\x22\x33\x44\x55", 6U);
    memcpy(plain_mpdu+10U, "\x02\xaa\xbb\xcc\xdd\xee", 6U);
    memcpy(plain_mpdu+16U, "\x02\x66\x77\x88\x99\xaa", 6U);
    plain_mpdu[24] = 3U; /* TID 3 */
    for(unsigned i=26U;i<sizeof(plain_mpdu);i++)
        plain_mpdu[i]=(uint8_t)(i^0x5aU);
    mt7921e_ccmp_pn_init(&tx_state);
    mt7921e_ccmp_pn_init(&rx_state);
    int protected_ok =
        mt7921e_ccmp_protect_frame(roundtrip_key, 1U, &tx_state,
            plain_mpdu, sizeof(plain_mpdu), protected_mpdu,
            sizeof(protected_mpdu), &protected_length) == 0 &&
        protected_length == sizeof(plain_mpdu)+16U &&
        (protected_mpdu[1]&0x40U)!=0U &&
        mt7921e_ccmp_unprotect_frame(roundtrip_key, 1U, &rx_state,
            protected_mpdu, protected_length, recovered_mpdu,
            sizeof(recovered_mpdu), &recovered_length) == 0 &&
        recovered_length == sizeof(plain_mpdu) &&
        memcmp(recovered_mpdu,plain_mpdu,sizeof(plain_mpdu))==0 &&
        rx_state.rx_pn[3] == 1U;
    check("CCMP protects and restores a complete QoS data MPDU", protected_ok);
    protected_mpdu[protected_length-1U] ^= 0x80U;
    memset(recovered_mpdu,0xa5,sizeof(recovered_mpdu));
    int bad_mic = mt7921e_ccmp_unprotect_frame(roundtrip_key,1U,&rx_state,
        protected_mpdu,protected_length,recovered_mpdu,
        sizeof(recovered_mpdu),&recovered_length)<0 &&
        recovered_length==0U && rx_state.rx_pn[3]==1U;
    check("CCMP rejects a modified MPDU MIC without advancing replay state",bad_mic);
    protected_mpdu[protected_length-1U] ^= 0x80U;
    int replay_rejected = mt7921e_ccmp_unprotect_frame(roundtrip_key,1U,
        &rx_state,protected_mpdu,protected_length,recovered_mpdu,
        sizeof(recovered_mpdu),&recovered_length)<0 &&
        rx_state.rx_pn[3]==1U;
    check("CCMP rejects a replayed MPDU after successful authentication",replay_rejected);
    mt7921e_crypto_wipe(roundtrip_key,sizeof(roundtrip_key));
    mt7921e_crypto_wipe(plain_mpdu,sizeof(plain_mpdu));
    mt7921e_crypto_wipe(protected_mpdu,sizeof(protected_mpdu));
    mt7921e_crypto_wipe(recovered_mpdu,sizeof(recovered_mpdu));
    mt7921e_crypto_wipe(&tx_state,sizeof(tx_state));
    mt7921e_crypto_wipe(&rx_state,sizeof(rx_state));
    /* An access point that went silent is probed, then given up; one that was
     * never heard (its beacons don't reach the host) is not */
    mt7921e_link_t link;
    uint64_t now = 0U;
    unsigned probes = 0U;
    mt7921e_link_verdict_t verdict = MT7921E_LINK_OK;
    mt7921e_link_start(&link, now);
    mt7921e_link_heard(&link, now, 1);
    for(; now < 10000000000ULL && verdict != MT7921E_LINK_LOST; now += 100000000ULL) {
        verdict = mt7921e_link_check(&link, now, 0);
        probes += verdict == MT7921E_LINK_PROBE;
    }
    int silent_lost = verdict == MT7921E_LINK_LOST && probes == MT7921E_LINK_PROBES &&
                      now >= MT7921E_LINK_QUIET_NS && now < 4000000000ULL;
    mt7921e_link_start(&link, now);
    verdict = MT7921E_LINK_OK;
    for(uint64_t end = now + 10000000000ULL; now < end && verdict != MT7921E_LINK_LOST;
        now += 100000000ULL)
        verdict = mt7921e_link_check(&link, now, 0);
    check("a silent access point is probed and given up only if it was heard before",
          silent_lost && verdict != MT7921E_LINK_LOST);
    mt7921e_ccmp_pn_init(&pn_state);
    mt7921e_crypto_wipe(frame_nonce, sizeof(frame_nonce));
    mt7921e_crypto_wipe(frame_aad, sizeof(frame_aad));

    return failed != 0;
}
