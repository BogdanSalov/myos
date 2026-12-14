/*
 * MT7921E WFDMA ring memory and register setup.
 *
 * This stage prepares the firmware-download and MCU command queues plus the
 * pre-firmware event RX ring. DMA is deliberately left disabled: the MCU
 * transport must own descriptor submission/reclamation before the engine and
 * PCI bus mastering are enabled.
 */
#include <types.h>
#include <lib/string.h>
#include <drivers/mmio.h>
#include <drivers/dma_mem.h>
#include <drivers/net/mt7921e_dma.h>
#include <kmsg.h>

#define MT7921E_DMA_MASK             0xffffffffULL
#define MT7921E_TX_FWDL_Q            16U
#define MT7921E_TX_MCU_Q             17U
#define MT7921E_TX_FWDL_COUNT        128U
#define MT7921E_TX_MCU_COUNT         256U
#define MT7921E_RX_EVENT_COUNT       8U
#define MT7921E_RX_BUFFER_SIZE       2048U

#define MT7921E_WFDMA0_BASE          0xd4000U
#define MT7921E_TX_RING_BASE         (MT7921E_WFDMA0_BASE + 0x300U)
#define MT7921E_RX_EVENT_RING_BASE   (MT7921E_WFDMA0_BASE + 0x500U)
#define MT7921E_GLO_CFG              (MT7921E_WFDMA0_BASE + 0x208U)
#define MT7921E_TX_DMA_EN            (1U << 0)
#define MT7921E_RX_DMA_EN            (1U << 2)
#define MT7921E_DMA_BUSY_MASK        ((1U << 1) | (1U << 3))
#define MT7921E_RX_LEN_SHIFT         16U

typedef struct __attribute__((packed, aligned(4))) {
    uint32_t buf0;
    uint32_t ctrl;
    uint32_t buf1;
    uint32_t info;
} mt7921e_dma_desc_t;

typedef struct {
    mt7921e_dma_desc_t *desc;
    dma_addr_t desc_dma;
    uint16_t count;
    uint16_t producer;
} mt7921e_tx_ring_t;

typedef struct {
    mt7921e_dma_desc_t *desc;
    dma_addr_t desc_dma;
    uint8_t *buffers[MT7921E_RX_EVENT_COUNT];
    dma_addr_t buffer_dma[MT7921E_RX_EVENT_COUNT];
    uint16_t count;
    uint16_t producer;
} mt7921e_rx_ring_t;

static volatile uint8_t *dma_mmio;
static mt7921e_tx_ring_t fwdl_ring;
static mt7921e_tx_ring_t mcu_ring;
static mt7921e_rx_ring_t event_ring;
static int rings_prepared;

static void ring_write(uint32_t base, uint32_t value) {
    mmio_write32(dma_mmio, base, value);
}

static int tx_ring_alloc(mt7921e_tx_ring_t *ring, uint16_t count) {
    size_t bytes = (size_t) count * sizeof(mt7921e_dma_desc_t);

    memset(ring, 0, sizeof(*ring));
    ring->desc = (mt7921e_dma_desc_t *)
        dma_alloc_coherent(bytes, MT7921E_DMA_MASK, &ring->desc_dma);
    if(ring->desc == NULL)
        return -1;
    if((ring->desc_dma >> 32) != 0) {
        dma_free_coherent(ring->desc, bytes);
        memset(ring, 0, sizeof(*ring));
        return -1;
    }
    ring->count = count;
    return 0;
}

static void tx_ring_free(mt7921e_tx_ring_t *ring) {
    if(ring->desc)
        dma_free_coherent(ring->desc,
                          (size_t) ring->count * sizeof(mt7921e_dma_desc_t));
    memset(ring, 0, sizeof(*ring));
}

static int rx_ring_alloc(mt7921e_rx_ring_t *ring) {
    memset(ring, 0, sizeof(*ring));
    /* Keep one descriptor unused, as required by the WFDMA producer ring. */
    ring->count = MT7921E_RX_EVENT_COUNT;
    ring->desc = (mt7921e_dma_desc_t *)
        dma_alloc_coherent((size_t) ring->count * sizeof(mt7921e_dma_desc_t),
                           MT7921E_DMA_MASK, &ring->desc_dma);
    if(ring->desc == NULL)
        return -1;
    if((ring->desc_dma >> 32) != 0)
        goto fail;

    for(uint16_t i = 0; i < ring->count - 1; i++) {
        ring->buffers[i] = (uint8_t *)
            dma_alloc_coherent(MT7921E_RX_BUFFER_SIZE, MT7921E_DMA_MASK,
                               &ring->buffer_dma[i]);
        if(ring->buffers[i] == NULL || (ring->buffer_dma[i] >> 32) != 0)
            goto fail;

        ring->desc[i].buf0 = (uint32_t) ring->buffer_dma[i];
        /* RX ownership passes to the device when DMA_DONE is clear. */
        ring->desc[i].ctrl =
            (uint32_t) MT7921E_RX_BUFFER_SIZE << MT7921E_RX_LEN_SHIFT;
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

static void tx_ring_program(uint32_t queue, const mt7921e_tx_ring_t *ring) {
    uint32_t reg = MT7921E_TX_RING_BASE + queue * 0x10U;
    ring_write(reg + 0x0, (uint32_t) ring->desc_dma);
    ring_write(reg + 0x4, ring->count);
    ring_write(reg + 0x8, 0);
    ring_write(reg + 0xc, 0);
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

    /* Refuse to reconfigure live DMA queues. */
    if(mmio_read32(dma_mmio, MT7921E_GLO_CFG) & MT7921E_DMA_BUSY_MASK) {
        printk(KERN_ERR "mt7921e: WFDMA is busy; refusing ring setup\n");
        dma_mmio = NULL;
        return -1;
    }

    if(tx_ring_alloc(&fwdl_ring, MT7921E_TX_FWDL_COUNT) < 0)
        goto fail;
    if(tx_ring_alloc(&mcu_ring, MT7921E_TX_MCU_COUNT) < 0)
        goto fail;
    if(rx_ring_alloc(&event_ring) < 0)
        goto fail;

    tx_ring_program(MT7921E_TX_FWDL_Q, &fwdl_ring);
    tx_ring_program(MT7921E_TX_MCU_Q, &mcu_ring);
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

void mt7921e_dma_release(void) {
    if(!rings_prepared)
        return;

    /* Callers must stop the device and clear bus mastering before release. */
    rx_ring_free(&event_ring);
    tx_ring_free(&mcu_ring);
    tx_ring_free(&fwdl_ring);
    rings_prepared = 0;
    dma_mmio = NULL;
}

int mt7921e_dma_is_prepared(void) {
    return rings_prepared;
}
