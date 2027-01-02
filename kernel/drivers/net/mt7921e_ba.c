/*
 * Block Ack: the action frames and the reordering of received A-MPDUs
 * (mt7921e_ba.h).
 */
#include <types.h>
#include <shared/string.h>
#include <mm/kheap.h>
#include <drivers/net/mt7921e_ba.h>

#define CATEGORY_BLOCK_ACK 3U
#define SEQUENCE_MASK 0x0fffU

struct mt7921e_reorder_slot {
    size_t length;
    mt7921e_dma_rx_security_t security;
    uint8_t frame[];
};

static uint16_t ba_le16(const uint8_t *p) {
    return (uint16_t) (p[0] | (uint16_t) p[1] << 8);
}

static void ba_put16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t) value;
    p[1] = (uint8_t) (value >> 8);
}

int mt7921e_ba_build(uint8_t body[MT7921E_BA_FRAME_MAX], const mt7921e_ba_t *ba) {
    uint16_t parameters = (uint16_t) ((ba->amsdu ? 1U : 0U) | (ba->immediate ? 2U : 0U) |
                                      (ba->tid & 15U) << 2 | (ba->window & 0x3ffU) << 6);
    memset(body, 0, MT7921E_BA_FRAME_MAX);
    body[0] = CATEGORY_BLOCK_ACK;
    body[1] = ba->action;
    switch(ba->action) {
    case MT7921E_BA_ADD_REQUEST:            /* no timeout of the agreement */
        body[2] = ba->token;
        ba_put16(body + 3, parameters);
        ba_put16(body + 7, (uint16_t) ((ba->start & SEQUENCE_MASK) << 4));
        return 9;
    case MT7921E_BA_ADD_RESPONSE:
        body[2] = ba->token;
        ba_put16(body + 3, ba->status);
        ba_put16(body + 5, parameters);
        return 9;
    default:
        ba_put16(body + 2, (uint16_t) ((ba->originator ? 0x0800U : 0U) | (ba->tid & 15U) << 12));
        ba_put16(body + 4, ba->status);
        return 6;
    }
}

int mt7921e_ba_parse(const uint8_t *body, size_t length, mt7921e_ba_t *ba) {
    memset(ba, 0, sizeof(*ba));
    if(length < 6U || body[0] != CATEGORY_BLOCK_ACK || body[1] > MT7921E_BA_DELETE)
        return -1;
    ba->action = body[1];
    if(ba->action == MT7921E_BA_DELETE) {
        uint16_t parameters = ba_le16(body + 2);
        ba->originator = (parameters & 0x0800U) != 0U;
        ba->tid = (uint8_t) (parameters >> 12);
        ba->status = ba_le16(body + 4);
    } else {
        if(length < 9U)
            return -1;
        int request = ba->action == MT7921E_BA_ADD_REQUEST;
        uint16_t parameters = ba_le16(body + (request ? 3 : 5));
        ba->token = body[2];
        ba->amsdu = parameters & 1U;
        ba->immediate = (parameters >> 1) & 1U;
        ba->tid = (parameters >> 2) & 15U;
        ba->window = parameters >> 6;
        if(request)
            ba->start = ba_le16(body + 7) >> 4;
        else
            ba->status = ba_le16(body + 3);
    }
    return ba->tid < MT7921E_BA_TIDS ? 0 : -1;
}

/* ------------------------------------------------------------------------- */
/* Reordering                                                                */
/* ------------------------------------------------------------------------- */

/* How far a is after b; from half of the numbers on it is before b. */
static uint16_t sequence_after(uint16_t a, uint16_t b) {
    return (uint16_t) (a - b) & SEQUENCE_MASK;
}

void mt7921e_reorder_start(mt7921e_reorder_t *r, uint16_t start, uint16_t window) {
    mt7921e_reorder_stop(r);
    r->head = start & SEQUENCE_MASK;
    r->window = window && window <= MT7921E_BA_WINDOW_HE ? window : MT7921E_BA_WINDOW_HE;
    r->active = 1;
}

void mt7921e_reorder_stop(mt7921e_reorder_t *r) {
    for(unsigned i = 0; i < MT7921E_BA_WINDOW_HE; i++)
        kfree(r->slots[i]);
    memset(r, 0, sizeof(*r));
}

/* Delivers the frame at head, if it is there, and goes on to the next. */
static void release_head(mt7921e_reorder_t *r, mt7921e_deliver_t deliver) {
    mt7921e_reorder_slot_t **place = &r->slots[r->head % MT7921E_BA_WINDOW_HE], *slot = *place;
    r->head = (r->head + 1U) & SEQUENCE_MASK;
    if(!slot)
        return;
    *place = NULL;
    r->stored--;
    deliver(slot->frame, slot->length, &slot->security);
    kfree(slot);
}

static void release_ready(mt7921e_reorder_t *r, uint64_t now, mt7921e_deliver_t deliver) {
    while(r->stored && r->slots[r->head % MT7921E_BA_WINDOW_HE])
        release_head(r, deliver);
    r->waiting_since = now;
}

void mt7921e_reorder_advance(mt7921e_reorder_t *r, uint16_t start, uint64_t now,
                             mt7921e_deliver_t deliver) {
    if(!r->active || sequence_after(start, r->head) >= 2048U)
        return;
    while(r->head != (start & SEQUENCE_MASK) && r->stored)
        release_head(r, deliver);
    r->head = start & SEQUENCE_MASK;
    release_ready(r, now, deliver);
}

void mt7921e_reorder_receive(mt7921e_reorder_t *r, uint16_t sequence, uint8_t *frame, size_t length,
                             const mt7921e_dma_rx_security_t *security, uint64_t now,
                             mt7921e_deliver_t deliver) {
    uint16_t ahead = sequence_after(sequence, r->head);
    if(ahead >= 2048U)
        return;                             /* delivered or given up before */
    if(ahead >= r->window) {
        mt7921e_reorder_advance(r, (uint16_t) (sequence - r->window + 1U) & SEQUENCE_MASK, now, deliver);
        ahead = sequence_after(sequence, r->head);
    }
    if(ahead == 0U) {
        r->head = (r->head + 1U) & SEQUENCE_MASK;
        deliver(frame, length, security);
        release_ready(r, now, deliver);
        return;
    }
    mt7921e_reorder_slot_t **place = &r->slots[sequence % MT7921E_BA_WINDOW_HE];
    if(*place)
        return;                             /* a repetition */
    mt7921e_reorder_slot_t *slot = kmalloc(sizeof(*slot) + length);
    if(!slot)
        return;
    slot->length = length;
    slot->security = *security;
    memcpy(slot->frame, frame, length);
    *place = slot;
    if(r->stored++ == 0U)
        r->waiting_since = now;
}

void mt7921e_reorder_expire(mt7921e_reorder_t *r, uint64_t now, uint64_t timeout,
                            mt7921e_deliver_t deliver) {
    if(!r->active || !r->stored || now - r->waiting_since < timeout)
        return;
    while(!r->slots[r->head % MT7921E_BA_WINDOW_HE])
        r->head = (r->head + 1U) & SEQUENCE_MASK;
    release_ready(r, now, deliver);
}
