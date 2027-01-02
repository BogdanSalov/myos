/* The transmit descriptors of the MT7921 driver, run by test/wifi-host-test.sh */
#include <drivers/net/mt7921e_tx.h>

#define CHECK(expr) do { if(!(expr)) return __LINE__; } while(0)

static uint32_t read_word(const uint8_t *txd) {
    return (uint32_t)txd[0] | ((uint32_t)txd[1] << 8) |
           ((uint32_t)txd[2] << 16) | ((uint32_t)txd[3] << 24);
}

int main(void) {
    mt7921e_tx_info_t info = {.wlan_index = 1U};
    uint8_t txd[MT7921E_TXD_SIZE];
    uint8_t auth[30] = {0xb0};
    CHECK(mt7921e_txwi_build(txd, auth, sizeof(auth), &info) == 0);
    CHECK(((read_word(txd) >> 25) & 0x7fU) == MT7921E_TX_QUEUE_ALTX0);

    CHECK(read_word(txd + 4) == 0x80026001U); /* 802.11, 12 halfwords, WCID 1 */
    CHECK(read_word(txd + 8) == 0x8000200bU);

    uint8_t txp[MT7921E_TXP_SIZE];
    for(unsigned i = 0; i < sizeof(txp); i++)
        txp[i] = 0xffU;
    mt7921e_txp_build(txp, 0U, 0x12345678U, sizeof(auth));
    CHECK(read_word(txp) == 0x8000U); /* Slot zero must also be valid. */
    CHECK(read_word(txp + 4) == 0U);
    CHECK(read_word(txp + 8) == 0x12345678U);
    CHECK(read_word(txp + 12) == 0x801eU);
    for(unsigned i = 16; i < sizeof(txp); i++)
        CHECK(txp[i] == 0U);
    mt7921e_txp_build(txp, 127U, 0U, 512U);
    CHECK(read_word(txp) == 0x807fU);

    uint8_t eapol[32] = {0x08, 0x01};
    const uint8_t snap[8] = {0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0x8e};
    for(unsigned i = 0; i < sizeof(snap); i++)
        eapol[24U + i] = snap[i];
    CHECK(mt7921e_txwi_build(txd, eapol, sizeof(eapol), &info) == 0);
    CHECK(((read_word(txd) >> 25) & 0x7fU) == 1U);        /* best effort */
    uint8_t open_data[33] = {0x08, 0x01, [24]=0xaa, [25]=0xaa, [26]=3, [30]=8};
    CHECK(mt7921e_txwi_build(txd, open_data, sizeof(open_data), &info) < 0);
    info.open_network = 1U;
    CHECK(mt7921e_txwi_build(txd, open_data, sizeof(open_data), &info) == 0);
    CHECK(!(read_word(txd+12)&2U));
    info.open_network = 0U;
    uint8_t qos[27] = {0x88, 0x41};
    qos[24] = 5U;
    CHECK(mt7921e_txwi_build(txd, qos, sizeof(qos),
                             &(mt7921e_tx_info_t){.wlan_index = 3U, .own_mac_index = 2U, .wmm = 1U}) == 0);
    CHECK(read_word(txd + 4) == 0x82526803U);
    CHECK(((read_word(txd) >> 25) & 0x7fU) == 6U);        /* video, WMM set 1 */
    /* An ADDBA request names its TID to the hardware. */
    uint8_t addba[33] = {0xd0, 0x40, [24] = 3, [27] = 5U << 2};
    CHECK(mt7921e_txwi_build(txd, addba, sizeof(addba), &info) == 0);
    CHECK(((read_word(txd + 4) >> 20) & 7U) == 5U && read_word(txd + 20) == 1U << 14);
    CHECK(read_word(txd + 12) & 2U);
    auth[4] = 0xffU;
    CHECK(mt7921e_txwi_build(txd, auth, sizeof(auth), &info) == 0);
    CHECK(read_word(txd + 8) & (1U << 10));
    CHECK((read_word(txd + 12) & 0x11U) == 1U);
    return 0;
}
