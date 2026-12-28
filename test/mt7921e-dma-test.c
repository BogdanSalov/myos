/* The DMA rings of the MT7921 driver, run by test/wifi-host-test.sh */
#include "../kernel/drivers/net/mt7921e_dma.c"

#define CHECK(expr) do { if(!(expr)) return __LINE__; } while(0)

uint64_t spin_lock_irqsave(spinlock_t *lock) { (void)lock; return 0; }
void spin_unlock_irqrestore(spinlock_t *lock, uint64_t flags) { (void)lock; (void)flags; }

int main(void) {
    uint8_t packet[47] = {[3] = 2U << 3};
    const uint8_t *mpdu = packet;
    size_t length = 99U;
    int8_t rssi;
    uint8_t channel;
    CHECK(mt7921e_rx_decode(packet, sizeof(packet), NULL, &length, &rssi, &channel, NULL) < 0);
    CHECK(mt7921e_rx_decode(packet, sizeof(packet), &mpdu, &length, &rssi, &channel, NULL) < 0);
    CHECK(mpdu == NULL && length == 0U);
    mt7921e_tx_slot_t slots[2] = {0};
    mt7921e_dma_desc_t desc[2] = {0};
    data_tx_ring.slots = slots;
    data_tx_ring.desc = desc;
    data_tx_ring.count = 2;
    slots[0].busy = slots[1].busy = 1;
    slots[0].awaiting_tx_free = slots[1].awaiting_tx_free = 1;
    desc[0].ctrl = MT7921E_DESC_DMA_DONE;
    CHECK(tx_reclaim(&data_tx_ring) == 0);

    /* WCID marker, out-of-range ID, token 1, token 0. */
    uint8_t notify[24] = {24, 0, 3, 6U << 3, [11] = 0x80, [14] = 5, [18] = 1};
    CHECK(consume_tx_free(notify, sizeof(notify) - 1) == 1);
    CHECK(slots[0].awaiting_tx_free && slots[1].awaiting_tx_free);
    CHECK(consume_tx_free(notify, sizeof(notify)) == 1);
    CHECK(tx_reclaim(&data_tx_ring) == 1);
    CHECK(!slots[0].busy && slots[1].busy);
    desc[1].ctrl = MT7921E_DESC_DMA_DONE;
    CHECK(tx_reclaim(&data_tx_ring) == 1);
    return 0;
}
