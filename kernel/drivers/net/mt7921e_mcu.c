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
#include <shared/string.h>
#include <drivers/net/mt7921e_mcu.h>
#include <drivers/net/mt7921e_mcu_sta.h>
#include <drivers/net/mt7921e_dma.h>
#include <mm/memory.h>
#include <arch/x86_64/clock.h>
#include <proc/spinlock.h>
#include <kmsg.h>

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
#define MCU_SET_QUERY_QUERY        0U
#define MCU_SET_QUERY_SET          1U
#define MCU_SET_QUERY_NA           3U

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

typedef struct __attribute__((packed, aligned(4))) {
    uint32_t txd[8];
    uint16_t length;
    uint16_t command_id;
    uint8_t reserved0;
    uint8_t packet_type;
    uint8_t fragment;
    uint8_t sequence;
    uint16_t checksum;
    uint8_t source_index;
    uint8_t option;
    uint8_t reserved1[4];
} mt7921e_mcu_uni_txd_t;

_Static_assert(sizeof(mt7921e_mcu_uni_txd_t) == MT7921E_MCU_UNI_TXD_SIZE,
               "MT7921E unified MCU TXD size mismatch");
_Static_assert(__builtin_offsetof(mt7921e_mcu_uni_txd_t, command_id) == 34U,
               "MT7921E unified command ID offset mismatch");
_Static_assert(__builtin_offsetof(mt7921e_mcu_uni_txd_t, option) == 43U,
               "MT7921E unified command option offset mismatch");

static uint16_t load_le16(const void *ptr) {
    const uint8_t *p = (const uint8_t *) ptr;
    return (uint16_t) p[0] | ((uint16_t) p[1] << 8);
}

/* Preserve malformed RXD evidence before recycling its DMA descriptor. */
static void mcu_log_malformed_event(const void *packet, size_t length) {
    const uint8_t *p = (const uint8_t *) packet;
    if(packet == NULL || length < MT7921E_MCU_RXD_SIZE) {
        printk(KERN_WARNING "mt7921e: malformed MCU RX length=%lu (<%u)\n",
               (unsigned long) length, MT7921E_MCU_RXD_SIZE);
        return;
    }
    printk(KERN_WARNING
           "mt7921e: malformed MCU RX len=%lu rxd_len=%u pkt_type=0x%04x "
           "eid=0x%02x seq=%u option=0x%02x ext=0x%02x src=%u\n",
           (unsigned long) length, load_le16(p + 24U),
           load_le16(p + 26U), p[28], p[29], p[30], p[32], p[35]);
    if(length >= 44U)
        printk(KERN_WARNING
               "mt7921e: malformed MCU RX TLV prefix="
               "%02x %02x %02x %02x %02x %02x %02x %02x\n",
               p[36], p[37], p[38], p[39], p[40], p[41], p[42], p[43]);
}
/*
 * Submit a validated Connac2 CHANNEL_SWITCH request. The pure payload builder
 * lives in mt7921e_mcu_sta.c so it can be exercised by the userspace systest.
 */
int mt7921e_mcu_set_channel(uint8_t band, uint8_t channel,
                            uint8_t spatial_streams, uint32_t timeout_ms) {
    uint8_t payload[MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE];
    int length = mt7921e_mcu_build_channel_switch(
        payload, sizeof(payload), band, channel, spatial_streams);
    if(length < 0)
        return -1;
    uint8_t response[16];
    size_t response_length = 0U;
    int result = mt7921e_mcu_send(0xedU, 0x08U, MT7921E_MCU_F_SET,
                                  payload, (size_t)length, response,
                                  sizeof(response), &response_length,
                                  timeout_ms);
    memset(response, 0, sizeof(response));
    memset(payload, 0, sizeof(payload));
    return result;
}

/*
 * Linux mt7921_mcu_set_chan_info(SET_RX_PATH) uses the same 76-byte
 * channel-info request as CHANNEL_SWITCH, but rx_streams is an antenna
 * bitmask rather than a stream count. Start on 2.4 GHz channel 1; this is
 * only the initial RX-path configuration, not a regulatory channel list.
 */
/*
 * Match mt7921_regd_ww in Linux mt7921/regd.c: the conservative world
 * fallback contains only 2.4 GHz channels 1..11. The Connac2 channel-domain
 * header and channel records match mt76_connac_mcu_set_channel_domain().
 * Do not advertise 5 GHz/6 GHz until MyOS has a regulatory database.
 */
int mt7921e_mcu_set_world_channel_domain(uint32_t timeout_ms) {
    enum { HEADER_SIZE = 12U, CHANNEL_SIZE = 8U, CHANNEL_COUNT = 11U };
    uint8_t payload[HEADER_SIZE + CHANNEL_SIZE * CHANNEL_COUNT];
    memset(payload, 0, sizeof(payload));
    payload[0] = '0';
    payload[1] = '0';
    payload[4] = 0U; /* 2.4 GHz: BW_20_40M */
    payload[5] = 3U; /* 5 GHz width capability, no channels advertised */
    payload[6] = 3U; /* 6 GHz width capability, no channels advertised */
    payload[8] = CHANNEL_COUNT;
    payload[9] = 0U;
    payload[10] = 0U;
    for(uint8_t channel = 1U; channel <= CHANNEL_COUNT; channel++) {
        size_t offset = HEADER_SIZE + (size_t)(channel - 1U) * CHANNEL_SIZE;
        payload[offset] = channel; /* le16 hw_value */
        /* pad and flags remain zero, matching the world fallback rule. */
    }
    int result = mt7921e_mcu_send_no_response(
        0x0fU, 0U, 0U, payload, sizeof(payload), timeout_ms);
    memset(payload, 0, sizeof(payload));
    return result;
}

int mt7921e_mcu_set_rx_path(uint8_t band, uint8_t channel,
                            uint8_t spatial_streams, uint32_t timeout_ms) {
    if(spatial_streams == 0U || spatial_streams > 4U)
        return -1;
    uint8_t payload[MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE];
    int length = mt7921e_mcu_build_channel_switch(
        payload, sizeof(payload), band, channel, spatial_streams);
    if(length < 0)
        return -1;

    payload[4] = (uint8_t)((1U << spatial_streams) - 1U);
    payload[5] = 0U; /* CH_SWITCH_NORMAL */
    uint8_t response[16];
    size_t response_length = 0U;
    int result = mt7921e_mcu_send(0xedU, 0x4eU, MT7921E_MCU_F_SET,
                                  payload, (size_t)length, response,
                                  sizeof(response), &response_length,
                                  timeout_ms);
    memset(response, 0, sizeof(response));
    memset(payload, 0, sizeof(payload));
    return result;
}

int mt7921e_mcu_build_command(void *output, size_t capacity,
                              uint8_t command, uint8_t ext_command,
                              uint8_t sequence, uint8_t flags,
                              const void *payload, size_t payload_length) {
    if(output == NULL || sequence == 0 || sequence > 15 ||
       (payload_length != 0 && payload == NULL) ||
       payload_length > MT7921E_MCU_MAX_PAYLOAD ||
       (flags & ~(MT7921E_MCU_F_QUERY | MT7921E_MCU_F_SET)) != 0 ||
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
    txd->ext_command_ack = (uint8_t) (ext_command != 0);

    if(payload_length)
        memcpy((uint8_t *) output + sizeof(*txd), payload, payload_length);
    return (int) total;
}

static int mcu_build_uni_command(void *output, size_t capacity,
                                    uint8_t command_id, uint8_t sequence,
                                    uint8_t flags, const void *payload,
                                    size_t payload_length) {
    if(output == NULL || sequence == 0 || sequence > 15 ||
       (payload_length && payload == NULL) ||
       payload_length > MT7921E_MCU_MAX_PAYLOAD ||
       (flags != MT7921E_MCU_F_SET && flags != MT7921E_MCU_F_QUERY))
        return -1;

    size_t total = sizeof(mt7921e_mcu_uni_txd_t) + payload_length;
    if(total > capacity || total > 0xffffU)
        return -1;

    mt7921e_mcu_uni_txd_t *txd = (mt7921e_mcu_uni_txd_t *) output;
    memset(txd, 0, sizeof(*txd));
    txd->txd[0] = (uint32_t) total |
                  (MCU_TX_PACKET_FORMAT << MCU_TXD0_FMT_SHIFT) |
                  (MCU_TX_QUEUE << MCU_TXD0_Q_SHIFT);
    txd->txd[1] = MCU_TXD1_LONG_FORMAT |
                  (MCU_TX_HEADER_COMMAND << MCU_TXD1_HDR_SHIFT);
    txd->length = (uint16_t) (total - 32U);
    txd->command_id = command_id;
    txd->packet_type = MCU_PKT_ID;
    txd->sequence = sequence;
    txd->source_index = MCU_S2D_HOST_TO_WM;
    /* ACK | UNI | SET for writes; ACK | UNI for queries. */
    txd->option = (uint8_t) (0x03U |
                    (flags == MT7921E_MCU_F_SET ? 0x04U : 0U));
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

    /*
     * Connac2 RXD.length counts bytes after the 24-byte hardware RXD
     * prefix, including the remaining 12 bytes of this MCU RXD header.
     * Thus the payload starts at byte 36 and has length RXD.length - 12.
     * Short ACKs have RXD.length == 12 and no payload.
     *
     * RXD.packet_type_id is an RX routing/type field, not TX MCU_PKT_ID;
     * firmware capability responses may use pkt_type_id 0x3800 and eid
     * 0xec. Match the transaction sequence instead of rejecting those.
     */
    if(payload_length < 12U ||
       (size_t) payload_length > packet_length - 24U)
        return -1;

    event->sequence = rxd->sequence;
    event->event_id = rxd->event_id;
    event->ext_event_id = rxd->ext_event_id;
    event->source = rxd->source_index;
    event->payload = (const uint8_t *) packet + sizeof(*rxd);
    event->payload_length = (size_t) payload_length - 12U;
    return 0;
}

/* One command is outstanding at a time until IRQ-driven completion exists. */
static spinlock_t mcu_state_lock = SPINLOCK_INIT("mt7921e mcu");
static uint8_t mcu_next_sequence = 1;
static int mcu_transaction_active;
static int mcu_transport_fault;

#define MCU_EVENT_QUEUE_COUNT 8U
#define MCU_EVENT_PACKET_MAX  2048U

typedef struct {
    uint16_t length;
    uint8_t data[MCU_EVENT_PACKET_MAX];
} mt7921e_queued_event_t;

static spinlock_t mcu_event_lock = SPINLOCK_INIT("mt7921e events");
static mt7921e_queued_event_t mcu_events[MCU_EVENT_QUEUE_COUNT];
static uint8_t mcu_event_head;
static uint8_t mcu_event_count;
static uint32_t mcu_event_dropped;
static uint8_t mcu_scan_done_sequence;

static uint32_t load_le32(const void *ptr);

#define MT7921E_RXD0_PKT_TYPE_SHIFT 27U
#define MT7921E_RXD0_PKT_TYPE_MASK  0x1fU
#define MT7921E_PKT_TYPE_RX_EVENT   7U

/*
 * WFDMA MCU RX rings can also deliver TX status and other packet types.
 * Only RX_EVENT contains the Connac2 MCU event header consumed below.
 */
static int mcu_rx_is_event_packet(const void *packet, size_t length) {
    if(packet == NULL || length < sizeof(uint32_t))
        return 0;
    uint32_t rxd0 = load_le32(packet);
    unsigned type = (unsigned)((rxd0 >> MT7921E_RXD0_PKT_TYPE_SHIFT) &
                               MT7921E_RXD0_PKT_TYPE_MASK);
    return type == MT7921E_PKT_TYPE_RX_EVENT;
}

static volatile uint32_t mcu_non_event_log_budget;

static int mcu_event_enqueue(const void *packet, size_t length) {
    if(packet == NULL || length < MT7921E_MCU_RXD_SIZE ||
       length > MCU_EVENT_PACKET_MAX)
        return 0;

    mt7921e_mcu_event_t decoded;
    int is_scan_done =
        mt7921e_mcu_decode_event(packet, length, &decoded) == 0 &&
        decoded.event_id == 0x0dU && decoded.payload_length >= 1U;

    uint64_t irq_flags = spin_lock_irqsave(&mcu_event_lock);
    if(is_scan_done)
        mcu_scan_done_sequence = decoded.payload[0];
    if(mcu_event_count == MCU_EVENT_QUEUE_COUNT) {
        mcu_event_dropped++;
        spin_unlock_irqrestore(&mcu_event_lock, irq_flags);
        return 0;
    }

    uint8_t index = (uint8_t) ((mcu_event_head + mcu_event_count) %
                               MCU_EVENT_QUEUE_COUNT);

    memcpy(mcu_events[index].data, packet, length);
    mcu_events[index].length = (uint16_t) length;
    mcu_event_count++;
    spin_unlock_irqrestore(&mcu_event_lock, irq_flags);
    return 1;
}

uint32_t mt7921e_mcu_event_dropped(void) {
    uint64_t irq_flags = spin_lock_irqsave(&mcu_event_lock);
    uint32_t dropped = mcu_event_dropped;
    spin_unlock_irqrestore(&mcu_event_lock, irq_flags);
    return dropped;
}

uint8_t mt7921e_mcu_scan_done_sequence(void) {
    uint64_t irq_flags = spin_lock_irqsave(&mcu_event_lock);
    uint8_t sequence = mcu_scan_done_sequence;
    spin_unlock_irqrestore(&mcu_event_lock, irq_flags);
    return sequence;
}

int mt7921e_mcu_poll_events(int budget) {
    if(budget <= 0)
        return 0;
    if(budget > 64)
        budget = 64;

    uint64_t irq_flags = spin_lock_irqsave(&mcu_state_lock);
    if(mcu_transaction_active || mcu_transport_fault) {
        spin_unlock_irqrestore(&mcu_state_lock, irq_flags);
        return 0;
    }
    /* Reserve the single RX consumer while draining the hardware ring. */
    mcu_transaction_active = 1;
    spin_unlock_irqrestore(&mcu_state_lock, irq_flags);

    uint8_t packet[MCU_EVENT_PACKET_MAX];
    int queued = 0;
    for(int i = 0; i < budget; i++) {
        size_t received = 0;
        int poll = mt7921e_dma_rx_poll(packet, sizeof(packet), &received);
        if(poll == 0)
            break;
        if(poll < 0) {
            if(poll == -2)
                break;
            continue;
        }

        /* Do not interpret TXS/normal RX packets as MCU event headers. */
        if(!mcu_rx_is_event_packet(packet, received)) {
            uint32_t budget = __atomic_load_n(&mcu_non_event_log_budget,
                                               __ATOMIC_RELAXED);
            if(budget < 8U &&
               __atomic_fetch_add(&mcu_non_event_log_budget, 1U,
                                  __ATOMIC_RELAXED) < 8U) {
                uint32_t rxd0 = received >= sizeof(uint32_t) ? load_le32(packet) : 0U;
                printk(KERN_WARNING
                       "mt7921e: skip non-MCU RX packet len=%lu rxd0=%08x type=%u\n",
                       (unsigned long)received, rxd0,
                       (unsigned)((rxd0 >> MT7921E_RXD0_PKT_TYPE_SHIFT) &
                                  MT7921E_RXD0_PKT_TYPE_MASK));
            }
            continue;
        }

        mt7921e_mcu_event_t event;
        if(mt7921e_mcu_decode_event(packet, received, &event) == 0) {
            queued += mcu_event_enqueue(packet, received);
        } else {
            mcu_log_malformed_event(packet, received);
        }
    }

    irq_flags = spin_lock_irqsave(&mcu_state_lock);
    mcu_transaction_active = 0;
    spin_unlock_irqrestore(&mcu_state_lock, irq_flags);
    return queued;
}

int mt7921e_mcu_event_read(mt7921e_mcu_event_t *event,
                           void *packet_buffer, size_t packet_capacity,
                           size_t *packet_length) {
    if(event == NULL || packet_buffer == NULL || packet_length == NULL)
        return -1;
    *packet_length = 0;

    uint64_t irq_flags = spin_lock_irqsave(&mcu_event_lock);
    if(mcu_event_count == 0) {
        spin_unlock_irqrestore(&mcu_event_lock, irq_flags);
        return 0;
    }

    mt7921e_queued_event_t *queued = &mcu_events[mcu_event_head];
    if(queued->length > packet_capacity) {
        *packet_length = queued->length;
        spin_unlock_irqrestore(&mcu_event_lock, irq_flags);
        return -2;
    }

    size_t length = queued->length;
    memcpy(packet_buffer, queued->data, length);
    mcu_event_head = (uint8_t) ((mcu_event_head + 1U) %
                                MCU_EVENT_QUEUE_COUNT);
    mcu_event_count--;
    spin_unlock_irqrestore(&mcu_event_lock, irq_flags);

    if(mt7921e_mcu_decode_event(packet_buffer, length, event) < 0)
        return -1;
    *packet_length = length;
    return 1;
}

static int mcu_send_internal(uint8_t command, uint8_t ext_command,
                              uint8_t flags, const void *payload,
                              size_t payload_length, void *response,
                              size_t response_capacity, size_t *response_length,
                              uint32_t timeout_ms, int unified, int no_response) {
    if(response_length == NULL || (response_capacity && response == NULL) ||
       timeout_ms == 0 || timeout_ms > 10000U)
        return -1;
    *response_length = 0;

    uint64_t irq_flags = spin_lock_irqsave(&mcu_state_lock);
    if(mcu_transaction_active || mcu_transport_fault) {
        spin_unlock_irqrestore(&mcu_state_lock, irq_flags);
        return -1;
    }
    mcu_transaction_active = 1;
    uint8_t sequence = mcu_next_sequence;
    mcu_next_sequence++;
    if(mcu_next_sequence > 15)
        mcu_next_sequence = 1;
    spin_unlock_irqrestore(&mcu_state_lock, irq_flags);

    uint8_t *tx_packet = (uint8_t *) kmalloc(4096);
    uint8_t *rx_packet = (uint8_t *) kmalloc(4096);
    int result = -1;
    int tx_completed = 0;
    int got_response = no_response ? 1 : 0;
    int packet_length = -1;
    if(tx_packet == NULL || rx_packet == NULL)
        goto out;

    if(unified)
        packet_length = mcu_build_uni_command(tx_packet, 4096, command,
                                              sequence, flags, payload,
                                              payload_length);
    else
        packet_length = mt7921e_mcu_build_command(
            tx_packet, 4096, command, ext_command, sequence, flags,
            payload, payload_length);
    if(packet_length < 0)
        goto out;
    printk(KERN_INFO
           "mt7921e: MCU TX begin cmd=0x%02x ext=0x%02x seq=%u mode=%s flags=0x%02x payload=%lu packet=%d\n",
           command, ext_command, sequence, unified ? "UNI" : "legacy",
           flags, (unsigned long)payload_length, packet_length);
    if(packet_length >= 48) {
        printk(KERN_INFO "mt7921e: MCU TXD=%02x%02x%02x%02x%02x%02x%02x%02x header=%02x%02x%02x%02x%02x%02x%02x%02x\n",
               tx_packet[0], tx_packet[1], tx_packet[2], tx_packet[3],
               tx_packet[4], tx_packet[5], tx_packet[6], tx_packet[7],
               tx_packet[32], tx_packet[33], tx_packet[34], tx_packet[35],
               tx_packet[36], tx_packet[37], tx_packet[38], tx_packet[39]);
    }
    if(mt7921e_dma_tx_submit(0, tx_packet, (size_t) packet_length) < 0) {
        printk(KERN_ERR "mt7921e: MCU TX submit failed cmd=0x%02x seq=%u\n",
               command, sequence);
        goto out;
    }
    if(no_response)
        result = 0;

    for(uint32_t elapsed = 0; elapsed < timeout_ms; elapsed++) {
        if(!tx_completed && mt7921e_dma_tx_reclaim(0) != 0) {
            tx_completed = 1;
            printk(KERN_INFO "mt7921e: MCU TX DMA done cmd=0x%02x seq=%u\n",
                   command, sequence);
        }

        if(!got_response) {
            size_t received = 0;
            int poll = mt7921e_dma_rx_poll(rx_packet, 4096, &received);
            if(poll == 1) {
                /* TXS/normal RX share the ring but are not MCU replies. */
                if(!mcu_rx_is_event_packet(rx_packet, received)) {
                    uint32_t rxd0 = received >= sizeof(uint32_t) ? load_le32(rx_packet) : 0U;
                    uint32_t budget = __atomic_load_n(&mcu_non_event_log_budget,
                                                       __ATOMIC_RELAXED);
                    if(budget < 8U &&
                       __atomic_fetch_add(&mcu_non_event_log_budget, 1U,
                                          __ATOMIC_RELAXED) < 8U) {
                        printk(KERN_WARNING
                               "mt7921e: skip non-MCU RX while waiting cmd=0x%02x len=%lu rxd0=%08x type=%u\n",
                               command, (unsigned long)received, rxd0,
                               (unsigned)((rxd0 >> MT7921E_RXD0_PKT_TYPE_SHIFT) &
                                          MT7921E_RXD0_PKT_TYPE_MASK));
                    }
                    continue;
                }
                printk(KERN_INFO "mt7921e: MCU RX packet cmd=0x%02x want_seq=%u len=%lu rxd_len=%u type=%u eid=%u seq=%u opt=%u ext=%u src=%u\n",
                       command, sequence, (unsigned long)received,
                       received >= 36U ? (unsigned)(rx_packet[24] | ((uint16_t)rx_packet[25] << 8)) : 0U,
                       received >= 36U ? rx_packet[26] : 0U,
                       received >= 36U ? rx_packet[28] : 0U,
                       received >= 36U ? rx_packet[29] : 0U,
                       received >= 36U ? rx_packet[30] : 0U,
                       received >= 36U ? rx_packet[32] : 0U,
                       received >= 36U ? rx_packet[35] : 0U);
                if(received >= 52U)
                    printk(KERN_INFO "mt7921e: MCU RX payload[0..15]=%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x\n",
                           rx_packet[36], rx_packet[37], rx_packet[38], rx_packet[39],
                           rx_packet[40], rx_packet[41], rx_packet[42], rx_packet[43],
                           rx_packet[44], rx_packet[45], rx_packet[46], rx_packet[47],
                           rx_packet[48], rx_packet[49], rx_packet[50], rx_packet[51]);
                /*
                 * Connac2 PATCH_SEM_CONTROL and PATCH_FINISH_REQ responses
                 * are special: Linux consumes the RXD ext_eid byte at offset
                 * 32 as the status, rather than decoding a normal payload.
                 * These responses can be exactly one 36-byte RXD with no
                 * trailing payload (e.g. rxd->length == 12).
                 */
                if(!unified && received >= sizeof(mt7921e_mcu_rxd_t) &&
                   load_le16(rx_packet + 24U) == 12U) {
                    /*
                     * Connac2 short MCU acknowledgements may consist of the
                     * 36-byte RXD only (RXD length field == 12). Linux accepts
                     * these by matching seq and pulling the RXD, without
                     * requiring a normal event payload or pkt_type_id == 0xa0.
                     * PATCH_SEM_CONTROL and PATCH_FINISH_REQ return status in
                     * RXD.ext_eid (byte 32); other legacy commands are plain ACKs.
                     */
                    const mt7921e_mcu_rxd_t *rxd =
                        (const mt7921e_mcu_rxd_t *) rx_packet;
                    if(rxd->sequence != sequence) {
                        mcu_event_enqueue(rx_packet, received);
                    } else if(command == 0x10U || command == 0x07U) {
                        if(response_capacity < 1U) {
                            *response_length = 1U;
                            result = -2;
                        } else {
                            if(response)
                                ((uint8_t *) response)[0] = rxd->ext_event_id;
                            *response_length = 1U;
                            result = 0;
                        }
                        got_response = 1;
                    } else {
                        *response_length = 0U;
                        result = 0;
                        got_response = 1;
                    }
                } else {
                    mt7921e_mcu_event_t event;
                    if(mt7921e_mcu_decode_event(rx_packet, received, &event) == 0) {
                    if(event.sequence != sequence) {
                        mcu_event_enqueue(rx_packet, received);
                    } else if(unified) {
                        if(event.event_id != 0x01U || event.payload_length < 8U ||
                           event.payload[0] != command) {
                            mcu_event_enqueue(rx_packet, received);
                        } else {
                            uint32_t status = load_le32(event.payload + 4U);
                            if(response && response_capacity >= event.payload_length)
                                memcpy(response, event.payload, event.payload_length);
                            *response_length = event.payload_length;
                            result = status == 0 ? 0 : -1;
                            got_response = 1;
                        }
                    } else {
                        if(event.payload_length > response_capacity) {
                            *response_length = event.payload_length;
                            result = -2;
                        } else {
                            if(event.payload_length && response)
                                memcpy(response, event.payload, event.payload_length);
                            *response_length = event.payload_length;
                            result = 0;
                        }
                        got_response = 1;
                    }
                    } else {
                        printk(KERN_ERR "mt7921e: MCU RX decode rejected cmd=0x%02x seq=%u len=%lu\n",
                               command, sequence, (unsigned long)received);
                        mcu_log_malformed_event(rx_packet, received);
                    }
                }
            } else if(poll == -1) {
                printk(KERN_WARNING "mt7921e: discarded malformed MCU RX descriptor\n");
            } else if(poll == -2) {
                result = -1;
                goto out;
            }
        }

        if(got_response && tx_completed)
            goto out;
        mdelay(1);
    }

    printk(KERN_ERR "mt7921e: MCU command 0x%02x sequence %u timed out (tx_done=%u response=%u)\n",
           command, sequence, (unsigned)tx_completed, (unsigned)got_response);
    mt7921e_dma_debug_dump(0);
    mt7921e_dma_rx_debug_dump();
out:
    if(!tx_completed && mt7921e_dma_tx_reclaim(0) != 0)
        tx_completed = 1;
    if(!tx_completed && packet_length > 0) {
        result = -1;
        irq_flags = spin_lock_irqsave(&mcu_state_lock);
        mcu_transport_fault = 1;
        spin_unlock_irqrestore(&mcu_state_lock, irq_flags);
        printk(KERN_ERR "mt7921e: MCU TX did not complete; transport disabled\n");
    }
    if(tx_packet)
        kfree(tx_packet);
    if(rx_packet)
        kfree(rx_packet);

    if(result == 0)
        printk(KERN_INFO "mt7921e: MCU transaction complete cmd=0x%02x seq=%u response_len=%lu\n",
               command, sequence, (unsigned long)*response_length);
    else
        printk(KERN_ERR "mt7921e: MCU transaction failed cmd=0x%02x seq=%u result=%d response_len=%lu\n",
               command, sequence, result, (unsigned long)*response_length);

    irq_flags = spin_lock_irqsave(&mcu_state_lock);
    mcu_transaction_active = 0;
    spin_unlock_irqrestore(&mcu_state_lock, irq_flags);
    return result;
}

int mt7921e_mcu_send(uint8_t command, uint8_t ext_command, uint8_t flags,
                    const void *payload, size_t payload_length,
                    void *response, size_t response_capacity,
                    size_t *response_length, uint32_t timeout_ms) {
    return mcu_send_internal(command, ext_command, flags, payload,
                             payload_length, response, response_capacity,
                             response_length, timeout_ms, 0, 0);
}

int mt7921e_mcu_send_uni(uint8_t command_id, uint8_t flags,
                         const void *payload, size_t payload_length,
                         uint32_t timeout_ms) {
    size_t response_length = 0;
    uint8_t response[16];
    return mcu_send_internal(command_id, 0, flags, payload, payload_length,
                             response, sizeof(response), &response_length,
                             timeout_ms, 1, 0);
}

int mt7921e_mcu_send_no_response(uint8_t command, uint8_t ext_command,
                                 uint8_t flags, const void *payload,
                                 size_t payload_length,
                                 uint32_t timeout_ms) {
    size_t response_length = 0;
    return mcu_send_internal(command, ext_command, flags, payload,
                             payload_length, NULL, 0, &response_length,
                             timeout_ms, 0, 1);
}

static uint32_t load_le32(const void *ptr) {
    const uint8_t *p = (const uint8_t *) ptr;
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) |
           ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

/*
 * GET_NIC_CAPAB returns a count followed by bounded {type,length,data} TLVs.
 * Unknown TLVs are skipped so newer firmware can extend the response.
 */
int mt7921e_mcu_get_capabilities(mt7921e_mcu_capabilities_t *capabilities) {
    if(capabilities == NULL)
        return -1;
    memset(capabilities, 0, sizeof(*capabilities));

    uint8_t response[MT7921E_MCU_MAX_PAYLOAD];
    size_t response_length = 0;
    printk(KERN_INFO "mt7921e: GET_NIC_CAPAB: sending CE query command=0x8a\n");
    if(mt7921e_mcu_send(0x8aU, 0, MT7921E_MCU_F_QUERY,
                        NULL, 0, response, sizeof(response),
                        &response_length, 3000U) < 0) {
        printk(KERN_ERR "mt7921e: GET_NIC_CAPAB: MCU transaction failed\n");
        return -1;
    }
    printk(KERN_INFO "mt7921e: GET_NIC_CAPAB: response received (%lu bytes)\n",
           (unsigned long)response_length);
    if(response_length < 4U) {
        printk(KERN_ERR "mt7921e: GET_NIC_CAPAB: response too short (%lu < 4)\n",
               (unsigned long)response_length);
        return -1;
    }

    uint16_t count = (uint16_t) response[0] |
                     ((uint16_t) response[1] << 8);
    printk(KERN_INFO "mt7921e: GET_NIC_CAPAB: firmware reports %u TLV element(s)\n",
           count);
    size_t offset = 4U;
    for(uint16_t i = 0; i < count; i++) {
        if(offset > response_length || response_length - offset < 8U) {
            printk(KERN_ERR "mt7921e: GET_NIC_CAPAB: TLV %u header truncated at offset %lu (response=%lu)\n",
                   i, (unsigned long)offset, (unsigned long)response_length);
            return -1;
        }
        uint32_t type = load_le32(response + offset);
        uint32_t length = load_le32(response + offset + 4U);
        offset += 8U;
        printk(KERN_INFO "mt7921e: GET_NIC_CAPAB: TLV %u type=%u len=%u offset=%lu\n",
               i, type, length, (unsigned long)offset);
        if(length > response_length - offset) {
            printk(KERN_ERR "mt7921e: GET_NIC_CAPAB: TLV %u overruns response (len=%u remaining=%lu)\n",
                   i, length, (unsigned long)(response_length - offset));
            return -1;
        }

        const uint8_t *value = response + offset;
        if(type == 7U) { /* MT_NIC_CAP_MAC_ADDR */
            if(length < sizeof(capabilities->mac_address)) {
                printk(KERN_ERR "mt7921e: GET_NIC_CAPAB: MAC TLV too short (%u)\n",
                       length);
                return -1;
            }
            memcpy(capabilities->mac_address, value,
                   sizeof(capabilities->mac_address));
            capabilities->has_mac_address = 1;
        } else if(type == 0x20U) { /* MT_NIC_CAP_CHIP_CAP */
            if(length < sizeof(capabilities->chip_cap)) {
                printk(KERN_ERR "mt7921e: GET_NIC_CAPAB: CHIP_CAP TLV too short (%u)\n",
                       length);
                return -1;
            }
            capabilities->chip_cap = load_le32(value) |
                ((uint64_t)load_le32(value + 4U) << 32);
            capabilities->has_chip_cap = 1;
        } else if(type == 8U) { /* MT_NIC_CAP_PHY */
            if(length < 12U) {
                printk(KERN_ERR "mt7921e: GET_NIC_CAPAB: PHY TLV too short (%u)\n",
                       length);
                return -1;
            }
            capabilities->ht = value[0];
            capabilities->vht = value[1];
            capabilities->band_5ghz = value[2];
            capabilities->max_bandwidth = value[3];
            capabilities->spatial_streams = value[4];
            capabilities->dbdc = value[5];
            capabilities->tx_ldpc = value[6];
            capabilities->rx_ldpc = value[7];
            capabilities->tx_stbc = value[8];
            capabilities->rx_stbc = value[9];
            capabilities->hardware_path = value[10];
            capabilities->he = value[11];
            capabilities->has_phy = 1;
        }
        offset += length;
    }

    if(!capabilities->has_mac_address || !capabilities->has_phy) {
        printk(KERN_ERR "mt7921e: GET_NIC_CAPAB: required TLVs missing (mac=%u phy=%u)\n",
               capabilities->has_mac_address, capabilities->has_phy);
        return -1;
    }
    if((capabilities->mac_address[0] & 1U) != 0 ||
       capabilities->spatial_streams == 0 ||
       capabilities->spatial_streams > 4U) {
        printk(KERN_ERR "mt7921e: GET_NIC_CAPAB: invalid values MAC=%02x:%02x:%02x:%02x:%02x:%02x NSS=%u\n",
               capabilities->mac_address[0], capabilities->mac_address[1],
               capabilities->mac_address[2], capabilities->mac_address[3],
               capabilities->mac_address[4], capabilities->mac_address[5],
               capabilities->spatial_streams);
        return -1;
    }
    printk(KERN_INFO "mt7921e: GET_NIC_CAPAB: validated MAC=%02x:%02x:%02x:%02x:%02x:%02x NSS=%u HT=%u VHT=%u HE=%u\n",
           capabilities->mac_address[0], capabilities->mac_address[1],
           capabilities->mac_address[2], capabilities->mac_address[3],
           capabilities->mac_address[4], capabilities->mac_address[5],
           capabilities->spatial_streams, capabilities->ht,
           capabilities->vht, capabilities->he);
    return 0;
}

/*
 * Submit the station-mode BSS context after association parameters are known.
 * The caller must supply indices allocated by the wireless resource manager.
 */
int mt7921e_mcu_configure_bss(const mt7921e_mcu_bss_config_t *config,
                              uint32_t timeout_ms) {
    uint8_t payload[MT7921E_MCU_BSS_BASIC_PAYLOAD_SIZE];
    int length = mt7921e_mcu_build_bss_basic(payload, sizeof(payload), config);
    if(length < 0)
        return -1;
    return mt7921e_mcu_send_uni(MT7921E_MCU_UNI_BSS_INFO_UPDATE,
                                MT7921E_MCU_F_SET, payload,
                                (size_t)length, timeout_ms);
}

/*
 * Keep the controlled port in CONNECT state until the WPA2 key handshake
 * has installed pairwise and group keys. PORT_SECURE is a later transition.
 */
int mt7921e_mcu_update_station(const mt7921e_mcu_station_config_t *config,
                               uint32_t timeout_ms) {
    uint8_t payload[MT7921E_MCU_STA_BASIC_PAYLOAD_SIZE];
    int length = mt7921e_mcu_build_sta_basic(payload, sizeof(payload), config);
    if(length < 0)
        return -1;
    return mt7921e_mcu_send_uni(MT7921E_MCU_UNI_STA_REC_UPDATE,
                                MT7921E_MCU_F_SET, payload,
                                (size_t)length, timeout_ms);
}


/*
 * Transactional setup of one station association's firmware records.
 * The resource owner serializes this operation against release/teardown.
 * If STA creation fails after BSS setup, issue best-effort disconnect/deactivate
 * commands so a partially configured peer is not treated as connected.
 */
int mt7921e_mcu_configure_association(
    const mt7921e_resource_handle_t *resources,
    const mt7921e_mcu_bss_config_t *bss,
    const mt7921e_mcu_station_config_t *station,
    uint32_t timeout_ms) {
    if(mt7921e_mcu_association_validate(resources, bss, station) < 0)
        return -1;

    if(mt7921e_mcu_configure_bss(bss, timeout_ms) < 0)
        return -1;

    if(mt7921e_mcu_update_station(station, timeout_ms) < 0) {
        mt7921e_mcu_station_config_t disconnect = *station;
        disconnect.connection_state = MT7921E_MCU_CONN_STATE_DISCONNECT;
        disconnect.association_id = 0U;
        disconnect.newly_created = 0U;
        (void)mt7921e_mcu_update_station(&disconnect, timeout_ms);

        mt7921e_mcu_bss_config_t disconnect_bss = *bss;
        disconnect_bss.connection_state = MT7921E_MCU_BSS_STATE_DISCONNECTED;
        (void)mt7921e_mcu_configure_bss(&disconnect_bss, timeout_ms);
        return -1;
    }

    return 0;
}
