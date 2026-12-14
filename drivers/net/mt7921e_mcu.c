/*
 * MT7921E MCU packet framing.
 *
 * This file owns the MyOS-side packet representation. The register values and
 * wire layout are hardware protocol fields; no Linux driver structures or
 * runtime abstractions are used here.
 *
 * Transport submission, DMA activation and interrupt/poll completion are
 * intentionally separate stages. Building a packet does not start DMA.
 */
#include <types.h>
#include <lib/string.h>
#include <drivers/net/mt7921e_mcu.h>

#define MCU_PKT_ID                 0xa0U
#define MCU_TX_QUEUE               0x20U
#define MCU_TX_PACKET_FORMAT       2U
#define MCU_TX_HEADER_COMMAND      1U
#define MCU_TXD0_Q_SHIFT           25U
#define MCU_TXD0_FMT_SHIFT         23U
#define MCU_TXD1_LONG_FORMAT       (1U << 31)
#define MCU_TXD1_HDR_SHIFT         16U
#define MCU_PQ_ID                  ((1U << 15) | (MCU_TX_QUEUE << 10))
#define MCU_S2D_HOST_TO_WM         0U
#define MCU_SET_QUERY_NA           0U
#define MCU_SET_QUERY_SET          1U
#define MCU_SET_QUERY_QUERY        2U
#define MCU_ACK_REQUEST            0x01U

typedef struct __attribute__((packed, aligned(4))) {
    uint32_t txd[8];
    uint16_t length;
    uint16_t pq_id;
    uint8_t command;
    uint8_t packet_type;
    uint8_t set_query;
    uint8_t sequence;
    uint8_t uc_d2b0_rev;
    uint8_t ext_command;
    uint8_t source_index;
    uint8_t ext_command_ack;
    uint32_t reserved[5];
} mt7921e_mcu_txd_t;

typedef struct __attribute__((packed, aligned(4))) {
    uint32_t rxd[6];
    uint16_t length;
    uint16_t packet_type_id;
    uint8_t event_id;
    uint8_t sequence;
    uint8_t option;
    uint8_t reserved0;
    uint8_t ext_event_id;
    uint8_t reserved1[2];
    uint8_t source_index;
} mt7921e_mcu_rxd_t;

_Static_assert(sizeof(mt7921e_mcu_txd_t) == MT7921E_MCU_TXD_SIZE,
               "MT7921E MCU TXD size mismatch");
_Static_assert(sizeof(mt7921e_mcu_rxd_t) == MT7921E_MCU_RXD_SIZE,
               "MT7921E MCU RXD size mismatch");

static uint16_t load_le16(const void *ptr) {
    const uint8_t *p = (const uint8_t *) ptr;
    return (uint16_t) p[0] | ((uint16_t) p[1] << 8);
}

int mt7921e_mcu_build_command(void *output, size_t capacity,
                              uint8_t command, uint8_t ext_command,
                              uint8_t sequence, uint8_t flags,
                              const void *payload, size_t payload_length) {
    if(output == NULL || sequence == 0 || sequence > 15 ||
       (payload_length != 0 && payload == NULL) ||
       payload_length > MT7921E_MCU_MAX_PAYLOAD ||
       (flags & ~(MT7921E_MCU_F_QUERY | MT7921E_MCU_F_SET |
                  MT7921E_MCU_F_ACK)) != 0 ||
       ((flags & MT7921E_MCU_F_QUERY) && (flags & MT7921E_MCU_F_SET)))
        return -1;

    size_t total = sizeof(mt7921e_mcu_txd_t) + payload_length;
    if(total > capacity || total > 0xffffU)
        return -1;

    mt7921e_mcu_txd_t *txd = (mt7921e_mcu_txd_t *) output;
    memset(txd, 0, sizeof(*txd));

    /* Hardware TX descriptor: command packet routed to MCU RX queue 0. */
    txd->txd[0] = (uint32_t) total |
                  (MCU_TX_PACKET_FORMAT << MCU_TXD0_FMT_SHIFT) |
                  (MCU_TX_QUEUE << MCU_TXD0_Q_SHIFT);
    txd->txd[1] = MCU_TXD1_LONG_FORMAT |
                  (MCU_TX_HEADER_COMMAND << MCU_TXD1_HDR_SHIFT);

    txd->length = (uint16_t) (total - 32U);
    txd->pq_id = (uint16_t) MCU_PQ_ID;
    txd->command = command;
    txd->packet_type = MCU_PKT_ID;
    if(flags & MT7921E_MCU_F_QUERY)
        txd->set_query = MCU_SET_QUERY_QUERY;
    else if(flags & MT7921E_MCU_F_SET)
        txd->set_query = MCU_SET_QUERY_SET;
    else
        txd->set_query = MCU_SET_QUERY_NA;
    txd->sequence = sequence;
    txd->ext_command = ext_command;
    txd->source_index = MCU_S2D_HOST_TO_WM;
    txd->ext_command_ack =
        (uint8_t) ((ext_command != 0) && !!(flags & MT7921E_MCU_F_ACK));

    if(payload_length)
        memcpy((uint8_t *) output + sizeof(*txd), payload, payload_length);
    return (int) total;
}

int mt7921e_mcu_decode_event(const void *packet, size_t packet_length,
                             mt7921e_mcu_event_t *event) {
    if(packet == NULL || event == NULL ||
       packet_length < sizeof(mt7921e_mcu_rxd_t))
        return -1;

    const mt7921e_mcu_rxd_t *rxd =
        (const mt7921e_mcu_rxd_t *) packet;
    uint16_t payload_length = load_le16(&rxd->length);
    uint16_t packet_type = load_le16(&rxd->packet_type_id);

    if((size_t) payload_length > packet_length - sizeof(*rxd) ||
       (packet_type & 0xffU) != MCU_PKT_ID)
        return -1;

    event->sequence = rxd->sequence;
    event->event_id = rxd->event_id;
    event->ext_event_id = rxd->ext_event_id;
    event->source = rxd->source_index;
    event->payload = (const uint8_t *) packet + sizeof(*rxd);
    event->payload_length = payload_length;
    return 0;
}
