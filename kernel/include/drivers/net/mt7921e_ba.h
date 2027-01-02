#ifndef DRIVERS_NET_MT7921E_BA_H
#define DRIVERS_NET_MT7921E_BA_H

#include <types.h>
#include <drivers/net/mt7921e_dma.h>

/*
 * Block Ack agreements: with one, a whole A-MPDU is acknowledged at once. Each
 * direction of each TID has its own. This is the protocol (bodies of the action
 * frames) and the order of received frames; what the firmware has to know is in
 * mt7921e_mcu_sta.h, the life of the agreements in mt7921e_sta.c.
 */
#define MT7921E_BA_TIDS        8U
#define MT7921E_BA_WINDOW_HT   64U
#define MT7921E_BA_WINDOW_HE   256U
#define MT7921E_BA_FRAME_MAX   9U

enum { MT7921E_BA_ADD_REQUEST, MT7921E_BA_ADD_RESPONSE, MT7921E_BA_DELETE };

typedef struct {
    uint8_t action;             /* MT7921E_BA_* */
    uint8_t token;
    uint8_t tid;
    uint8_t amsdu, immediate;
    uint8_t originator;         /* DELETE: sent by the side that sends the data */
    uint16_t status;            /* ADD_RESPONSE; DELETE: the reason */
    uint16_t window, start;
} mt7921e_ba_t;

/* The body of an action frame, category 3. Length, or -1 for the parser: bad. */
int mt7921e_ba_build(uint8_t body[MT7921E_BA_FRAME_MAX], const mt7921e_ba_t *ba);
int mt7921e_ba_parse(const uint8_t *body, size_t length, mt7921e_ba_t *ba);

/*
 * Frames of an A-MPDU that were lost come later, out of order. A frame ahead of
 * its turn waits here as a copy, until the gap is filled, the window moves on or
 * the sender gives up. The order is that of the sequence numbers.
 */
typedef struct mt7921e_reorder_slot mt7921e_reorder_slot_t;

typedef struct {
    uint8_t active;
    uint16_t head;              /* the next sequence number to deliver */
    uint16_t window;
    uint16_t stored;
    uint64_t waiting_since;     /* ns; when the gap at head was seen */
    mt7921e_reorder_slot_t *slots[MT7921E_BA_WINDOW_HE];
} mt7921e_reorder_t;

typedef void (*mt7921e_deliver_t)(uint8_t *frame, size_t length,
                                  const mt7921e_dma_rx_security_t *security);

void mt7921e_reorder_start(mt7921e_reorder_t *r, uint16_t start, uint16_t window);
/* Forgets the frames that wait. */
void mt7921e_reorder_stop(mt7921e_reorder_t *r);
void mt7921e_reorder_receive(mt7921e_reorder_t *r, uint16_t sequence, uint8_t *frame, size_t length,
                             const mt7921e_dma_rx_security_t *security, uint64_t now,
                             mt7921e_deliver_t deliver);
/* A Block Ack request: everything before start will not come any more. */
void mt7921e_reorder_advance(mt7921e_reorder_t *r, uint16_t start, uint64_t now,
                             mt7921e_deliver_t deliver);
/* Gives up gaps that are older than timeout. */
void mt7921e_reorder_expire(mt7921e_reorder_t *r, uint64_t now, uint64_t timeout,
                            mt7921e_deliver_t deliver);

#endif
