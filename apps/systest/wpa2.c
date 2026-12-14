#include <string.h>
#include <drivers/net/mt7921e_crypto.h>
#include <drivers/net/mt7921e_wpa2.h>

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

void test_wpa2(void (*check)(char *what, int ok)) {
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
        mt7921e_wpa2_derive_ptk(test_pmk, aa, spa, anonce, snonce, ptk) == 0 &&
        memcmp(ptk, expected_ptk, sizeof(ptk)) == 0;
    check("WPA2 PRF-512 PTK known vector", ptk_ok);
    int ordering_ok =
        mt7921e_wpa2_derive_ptk(test_pmk, spa, aa, snonce, anonce, ptk) == 0 &&
        memcmp(ptk, expected_ptk, sizeof(ptk)) == 0;
    check("WPA2 PTK is independent of input ordering", ordering_ok);

    uint8_t mic[16], expected_mic[16];
    static const char mic_hex[] = "8f7dbf60410e0f22e3c8469be296671c";
    static const char eapol[] = "test EAPOL frame";
    int mic_ok = decode_hex(mic_hex, expected_mic, sizeof(expected_mic)) == 0 &&
        mt7921e_wpa2_eapol_mic(ptk, eapol, sizeof(eapol) - 1U, mic) == 0 &&
        memcmp(mic, expected_mic, sizeof(mic)) == 0 &&
        mt7921e_wpa2_eapol_mic_verify(ptk, eapol, sizeof(eapol) - 1U,
                                      expected_mic) == 0;
    check("WPA2 EAPOL-Key HMAC-SHA1-128 MIC", mic_ok);

    mic[0] ^= 1U;
    int reject_ok = mt7921e_wpa2_eapol_mic_verify(
        ptk, eapol, sizeof(eapol) - 1U, mic) < 0;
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
    mpdu[body + 2U] = 0x88U; /* pairwise + ACK */
    mpdu[body + 12U] = 7U; /* replay counter */
    mt7921e_eapol_key_t parsed;
    int parse_ok = mt7921e_wpa2_parse_rx_key(
        mpdu, sizeof(mpdu), &parsed) == 1 &&
        parsed.eapol_version == 2U && parsed.descriptor_type == 2U &&
        parsed.key_info == 0x0088U && parsed.replay_counter == 7U &&
        parsed.key_data_length == 0U;
    check("WPA2 EAPOL-Key AP-to-station QoS frame parser", parse_ok);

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

    mt7921e_crypto_wipe(pmk, sizeof(pmk));
    mt7921e_crypto_wipe(expected_pmk, sizeof(expected_pmk));
    mt7921e_crypto_wipe(test_pmk, sizeof(test_pmk));
    mt7921e_crypto_wipe(ptk, sizeof(ptk));
    mt7921e_crypto_wipe(expected_ptk, sizeof(expected_ptk));
    mt7921e_crypto_wipe(mic, sizeof(mic));
    mt7921e_crypto_wipe(expected_mic, sizeof(expected_mic));
}
