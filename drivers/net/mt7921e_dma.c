/*
 * MT7921E WFDMA ring memory and descriptor handling.
 *
 * Rings are prepared with the engine disabled. This layer owns coherent
 * descriptor/buffer memory and software producer/consumer bookkeeping. The
 * MCU transport must still construct MT7921 TXWI/TXP headers before sending
 * firmware packets and explicitly enable bus mastering/DMA after reset.
 */
#include <types.h>
#include <lib/string.h>
#include <drivers/mmio.h>
#include <drivers/dma_mem.h>
#include <drivers/net/mt7921e_dma.h>
#include <mm/memory.h>
#include <kmsg.h>

#define MT7921E_DMA_MASK             0xffffffffULL
#define MT7921E_TX_FWDL_Q            16U
#define MT7921E_TX_MCU_Q             17U
#define MT7921E_TX_FWDL_COUNT        128U
#define MT7921E_TX_MCU_COUNT         256U
#define MT7921E_RX_EVENT_COUNT       8U
#define MT7921E_RX_BUFFER_SIZE       2048U
#define MT7921E_TX_BUFFER_SIZE       4096U

#define MT7921E_WFDMA0_BASE          0xd4000U
#define MT7921E_TX_RING_BASE         (MT7921E_WFDMA0_BASE + 0x300U)
#define MT7921E_RX_EVENT_RING_BASE   (MT7921E_WFDMA0_BASE + 0x500U)
#define MT7921E_GLO_CFG              (MT7921E_WFDMA0_BASE + 0x208U)
#define MT7921E_DMA_BUSY_MASK        ((1U << 1) | (1U << 3))

/* mt76 DMA descriptor control word: lengths, last segment, DMA ownership. */
#define MT7921E_DESC_LEN0_SHIFT      16U
#define MT7921E_DESC_LEN0_MASK       (0x3fffU << MT7921E_DESC_LEN0_SHIFT)
#define MT7921E_DESC_LAST_SEC0       (1U << 30)
#define MT7921E_DESC_DMA_DONE        (1U << 31)

typedef struct __attribute__((packed, aligned(4))) {
    uint32_t buf0;
    uint32_t ctrl;
    uint32_t buf1;
    uint32_t info;
} mt7921e_dma_desc_t;

typedef struct {
    uint8_t *buffer;
    dma_addr_t buffer_dma;
    uint8_t busy;
} mt7921e_tx_slot_t;

typedef struct {
    mt7921e_dma_desc_t *desc;
    dma_addr_t desc_dma;
    mt7921e_tx_slot_t *slots;
    uint16_t count;
    uint16_t producer;
    uint32_t reg_base;
} mt7921e_tx_ring_t;

typedef struct {
    mt7921e_dma_desc_t *desc;
    dma_addr_t desc_dma;
    uint8_t *buffers[MT7921E_RX_EVENT_COUNT];
    dma_addr_t buffer_dma[MT7921E_RX_EVENT_COUNT];
    uint16_t count;
    uint16_t consumer;
} mt7921e_rx_ring_t;

static volatile uint8_t *dma_mmio;
static mt7921e_tx_ring_t fwdl_ring;
static mt7921e_tx_ring_t mcu_ring;
static mt7921e_rx_ring_t event_ring;
static int rings_prepared;

static void ring_write(uint32_t offset, uint32_t value) {
    mmio_write32(dma_mmio, offset, value);
}

static int tx_ring_alloc(mt7921e_tx_ring_t *ring, uint16_t count,
                         uint32_t queue) {
    size_t desc_bytes = (size_t) count * sizeof(mt7921e_dma_desc_t);

    memset(ring, 0, sizeof(*ring));
    ring->desc = (mt7921e_dma_desc_t *)
        dma_alloc_coherent(desc_bytes, MT7921E_DMA_MASK, &ring->desc_dma);
    if(ring->desc == NULL)
        return -1;
    if((ring->desc_dma >> 32) != 0)
        goto fail;

    ring->slots = (mt7921e_tx_slot_t *)
        kmalloc((size_t) count * sizeof(*ring->slots));
    if(ring->slots == NULL)
        goto fail;
    memset(ring->slots, 0, (size_t) count * sizeof(*ring->slots));

    for(uint16_t i = 0; i < count; i++) {
        ring->slots[i].buffer = (uint8_t *)
            dma_alloc_coherent(MT7921E_TX_BUFFER_SIZE, MT7921E_DMA_MASK,
                               &ring->slots[i].buffer_dma);
        if(ring->slots[i].buffer == NULL ||
           (ring->slots[i].buffer_dma >> 32) != 0)
            goto fail;
        ring->desc[i].ctrl = MT7921E_DESC_DMA_DONE;
    }

    ring->count = count;
    ring->reg_base = MT7921E_TX_RING_BASE + queue * 0x10U;
    return 0;

fail:
    if(ring->slots) {
        for(uint16_t i = 0; i < count; i++) {
            if(ring->slots[i].buffer)
                dma_free_coherent(ring->slots[i].buffer,
                                  MT7921E_TX_BUFFER_SIZE);
        }
        kfree(ring->slots);
    }
    if(ring->desc)
        dma_free_coherent(ring->desc, desc_bytes);
    memset(ring, 0, sizeof(*ring));
    return -1;
}

static void tx_ring_free(mt7921e_tx_ring_t *ring) {
    if(ring->slots) {
        for(uint16_t i = 0; i < ring->count; i++) {
            if(ring->slots[i].buffer)
                dma_free_coherent(ring->slots[i].buffer,
                                  MT7921E_TX_BUFFER_SIZE);
        }
        kfree(ring->slots);
    }
    if(ring->desc)
        dma_free_coherent(ring->desc,
                          (size_t) ring->count * sizeof(mt7921e_dma_desc_t));
    memset(ring, 0, sizeof(*ring));
}

static int rx_ring_alloc(mt7921e_rx_ring_t *ring) {
    memset(ring, 0, sizeof(*ring));
    ring->count = MT7921E_RX_EVENT_COUNT;
    ring->desc = (mt7921e_dma_desc_t *)
        dma_alloc_coherent((size_t) ring->count * sizeof(mt7921e_dma_desc_t),
                           MT7921E_DMA_MASK, &ring->desc_dma);
    if(ring->desc == NULL)
        goto fail;
    if((ring->desc_dma >> 32) != 0)
        goto fail;

    /* RX queues use every descriptor; DMA_DONE is clear while the device owns
       a descriptor. The CPU index initially gives all slots to the device. */
    for(uint16_t i = 0; i < ring->count; i++) {
        ring->buffers[i] = (uint8_t *)
            dma_alloc_coherent(MT7921E_RX_BUFFER_SIZE, MT7921E_DMA_MASK,
                               &ring->buffer_dma[i]);
        if(ring->buffers[i] == NULL || (ring->buffer_dma[i] >> 32) != 0)
            goto fail;

        ring->desc[i].buf0 = (uint32_t) ring->buffer_dma[i];
        ring->desc[i].ctrl =
            (uint32_t) MT7921E_RX_BUFFER_SIZE << MT7921E_DESC_LEN0_SHIFT;
    }
    dma_wmb();
    return 0;

fail:
    for(uint16_t i = 0; i < ring->count; i++) {
        if(ring->buffers[i])
            dma_free_coherent(ring->buffers[i], MT7921E_RX_BUFFER_SIZE);
    }
    if(ring->desc)
        dma_free_coherent(ring->desc,
                          (size_t) ring->count * sizeof(mt7921e_dma_desc_t));
    memset(ring, 0, sizeof(*ring));
    return -1;
}

static void rx_ring_free(mt7921e_rx_ring_t *ring) {
    for(uint16_t i = 0; i < ring->count; i++) {
        if(ring->buffers[i])
            dma_free_coherent(ring->buffers[i], MT7921E_RX_BUFFER_SIZE);
    }
    if(ring->desc)
        dma_free_coherent(ring->desc,
                          (size_t) ring->count * sizeof(mt7921e_dma_desc_t));
    memset(ring, 0, sizeof(*ring));
}

static void tx_ring_program(const mt7921e_tx_ring_t *ring) {
    ring_write(ring->reg_base + 0x0, (uint32_t) ring->desc_dma);
    ring_write(ring->reg_base + 0x4, ring->count);
    ring_write(ring->reg_base + 0x8, 0);
    ring_write(ring->reg_base + 0xc, 0);
}

static void rx_ring_program(const mt7921e_rx_ring_t *ring) {
    ring_write(MT7921E_RX_EVENT_RING_BASE + 0x0,
               (uint32_t) ring->desc_dma);
    ring_write(MT7921E_RX_EVENT_RING_BASE + 0x4, ring->count);
    ring_write(MT7921E_RX_EVENT_RING_BASE + 0x8, ring->count - 1);
    ring_write(MT7921E_RX_EVENT_RING_BASE + 0xc, 0);
}

int mt7921e_dma_prepare(volatile void *mmio) {
    if(mmio == NULL)
        return -1;
    if(rings_prepared)
        return 0;

    dma_mmio = (volatile uint8_t *) mmio;
    if(mmio_read32(dma_mmio, MT7921E_GLO_CFG) & MT7921E_DMA_BUSY_MASK) {
        printk(KERN_ERR "mt7921e: WFDMA is busy; refusing ring setup\n");
        dma_mmio = NULL;
        return -1;
    }

    if(tx_ring_alloc(&fwdl_ring, MT7921E_TX_FWDL_COUNT,
                     MT7921E_TX_FWDL_Q) < 0)
        goto fail;
    if(tx_ring_alloc(&mcu_ring, MT7921E_TX_MCU_COUNT,
                     MT7921E_TX_MCU_Q) < 0)
        goto fail;
    if(rx_ring_alloc(&event_ring) < 0)
        goto fail;

    tx_ring_program(&fwdl_ring);
    tx_ring_program(&mcu_ring);
    rx_ring_program(&event_ring);
    dma_wmb();

    rings_prepared = 1;
    printk(KERN_INFO "mt7921e: WFDMA rings prepared (FWDL TX %u, MCU TX %u, event RX %u); engine held disabled\n",
           fwdl_ring.count, mcu_ring.count, event_ring.count);
    return 0;

fail:
    rx_ring_free(&event_ring);
    tx_ring_free(&mcu_ring);
    tx_ring_free(&fwdl_ring);
    dma_mmio = NULL;
    printk(KERN_ERR "mt7921e: unable to allocate WFDMA rings below 4 GiB\n");
    return -1;
}

/*
 * Submit one already formatted DMA payload. The caller must prepend the
 * MT7921 TXD/TXP command headers required by the MCU protocol.
 */
static int tx_submit(mt7921e_tx_ring_t *ring, const void *data, size_t length) {
    if(!rings_prepared || data == NULL || length == 0 ||
       length > MT7921E_TX_BUFFER_SIZE ||
       length > (MT7921E_DESC_LEN0_MASK >> MT7921E_DESC_LEN0_SHIFT))
        return -1;

    uint16_t idx = ring->producer;
    mt7921e_tx_slot_t *slot = &ring->slots[idx];
    if(slot->busy || !(ring->desc[idx].ctrl & MT7921E_DESC_DMA_DONE))
        return -1;

    memcpy(slot->buffer, data, length);
    ring->desc[idx].buf0 = (uint32_t) slot->buffer_dma;
    ring->desc[idx].buf1 = 0;
    ring->desc[idx].info = 0;
    ring->desc[idx].ctrl =
        ((uint32_t) length << MT7921E_DESC_LEN0_SHIFT) |
        MT7921E_DESC_LAST_SEC0;

    slot->busy = 1;
    ring->producer = (uint16_t) ((idx + 1) % ring->count);
    dma_wmb();
    ring_write(ring->reg_base + 0x8, ring->producer);
    return 0;
}

int mt7921e_dma_tx_submit(int firmware_download, const void *data,
                          size_t length) {
    if(!rings_prepared)
        return -1;
    return tx_submit(firmware_download ? &fwdl_ring : &mcu_ring,
                     data, length);
}

static unsigned tx_reclaim(mt7921e_tx_ring_t *ring) {
    unsigned reclaimed = 0;
    for(uint16_t i = 0; i < ring->count; i++) {
        mt7921e_tx_slot_t *slot = &ring->slots[i];
        if(!slot->busy)
            continue;
        dma_rmb();
        if(ring->desc[i].ctrl & MT7921E_DESC_DMA_DONE) {
            slot->busy = 0;
            reclaimed++;
        }
    }
    return reclaimed;
}

unsigned mt7921e_dma_tx_reclaim(int firmware_download) {
    if(!rings_prepared)
        return 0;
    return tx_reclaim(firmware_download ? &fwdl_ring : &mcu_ring);
}

/* 1 = event copied, 0 = no event ready, -1 = invalid arguments. */
int mt7921e_dma_rx_poll(void *buffer, size_t capacity, size_t *length) {
    if(!rings_prepared || buffer == NULL || capacity == 0 || length == NULL)
        return -1;
    *length = 0;

    uint16_t idx = event_ring.consumer;
    mt7921e_dma_desc_t *desc = &event_ring.desc[idx];
    dma_rmb();
    uint32_t ctrl = desc->ctrl;
    if(!(ctrl & MT7921E_DESC_DMA_DONE))
        return 0;

    size_t received =
        (ctrl & MT7921E_DESC_LEN0_MASK) >> MT7921E_DESC_LEN0_SHIFT;
    if(received > MT7921E_RX_BUFFER_SIZE)
        received = MT7921E_RX_BUFFER_SIZE;
    if(received > capacity)
        received = 0;
    if(received)
        memcpy(buffer, event_ring.buffers[idx], received);
    *length = received;

    desc->ctrl = (uint32_t) MT7921E_RX_BUFFER_SIZE <<
                 MT7921E_DESC_LEN0_SHIFT;
    dma_wmb();
    event_ring.consumer = (uint16_t) ((idx + 1) % event_ring.count);
    ring_write(MT7921E_RX_EVENT_RING_BASE + 0x8, idx);
    return 1;
}

void mt7921e_dma_release(void) {
    if(!rings_prepared)
        return;

    /* Caller must stop DMA and clear PCI bus mastering before freeing memory. */
    rx_ring_free(&event_ring);
    tx_ring_free(&mcu_ring);
    tx_ring_free(&fwdl_ring);
    rings_prepared = 0;
    dma_mmio = NULL;
}

int mt7921e_dma_is_prepared(void) {
    return rings_prepared;
}
