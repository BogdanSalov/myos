/* Host regression test: gcc -std=gnu99 -Ikernel/include -Ikernel/include/shared
 * test/mt7921e-tx-test.c kernel/drivers/net/mt7921e_tx.c -o /tmp/mt7921e-tx-test
 */
#include <drivers/net/mt7921e_tx.h>

#define CHECK(expr) do { if(!(expr)) return __LINE__; } while(0)

static uint32_t txd_word0(const uint8_t txd[MT7921E_TXD_SIZE]) {
    return (uint32_t)txd[0] | ((uint32_t)txd[1] << 8) |
           ((uint32_t)txd[2] << 16) | ((uint32_t)txd[3] << 24);
}

int main(void) {
    uint8_t txd[MT7921E_TXD_SIZE];
    uint8_t auth[30] = {0xb0};
    CHECK(mt7921e_txwi_build_80211(txd, auth, sizeof(auth),
                                   1U, 0U, 0U, 0) == 0);
    CHECK(((txd_word0(txd) >> 25) & 0x7fU) == MT7921E_TX_QUEUE_ALTX0);

    uint8_t eapol[32] = {0x08, 0x01};
    const uint8_t snap[8] = {0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0x8e};
    for(unsigned i = 0; i < sizeof(snap); i++)
        eapol[24U + i] = snap[i];
    CHECK(mt7921e_txwi_build_80211(txd, eapol, sizeof(eapol),
                                   1U, 0U, 0U, 0) == 0);
    CHECK(((txd_word0(txd) >> 25) & 0x7fU) == 0U);
    return 0;
}
