/*
 * MT7921E WFDMA ring memory and descriptor handling.
 *
 * This is a MyOS-owned queue implementation. Register locations and descriptor
 * ownership bits are hardware properties; queue bookkeeping and memory lifetime
 * are implemented independently of any external driver framework.
 *
 * This stage prepares rings and resets WFDMA/DMASHDL while PCI bus mastering
 * and the DMA engines remain disabled.
 */
#include <types.h>
#include <shared/string.h>
#include <drivers/mmio.h>
#include <drivers/dma_mem.h>
#include <drivers/pci.h>
#include <drivers/iommu.h>
#include <drivers/net/mt7921e_dma.h>
#include <drivers/net/mt7921e_tx.h>
#include <drivers/net/mt7921e_mcu.h>
#include <mm/memory.h>
#include <proc/spinlock.h>
#include <arch/x86_64/clock.h>
#include <kmsg.h>

#define MT7921E_DMA_MASK             0xffffffffULL
#define MT7921E_TX_FWDL_Q            16U
#define MT7921E_TX_MCU_Q             17U
#define MT7921E_TX_DATA_Q            0U
#define MT7921E_TX_DATA_COUNT        128U
#define MT7921E_TX_FWDL_COUNT        128U
#define MT7921E_TX_MCU_COUNT         256U
#define MT7921E_RX_EVENT_COUNT       8U
#define MT7921E_RX_WA_COUNT          512U
#define MT7921E_RX_DATA_COUNT        1536U
#define MT7921E_RX_EVENT_BUFFER_SIZE 2048U
#define MT7921E_RX_DATA_BUFFER_SIZE  MT7921E_DMA_RX_DATA_BUFFER_SIZE
#define MT7921E_RX_MAX_COUNT         MT7921E_RX_DATA_COUNT
#define MT7921E_TX_BUFFER_SIZE       4096U

#define MT7921E_WFDMA0_BASE          0xd4000U
#define MT7921E_TX_RING_BASE         (MT7921E_WFDMA0_BASE + 0x300U)
#define MT7921E_RX_EVENT_RING_BASE   (MT7921E_WFDMA0_BASE + 0x500U)
#define MT7921E_RX_DATA_RING_BASE    (MT7921E_WFDMA0_BASE + 0x520U)
#define MT7921E_GLO_CFG              (MT7921E_WFDMA0_BASE + 0x208U)
#define MT7921E_GLO_CFG_EXT0         (MT7921E_WFDMA0_BASE + 0x2b0U)
#define MT7921E_WFDMA0_RESET         (MT7921E_WFDMA0_BASE + 0x100U)
#define MT7921E_WFDMA0_RST_DTX_PTR   (MT7921E_WFDMA0_BASE + 0x20cU)
#define MT7921E_WFDMA0_PRI_DLY_INT_CFG0 (MT7921E_WFDMA0_BASE + 0x2f0U)
#define MT7921E_WFDMA_DUMMY_CR       0x54000120U
#define MT7921E_WFDMA_NEED_REINIT    (1U << 1)
#define MT7921E_RESET_LOGIC          (1U << 4)
#define MT7921E_RESET_DMASHDL        (1U << 5)
#define MT7921E_EXT0_DMASHDL_ENABLE  (1U << 6)
#define MT7921E_DMASHDL_SW_CONTROL   0x7c026004U
#define MT7921E_DMASHDL_BYPASS       (1U << 28)
#define MT7921E_REMAP_REGISTER       0x000fe24cU
#define MT7921E_REMAP_WINDOW         0x00040000U

/* Cold-boot PCIe ownership and Wi-Fi subsystem reset registers. */
#define MT7921E_CONN_ON_LPCTL          0x7c060010U
#define MT7921E_PCIE_LPCR_HOST_SET_OWN (1U << 0)
#define MT7921E_PCIE_LPCR_HOST_CLR_OWN (1U << 1)
#define MT7921E_PCIE_LPCR_HOST_OWN_SYNC (1U << 2)
#define MT7921E_TOP_LPCR_HOST_BAND0   0x18060010U
#define MT7921E_TOP_LPCR_HOST_FW_OWN  (1U << 0)
#define MT7921E_TOP_LPCR_HOST_DRV_OWN (1U << 1)
#define MT7921E_WFSYS_SW_RST_B        0x18000140U
#define MT7921E_WFSYS_RESET_B         (1U << 0)
#define MT7921E_WFSYS_INIT_DONE       (1U << 4)
#define MT7921E_PCIE_MAC_PM            0x00010194U
#define MT7921E_PCIE_MAC_PM_L0S_DIS    (1U << 8)
#define MT7921E_DRIVER_OWN_TIMEOUT_MS 500U
#define MT7921E_WFSYS_READY_TIMEOUT_MS 500U
#define MT7921E_TX_RING16_EXT_CTRL   (MT7921E_WFDMA0_BASE + 0x640U)
#define MT7921E_TX_RING0_EXT_CTRL    (MT7921E_WFDMA0_BASE + 0x600U)
#define MT7921E_TX_RING17_EXT_CTRL   (MT7921E_WFDMA0_BASE + 0x644U)
#define MT7921E_RX_RING0_EXT_CTRL    (MT7921E_WFDMA0_BASE + 0x680U)
#define MT7921E_RX_RING2_EXT_CTRL    (MT7921E_WFDMA0_BASE + 0x688U)
#define MT7921E_RX_RING3_EXT_CTRL    (MT7921E_WFDMA0_BASE + 0x68cU)
#define MT7921E_RX_RING4_EXT_CTRL    (MT7921E_WFDMA0_BASE + 0x690U)
#define MT7921E_RX_RING5_EXT_CTRL    (MT7921E_WFDMA0_BASE + 0x694U)

/* MAC: receive path (MDP, DMA) and transmit timing (TMAC) of band 0. */
#define MT7921E_MDP_DCR0             0x820cd000U
#define MT7921E_MDP_DEAGGREGATE      (1U << 15)
#define MT7921E_MDP_TRANSLATE_HEADER (1U << 19)
#define MT7921E_MDP_DCR1             0x820cd004U
#define MT7921E_WF_DMA_DCR0          0x820e7000U
#define MT7921E_RXD_GROUP5_EN        (1U << 23)
#define MT7921E_RX_LENGTH_MASK       0xfff8U
#define MT7921E_RX_LENGTH_MAX        (1536U << 3)
#define MT7921E_TMAC_CTCR0           0x820e40f4U
#define MT7921E_TMAC_DELIMITER_TIME  0x3fU
#define MT7921E_TMAC_DELIMITER_EN    (1U << 17)
#define MT7921E_TMAC_DELIMITER_VHT_EN (1U << 18)

/* GLO_CFG: enable bits and their corresponding engine-busy status bits. */
#define MT7921E_GLO_TX_DMA_EN        (1U << 0)
#define MT7921E_GLO_TX_DMA_BUSY      (1U << 1)
#define MT7921E_GLO_RX_DMA_EN        (1U << 2)
#define MT7921E_GLO_RX_DMA_BUSY      (1U << 3)
/* WFDMA global configuration bits used by the Linux MT7921 PCI driver. */
#define MT7921E_GLO_TX_WB_DDONE       (1U << 6)
#define MT7921E_GLO_FIFO_DIS_CHECK     (1U << 11)
#define MT7921E_GLO_RX_WB_DDONE        (1U << 13)
#define MT7921E_GLO_DMA_SIZE_MASK      (3U << 4)
#define MT7921E_GLO_DMA_SIZE_3       (3U << 4)
#define MT7921E_GLO_FIFO_LITTLE_ENDIAN (1U << 12)
#define MT7921E_GLO_CSR_DISP_BASE_PTR_CHAIN_EN (1U << 15)
#define MT7921E_GLO_OMIT_RX_INFO_PFET2 (1U << 21)
#define MT7921E_GLO_OMIT_RX_INFO      (1U << 27)
#define MT7921E_GLO_OMIT_TX_INFO      (1U << 28)
#define MT7921E_GLO_CLK_GAT_DIS       (1U << 30)
#define MT7921E_GLO_ACTIVE_MASK      (MT7921E_GLO_TX_DMA_EN | \
                                      MT7921E_GLO_TX_DMA_BUSY | \
                                      MT7921E_GLO_RX_DMA_EN | \
                                      MT7921E_GLO_RX_DMA_BUSY)

/* Descriptor control word: segment length, final segment, and ownership. */
#define MT7921E_DESC_LEN0_SHIFT      16U
#define MT7921E_DESC_LEN0_MASK       (0x3fffU << MT7921E_DESC_LEN0_SHIFT)
#define MT7921E_DESC_LAST_SEC0       (1U << 30)
#define MT7921E_DESC_DMA_DONE        (1U << 31)

/* Prefetch SRAM allocation: base is in 16-byte units, depth in descriptors. */
#define MT7921E_PREFETCH(base, depth) (((uint32_t) (base) << 16) | (depth))
#define MT7921E_TX0_PREFETCH         0x00000004U

#define MT7921E_REG_RING_BASE        0x0U
#define MT7921E_REG_RING_COUNT       0x4U
#define MT7921E_REG_CPU_INDEX        0x8U
#define MT7921E_REG_DMA_INDEX        0xcU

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
    uint8_t awaiting_tx_free;
} mt7921e_tx_slot_t;

typedef struct {
    volatile mt7921e_dma_desc_t *desc;   // the device reads and writes it too
    dma_addr_t desc_dma;
    mt7921e_tx_slot_t *slots;
    uint16_t count;
    uint16_t producer;
    uint32_t reg_base;
} mt7921e_tx_ring_t;

typedef struct {
    volatile mt7921e_dma_desc_t *desc;   // the device reads and writes it too
    dma_addr_t desc_dma;
    uint8_t *buffers[MT7921E_RX_MAX_COUNT];
    dma_addr_t buffer_dma[MT7921E_RX_MAX_COUNT];
    uint16_t count;
    uint16_t consumer;
    uint16_t pending_recycle;
    uint32_t buffer_size;
    uint32_t reg_base;
} mt7921e_rx_ring_t;

static volatile uint8_t *dma_mmio;
static mt7921e_tx_ring_t data_tx_ring;
static mt7921e_tx_ring_t fwdl_ring;
static mt7921e_tx_ring_t mcu_ring;
static mt7921e_rx_ring_t event_ring;
static mt7921e_rx_ring_t event_wa_ring;
static mt7921e_rx_ring_t data_ring;
static int rings_prepared;
static int dma_running;
static pci_dev_t *dma_device;
static int dma_pinned;
static int dma_healthy(void){return !dma_pinned && dma_device && dma_device->dma_prepared &&
    (dma_device->dma_domain ? iommu_domain_healthy(dma_device->dma_domain) : !iommu_dma_strict());}
static spinlock_t remap_lock = SPINLOCK_INIT("mt7921e remap");
static spinlock_t data_tx_lock = SPINLOCK_INIT("mt7921e data tx");

static void ring_write(uint32_t offset, uint32_t value) {
    mmio_write32(dma_mmio, offset, value);
}

/*
 * MT7921 internal L1 register aperture. The remap selector is in BAR0;
 * the selected 64 KiB page is exposed at 0x40000..0x4ffff.
 * Serialize selector + aperture access: another CPU must not change the
 * selector between the two MMIO operations.
 */
static void l1_select_locked(uint32_t address) {
    mmio_write32(dma_mmio, MT7921E_REMAP_REGISTER, address >> 16);
    (void) mmio_read32(dma_mmio, MT7921E_REMAP_REGISTER);
}

/*
 * The MT7921 PCIe BAR exposes these L1 blocks through fixed aliases:
 * WFDMA/DMASHDL at BAR0 0xd0000 and conn_host_csr_top at BAR0 0xe0000.
 * Other L1 addresses continue to use the selector + 64 KiB remap window.
 */
static int l1_fixed_bar_offset(uint32_t address, uint32_t *offset) {
    if(address >= 0x54000000U && address < 0x54001000U) {
        *offset = 0x00002000U + (address - 0x54000000U);
        return 1;
    }
    if(address >= 0x7c020000U && address < 0x7c030000U) {
        *offset = 0x000d0000U + (address - 0x7c020000U);
        return 1;
    }
    if(address >= 0x7c060000U && address < 0x7c070000U) {
        *offset = 0x000e0000U + (address - 0x7c060000U);
        return 1;
    }
    /* Blocks of the MAC: MDP, and TMAC and DMA of band 0. */
    if(address >= 0x820cd000U && address < 0x820ce000U) {
        *offset = 0x0000f000U + (address - 0x820cd000U);
        return 1;
    }
    if(address >= 0x820e4000U && address < 0x820e4400U) {
        *offset = 0x00021000U + (address - 0x820e4000U);
        return 1;
    }
    if(address >= 0x820e7000U && address < 0x820e7200U) {
        *offset = 0x00021e00U + (address - 0x820e7000U);
        return 1;
    }
    return 0;
}

static uint32_t l1_access_offset_locked(uint32_t address) {
    uint32_t offset;
    if(l1_fixed_bar_offset(address, &offset))
        return offset;
    l1_select_locked(address);
    return MT7921E_REMAP_WINDOW + (address & 0xffffU);
}

static int l1_read(uint32_t address, uint32_t *value) {
    if(dma_mmio == NULL || value == NULL)
        return -1;
    uint64_t flags = spin_lock_irqsave(&remap_lock);
    uint32_t offset = l1_access_offset_locked(address);
    *value = mmio_read32(dma_mmio, offset);
    spin_unlock_irqrestore(&remap_lock, flags);
    return 0;
}

static int l1_write(uint32_t address, uint32_t value) {
    if(dma_mmio == NULL)
        return -1;
    uint64_t flags = spin_lock_irqsave(&remap_lock);
    uint32_t offset = l1_access_offset_locked(address);
    mmio_write32(dma_mmio, offset, value);
    /* LPCTL command bits are write-one requests, not stored state. */
    (void) mmio_read32(dma_mmio, offset);
    spin_unlock_irqrestore(&remap_lock, flags);
    return 0;
}

static int l1_update(uint32_t address, uint32_t clear, uint32_t set) {
    if(dma_mmio == NULL)
        return -1;
    uint64_t flags = spin_lock_irqsave(&remap_lock);
    uint32_t offset = l1_access_offset_locked(address);
    uint32_t value = mmio_read32(dma_mmio, offset);
    value = (value & ~clear) | set;
    mmio_write32(dma_mmio, offset, value);
    uint32_t verify = mmio_read32(dma_mmio, offset);
    spin_unlock_irqrestore(&remap_lock, flags);
    return (verify & clear) == 0 && (verify & set) == set ? 0 : -1;
}

/*
 * MCU-stage ownership handoff from Linux mt7921e_driver_own(), performed
 * after WFDMA initialization. PCIe probe ownership is handled separately
 * through CONN_ON_LPCTL before WFSYS reset.
 */
static int firmware_own(void) {
    return l1_write(MT7921E_TOP_LPCR_HOST_BAND0,
                    MT7921E_TOP_LPCR_HOST_FW_OWN);
}

static int driver_own(void) {
    if(l1_write(MT7921E_TOP_LPCR_HOST_BAND0,
                MT7921E_TOP_LPCR_HOST_DRV_OWN) < 0)
        return -1;

    for(uint32_t elapsed = 0;
        elapsed < MT7921E_DRIVER_OWN_TIMEOUT_MS; elapsed++) {
        uint32_t value;
        if(l1_read(MT7921E_TOP_LPCR_HOST_BAND0, &value) < 0)
            return -1;
        if((value & MT7921E_TOP_LPCR_HOST_FW_OWN) == 0)
            return 0;
        mdelay(1);
    }

    printk(KERN_ERR "mt7921e: driver ownership handshake timed out\n");
    return -1;
}

/*
 * PCIe probe ownership order from Linux mt7921_pci_probe():
 * firmware-own via CONN_ON_LPCTL, driver-own via CONN_ON_LPCTL,
 * then reset WFSYS and wait for INIT_DONE.
 */
static int pcie_firmware_own(void) {
    for(unsigned attempt = 0; attempt < 10U; attempt++) {
        if(l1_write(MT7921E_CONN_ON_LPCTL,
                    MT7921E_PCIE_LPCR_HOST_SET_OWN) < 0)
            return -1;
        for(uint32_t elapsed = 0; elapsed < 50U; elapsed++) {
            uint32_t value;
            if(l1_read(MT7921E_CONN_ON_LPCTL, &value) < 0)
                return -1;
            if(value & MT7921E_PCIE_LPCR_HOST_OWN_SYNC)
                return 0;
            mdelay(1);
        }
    }
    printk(KERN_ERR "mt7921e: PCIe firmware-own handshake timed out\n");
    return -1;
}

static int pcie_driver_own(void) {
    for(unsigned attempt = 0; attempt < 10U; attempt++) {
        if(l1_write(MT7921E_CONN_ON_LPCTL,
                    MT7921E_PCIE_LPCR_HOST_CLR_OWN) < 0)
            return -1;
        for(uint32_t elapsed = 0; elapsed < 50U; elapsed++) {
            uint32_t value;
            if(l1_read(MT7921E_CONN_ON_LPCTL, &value) < 0)
                return -1;
            if((value & MT7921E_PCIE_LPCR_HOST_OWN_SYNC) == 0)
                return 0;
            mdelay(1);
        }
    }
    printk(KERN_ERR "mt7921e: PCIe driver-own handshake timed out\n");
    return -1;
}

int mt7921e_mcu_driver_own(void) {
    if(dma_mmio == NULL || !rings_prepared || !dma_running || !dma_healthy())
        return -1;
    /* Linux mt7921e_mcu_init() performs TOP_LPCR ownership after DMA init. */
    if(driver_own() < 0)
        return -1;

    uint32_t pcie_pm = mmio_read32(dma_mmio, MT7921E_PCIE_MAC_PM);
    mmio_write32(dma_mmio, MT7921E_PCIE_MAC_PM,
                 pcie_pm | MT7921E_PCIE_MAC_PM_L0S_DIS);
    pcie_pm = mmio_read32(dma_mmio, MT7921E_PCIE_MAC_PM);
    if(!(pcie_pm & MT7921E_PCIE_MAC_PM_L0S_DIS)) {
        printk(KERN_ERR "mt7921e: unable to disable PCIe L0s\n");
        return -1;
    }
    return 0;
}

int mt7921e_power_init(volatile void *mmio, size_t mmio_size) {
    if(mmio == NULL || mmio_size < MT7921E_DMA_REQUIRED_MMIO_SIZE)
        return -1;
    if(dma_mmio != NULL || rings_prepared)
        return -1;
    dma_mmio = (volatile uint8_t *) mmio;

    if(pcie_firmware_own() < 0)
        goto fail;
    if(pcie_driver_own() < 0)
        goto fail;

    /* Match mt792x_wfsys_reset(): assert reset for 50 ms, then poll INIT_DONE. */
    if(l1_update(MT7921E_WFSYS_SW_RST_B, MT7921E_WFSYS_RESET_B, 0U) < 0)
        goto fail;
    mdelay(50U);
    if(l1_update(MT7921E_WFSYS_SW_RST_B, 0U,
                 MT7921E_WFSYS_RESET_B) < 0)
        goto fail;

    for(uint32_t elapsed = 0; elapsed < MT7921E_WFSYS_READY_TIMEOUT_MS;
        elapsed++) {
        uint32_t value;
        if(l1_read(MT7921E_WFSYS_SW_RST_B, &value) < 0)
            goto fail;
        if(value & MT7921E_WFSYS_INIT_DONE)
            return 0;
        mdelay(1);
    }

    printk(KERN_ERR "mt7921e: WFSYS INIT_DONE timed out after reset\n");
fail:
    if(pcie_firmware_own() < 0)
        printk(KERN_WARNING "mt7921e: unable to return PCIe ownership to firmware\n");
    dma_mmio = NULL;
    return -1;
}

/* On failed unmap retain the remaining allocation records and device. */
static int dma_release_buffer(void *cpu,size_t size,dma_addr_t bus) {
    if(dma_pinned || pci_dma_free(dma_device,cpu,size,bus)){
        dma_pinned=1;
        if(dma_device && dma_device->dma_domain)
            iommu_domain_quarantine(dma_device->dma_domain);
        printk(KERN_ERR "mt7921e: DMA unmap failed; retaining rings\n");
        return -1;
    }
    return 0;
}
static int tx_ring_free(mt7921e_tx_ring_t *ring);
static int rx_ring_free(mt7921e_rx_ring_t *ring);
static int tx_ring_alloc(mt7921e_tx_ring_t *ring, uint16_t count,
                         uint32_t queue) {
    size_t desc_bytes = (size_t) count * sizeof(mt7921e_dma_desc_t);

    memset(ring, 0, sizeof(*ring));
    ring->count=count;
    ring->desc = (mt7921e_dma_desc_t *)
        pci_dma_alloc(dma_device,desc_bytes, MT7921E_DMA_MASK, &ring->desc_dma);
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
            pci_dma_alloc(dma_device,MT7921E_TX_BUFFER_SIZE, MT7921E_DMA_MASK,
                               &ring->slots[i].buffer_dma);
        if(ring->slots[i].buffer == NULL ||
           (ring->slots[i].buffer_dma >> 32) != 0)
            goto fail;
        /* DMA_DONE=1 returns this descriptor to the CPU. */
        ring->desc[i].ctrl = MT7921E_DESC_DMA_DONE;
    }

    ring->count = count;
    ring->reg_base = MT7921E_TX_RING_BASE + queue * 0x10U;
    return 0;

fail:
    (void)tx_ring_free(ring);
    return -1;
}

static int tx_ring_free(mt7921e_tx_ring_t *ring) {
    if(ring->slots) {
        for(uint16_t i=0;i<ring->count;i++) {
            if(ring->slots[i].buffer) {
                if(dma_release_buffer(ring->slots[i].buffer,MT7921E_TX_BUFFER_SIZE,
                                      ring->slots[i].buffer_dma)<0)return -1;
                ring->slots[i].buffer=NULL;
            }
        }
        kfree(ring->slots);
        ring->slots=NULL;
    }
    if(ring->desc && dma_release_buffer((void*)ring->desc,
        (size_t)ring->count*sizeof(mt7921e_dma_desc_t),ring->desc_dma)<0)return -1;
    memset(ring,0,sizeof(*ring));
    return 0;
}

static int rx_ring_alloc(mt7921e_rx_ring_t *ring, uint16_t count,
                         uint32_t buffer_size, uint32_t reg_base) {
    if(count == 0 || count > MT7921E_RX_MAX_COUNT ||
       buffer_size == 0 ||
       buffer_size > (MT7921E_DESC_LEN0_MASK >> MT7921E_DESC_LEN0_SHIFT))
        return -1;

    memset(ring, 0, sizeof(*ring));
    ring->count = count;
    ring->buffer_size = buffer_size;
    ring->reg_base = reg_base;
    ring->desc = (mt7921e_dma_desc_t *)
        pci_dma_alloc(dma_device,(size_t) ring->count * sizeof(mt7921e_dma_desc_t),
                           MT7921E_DMA_MASK, &ring->desc_dma);
    if(ring->desc == NULL)
        goto fail;
    if((ring->desc_dma >> 32) != 0)
        goto fail;

    /* RX descriptors start with DMA ownership (DMA_DONE=0). */
    for(uint16_t i = 0; i < ring->count; i++) {
        ring->buffers[i] = (uint8_t *)
            pci_dma_alloc(dma_device,ring->buffer_size, MT7921E_DMA_MASK,
                               &ring->buffer_dma[i]);
        if(ring->buffers[i] == NULL || (ring->buffer_dma[i] >> 32) != 0)
            goto fail;

        ring->desc[i].buf0 = (uint32_t) ring->buffer_dma[i];
        ring->desc[i].buf1 = 0;
        ring->desc[i].info = 0;
        ring->desc[i].ctrl =
            ring->buffer_size << MT7921E_DESC_LEN0_SHIFT;
    }
    dma_wmb();
    return 0;

fail:
    (void)rx_ring_free(ring);
    return -1;
}

static int rx_ring_free(mt7921e_rx_ring_t *ring) {
    for(uint16_t i=0;i<ring->count;i++) {
        if(ring->buffers[i]){
            if(dma_release_buffer(ring->buffers[i],ring->buffer_size,
                                  ring->buffer_dma[i])<0)return -1;
            ring->buffers[i]=NULL;
        }
    }
    if(ring->desc && dma_release_buffer((void*)ring->desc,
        (size_t)ring->count*sizeof(mt7921e_dma_desc_t),ring->desc_dma)<0)return -1;
    memset(ring,0,sizeof(*ring));
    return 0;
}

static int free_rings(void) {
    if(dma_pinned || rx_ring_free(&data_ring)<0 || rx_ring_free(&event_wa_ring)<0 ||
       rx_ring_free(&event_ring)<0 || tx_ring_free(&data_tx_ring)<0 ||
       tx_ring_free(&mcu_ring)<0 || tx_ring_free(&fwdl_ring)<0)return -1;
    return 0;
}

static void tx_ring_program(const mt7921e_tx_ring_t *ring) {
    ring_write(ring->reg_base + MT7921E_REG_RING_BASE,
               (uint32_t) ring->desc_dma);
    ring_write(ring->reg_base + MT7921E_REG_RING_COUNT, ring->count);
    ring_write(ring->reg_base + MT7921E_REG_CPU_INDEX, 0);
    ring_write(ring->reg_base + MT7921E_REG_DMA_INDEX, 0);
}

static void rx_ring_program(const mt7921e_rx_ring_t *ring) {
    ring_write(ring->reg_base + MT7921E_REG_RING_BASE,
               (uint32_t) ring->desc_dma);
    ring_write(ring->reg_base + MT7921E_REG_RING_COUNT, ring->count);
    ring_write(ring->reg_base + MT7921E_REG_CPU_INDEX, ring->count - 1);
    ring_write(ring->reg_base + MT7921E_REG_DMA_INDEX, 0);
}

static void prefetch_program(void) {
    /*
     * Match mt7921_dma_prefetch() in Linux. MT7921 allocates prefetch SRAM
     * for all active RX rings and TX queues, including the MCU-WM (17) and
     * firmware-download (16) queues. Without these entries WFDMA can leave
     * a submitted MCU descriptor unconsumed (CPU index advances, DMA index
     * remains at zero).
     */
    ring_write(MT7921E_RX_RING0_EXT_CTRL, MT7921E_PREFETCH(0x000U, 4U));
    ring_write(MT7921E_RX_RING2_EXT_CTRL, MT7921E_PREFETCH(0x040U, 4U));
    ring_write(MT7921E_RX_RING3_EXT_CTRL, MT7921E_PREFETCH(0x080U, 4U));
    ring_write(MT7921E_RX_RING4_EXT_CTRL, MT7921E_PREFETCH(0x0c0U, 4U));
    ring_write(MT7921E_RX_RING5_EXT_CTRL, MT7921E_PREFETCH(0x100U, 4U));

    ring_write(MT7921E_TX_RING0_EXT_CTRL, MT7921E_PREFETCH(0x140U, 4U));
    ring_write(MT7921E_WFDMA0_BASE + 0x604U, MT7921E_PREFETCH(0x180U, 4U));
    ring_write(MT7921E_WFDMA0_BASE + 0x608U, MT7921E_PREFETCH(0x1c0U, 4U));
    ring_write(MT7921E_WFDMA0_BASE + 0x60cU, MT7921E_PREFETCH(0x200U, 4U));
    ring_write(MT7921E_WFDMA0_BASE + 0x610U, MT7921E_PREFETCH(0x240U, 4U));
    ring_write(MT7921E_WFDMA0_BASE + 0x614U, MT7921E_PREFETCH(0x280U, 4U));
    ring_write(MT7921E_WFDMA0_BASE + 0x618U, MT7921E_PREFETCH(0x2c0U, 4U));
    ring_write(MT7921E_TX_RING16_EXT_CTRL, MT7921E_PREFETCH(0x340U, 4U));
    ring_write(MT7921E_TX_RING17_EXT_CTRL, MT7921E_PREFETCH(0x380U, 4U));
}
/*
 * Return control to the firmware after an unsuccessful probe. Do not perform
 * the handoff while rings exist or WFDMA reports enabled/busy.
 */
int mt7921e_power_release(volatile void *mmio, size_t mmio_size) {
    if(mmio == NULL || mmio_size < MT7921E_DMA_REQUIRED_MMIO_SIZE ||
       rings_prepared)
        return -1;

    dma_mmio = (volatile uint8_t *) mmio;
    uint32_t global = mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    if(global & MT7921E_GLO_ACTIVE_MASK) {
        dma_mmio = NULL;
        printk(KERN_ERR "mt7921e: refusing ownership handoff while WFDMA is active\n");
        return -1;
    }

    int result = firmware_own();
    if(result == 0 && pcie_firmware_own() < 0)
        result = -1;
    dma_mmio = NULL;
    return result;
}

/*
 * Firmware power state is distinct from WFSYS INIT_DONE: the ROM must
 * report that its MCU is powered before accepting patch download, and the
 * N9 core must report ready after the RAM image is started.
 */
int mt7921e_wait_firmware_power(uint32_t timeout_ms) {
    if(dma_mmio == NULL || timeout_ms == 0 || timeout_ms > 10000U)
        return -1;
    for(uint32_t elapsed = 0; elapsed < timeout_ms; elapsed++) {
        uint32_t value;
        if(l1_read(0x7c0600f0U, &value) < 0)
            return -1;
        if(value & (1U << 0))
            return 0;
        mdelay(1);
    }
    return -1;
}

int mt7921e_wait_firmware_ready(uint32_t timeout_ms) {
    if(dma_mmio == NULL || timeout_ms == 0 || timeout_ms > 10000U)
        return -1;
    for(uint32_t elapsed = 0; elapsed < timeout_ms; elapsed++) {
        uint32_t value;
        if(l1_read(0x7c0600f0U, &value) < 0)
            return -1;
        if((value & 0x3U) == 0x3U)
            return 0;
        mdelay(1);
    }
    return -1;
}

int mt7921e_dma_prepare(pci_dev_t *dev,volatile void *mmio, size_t mmio_size) {
    if(!dev || dma_pinned || mmio == NULL || mmio_size < MT7921E_DMA_REQUIRED_MMIO_SIZE)
        return -1;
    if(rings_prepared)
        return dev==dma_device?0:-1;

    dma_mmio = (volatile uint8_t *) mmio;
    uint32_t global = mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    if(global & MT7921E_GLO_ACTIVE_MASK) {
        printk(KERN_ERR "mt7921e: WFDMA is enabled or busy; refusing ring setup\n");
        dma_mmio = NULL;
        return -1;
    }

    /* The reset/idle proof precedes domain attachment, and no DMA
     * addresses are published until all mappings are available. */
    if(pci_dma_prepare(dev)<0)return -1;
    dma_device=dev;
    if(tx_ring_alloc(&data_tx_ring, MT7921E_TX_DATA_COUNT,
                     MT7921E_TX_DATA_Q) < 0)
        goto fail;
    if(tx_ring_alloc(&fwdl_ring, MT7921E_TX_FWDL_COUNT,
                     MT7921E_TX_FWDL_Q) < 0)
        goto fail;
    if(tx_ring_alloc(&mcu_ring, MT7921E_TX_MCU_COUNT,
                     MT7921E_TX_MCU_Q) < 0)
        goto fail;
    if(rx_ring_alloc(&event_ring, MT7921E_RX_EVENT_COUNT,
                     MT7921E_RX_EVENT_BUFFER_SIZE,
                     MT7921E_RX_EVENT_RING_BASE) < 0)
        goto fail;
    /* Linux allocates RX ring 4 (0x540) for MCU-WA events after FW start. */
    if(rx_ring_alloc(&event_wa_ring, MT7921E_RX_WA_COUNT,
                     MT7921E_RX_EVENT_BUFFER_SIZE,
                     MT7921E_WFDMA0_BASE + 0x540U) < 0)
        goto fail;
    if(rx_ring_alloc(&data_ring, MT7921E_RX_DATA_COUNT,
                     MT7921E_RX_DATA_BUFFER_SIZE,
                     MT7921E_RX_DATA_RING_BASE) < 0)
        goto fail;

    /* Program the data, firmware-download and MCU TX queues. */
    prefetch_program();
    tx_ring_program(&data_tx_ring);
    tx_ring_program(&fwdl_ring);
    tx_ring_program(&mcu_ring);
    rx_ring_program(&event_ring);
    rx_ring_program(&event_wa_ring);
    rx_ring_program(&data_ring);
    dma_wmb();

    rings_prepared = 1;
    return 0;

fail:
    if(free_rings()<0)return -1;
    dma_device=NULL;
    dma_mmio = NULL;
    printk(KERN_ERR "mt7921e: unable to allocate WFDMA rings below 4 GiB\n");
    return -1;
}

/*
 * Submit one already formatted device payload. The caller must construct the
 * firmware/MCU packet header before passing data to this queue.
 */
static int tx_submit(mt7921e_tx_ring_t *ring, const void *data, size_t length) {
    if(!rings_prepared || !dma_running || !dma_healthy() || data == NULL || length == 0 ||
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
    /* Clearing DMA_DONE transfers descriptor ownership to the device. */
    ring->desc[idx].ctrl =
        ((uint32_t) length << MT7921E_DESC_LEN0_SHIFT) |
        MT7921E_DESC_LAST_SEC0;

    slot->busy = 1;
    ring->producer = (uint16_t) ((idx + 1) % ring->count);
    dma_wmb();
    ring_write(ring->reg_base + MT7921E_REG_CPU_INDEX, ring->producer);
    return 0;
}

int mt7921e_dma_tx_submit(int firmware_download, const void *data,
                          size_t length) {
    if(!rings_prepared)
        return -1;
    return tx_submit(firmware_download ? &fwdl_ring : &mcu_ring,
                     data, length);
}

/* DMA_DONE releases the descriptor. In cut-through mode the device
 * can still read the MPDU until TXRX_NOTIFY returns its MSDU token. */
static int consume_tx_free(const uint8_t *raw, size_t received) {
    if(received < 4U || (raw[3] >> 3) != 6U)
        return 0;
    size_t bytes = raw[0] | ((size_t)raw[1] << 8);
    unsigned count = raw[2] | ((raw[3] & 3U) << 8);
    if(bytes < 8U || bytes > received || count > (bytes - 8U) / 4U)
        return 1;

    uint64_t flags = spin_lock_irqsave(&data_tx_lock);
    for(size_t pos = 8U; count && pos + 4U <= bytes; pos += 4U) {
        /* WCID pair markers do not contribute to the MSDU count. */
        if(raw[pos + 3U] & 0x80U)
            continue;
        unsigned token = raw[pos + 2U] | ((unsigned)raw[pos + 3U] << 8);
        if(token < data_tx_ring.count)
            data_tx_ring.slots[token].awaiting_tx_free = 0;
        count--;
    }
    spin_unlock_irqrestore(&data_tx_lock, flags);
    return 1;
}

/* A slot is reusable only after both descriptor DMA and MSDU-token completion. */
static int tx_reclaim_slot(mt7921e_tx_ring_t *ring, uint16_t i) {
    mt7921e_tx_slot_t *slot = &ring->slots[i];
    if(!slot->busy || slot->awaiting_tx_free)
        return 0;
    if(!(ring->desc[i].ctrl & MT7921E_DESC_DMA_DONE))
        return 0;
    dma_rmb();
    slot->busy = 0;
    return 1;
}

static unsigned tx_reclaim(mt7921e_tx_ring_t *ring) {
    unsigned reclaimed = 0;
    for(uint16_t i = 0; i < ring->count; i++)
        reclaimed += tx_reclaim_slot(ring, i);
    return reclaimed;
}

unsigned mt7921e_dma_tx_reclaim(int firmware_download) {
    if(!rings_prepared)
        return 0;
    return tx_reclaim(firmware_download ? &fwdl_ring : &mcu_ring);
}

/* The TXD, hardware TXP and MPDU share one coherent allocation.
 * Use the slot index as the token for this single data TX ring. */
int mt7921e_dma_data_tx_submit(const void *txd, size_t txd_length,
                               const void *frame, size_t frame_length) {
    const size_t txwi_length = MT7921E_TXD_SIZE + MT7921E_TXP_SIZE;
    if(!rings_prepared || !dma_running || !dma_healthy() || txd == NULL ||
       txd_length != MT7921E_TXD_SIZE || frame == NULL || frame_length == 0 ||
       frame_length > MT7921E_TX_BUFFER_SIZE - txwi_length ||
       frame_length > 0x0fffU)
        return -1;

    uint64_t irq_flags = spin_lock_irqsave(&data_tx_lock);
    uint16_t idx = data_tx_ring.producer;
    /* Only this slot can block submission. Avoid a full ring scan per packet. */
    (void)tx_reclaim_slot(&data_tx_ring, idx);
    mt7921e_tx_slot_t *slot = &data_tx_ring.slots[idx];
    volatile mt7921e_dma_desc_t *desc = &data_tx_ring.desc[idx];
    if(slot->busy || !(desc->ctrl & MT7921E_DESC_DMA_DONE)) {
        spin_unlock_irqrestore(&data_tx_lock, irq_flags);
        return -1;
    }
    if((slot->buffer_dma >> 32) != 0 ||
       slot->buffer_dma > 0xffffffffULL - txwi_length) {
        spin_unlock_irqrestore(&data_tx_lock, irq_flags);
        return -1;
    }

    memcpy(slot->buffer, txd, MT7921E_TXD_SIZE);
    memcpy(slot->buffer + txwi_length, frame, frame_length);
    mt7921e_txp_build(slot->buffer + MT7921E_TXD_SIZE, idx,
                       (uint32_t)(slot->buffer_dma + txwi_length),
                       (uint16_t)frame_length);

    desc->buf0 = (uint32_t) slot->buffer_dma;
    desc->buf1 = 0;
    desc->info = 0;
    desc->ctrl = ((uint32_t) txwi_length << MT7921E_DESC_LEN0_SHIFT) |
                 MT7921E_DESC_LAST_SEC0;
    slot->busy = 1;
    slot->awaiting_tx_free = 1;
    data_tx_ring.producer = (uint16_t) ((idx + 1U) % data_tx_ring.count);
    dma_wmb();
    ring_write(data_tx_ring.reg_base + MT7921E_REG_CPU_INDEX,
               data_tx_ring.producer);
    spin_unlock_irqrestore(&data_tx_lock, irq_flags);
    return 0;
}

unsigned mt7921e_dma_data_tx_reclaim(void) {
    if(!rings_prepared)
        return 0;
    uint64_t irq_flags = spin_lock_irqsave(&data_tx_lock);
    unsigned reclaimed = tx_reclaim(&data_tx_ring);
    spin_unlock_irqrestore(&data_tx_lock, irq_flags);
    return reclaimed;
}

static void rx_recycle(mt7921e_rx_ring_t *ring, uint16_t idx) {
    volatile mt7921e_dma_desc_t *desc = &ring->desc[idx];
    desc->buf0 = (uint32_t) ring->buffer_dma[idx];
    desc->buf1 = 0;
    desc->info = 0;
    desc->ctrl = ring->buffer_size << MT7921E_DESC_LEN0_SHIFT;
    ring->consumer = (uint16_t) ((idx + 1U) % ring->count);
    ring->pending_recycle++;
}

static void rx_publish(mt7921e_rx_ring_t *ring) {
    if(!ring->pending_recycle) return;
    uint16_t last = ring->consumer ? ring->consumer - 1U : ring->count - 1U;
    dma_wmb();
    /* Publish every recycled descriptor up to last in a single doorbell. */
    ring_write(ring->reg_base + MT7921E_REG_CPU_INDEX, last);
    ring->pending_recycle = 0;
}

static void rx_recycle_immediate(mt7921e_rx_ring_t *ring, uint16_t idx) {
    rx_recycle(ring, idx);
    rx_publish(ring);
}

/*
 *  1 = event copied
 *  0 = no event ready
 * -1 = invalid arguments or invalid descriptor
 * -2 = destination too small; *length receives required capacity and the
 *      descriptor remains CPU-owned so the caller can retry with a larger one.
 */
static int rx_poll_ring(mt7921e_rx_ring_t *ring, void *buffer,
                         size_t capacity, size_t *length) {
    uint16_t idx = ring->consumer;
    volatile mt7921e_dma_desc_t *desc = &ring->desc[idx];
    dma_rmb();
    uint32_t ctrl = desc->ctrl;
    if(!(ctrl & MT7921E_DESC_DMA_DONE))
        return 0;
    dma_rmb();      // the packet is read after the bit

    size_t received =
        (ctrl & MT7921E_DESC_LEN0_MASK) >> MT7921E_DESC_LEN0_SHIFT;
    if(received == 0 || received > ring->buffer_size) {
        rx_recycle_immediate(ring, idx);
        return -1;
    }
    if(consume_tx_free(ring->buffers[idx], received)) {
        rx_recycle_immediate(ring, idx);
        return -1;
    }
    if(received > capacity) {
        *length = received;
        return -2;
    }

    memcpy(buffer, ring->buffers[idx], received);
    *length = received;
    rx_recycle_immediate(ring, idx);
    return 1;
}

int mt7921e_dma_rx_poll(void *buffer, size_t capacity, size_t *length) {
    if(length == NULL)
        return -1;
    *length = 0;
    if(!rings_prepared || !dma_running || !dma_healthy() || buffer == NULL || capacity == 0)
        return -1;

    /* WM responses use ring 0 before FW start; MCU-WA uses ring 4 afterwards. */
    int result = rx_poll_ring(&event_ring, buffer, capacity, length);
    if(result != 0)
        return result;
    return rx_poll_ring(&event_wa_ring, buffer, capacity, length);
}

enum mt7921e_rx_packet_type mt7921e_rx_packet_type(const void *packet, size_t length) {
    if(packet == NULL || length < 4U)
        return MT7921E_RX_OTHER;
    const uint8_t *raw = packet;
    unsigned type = raw[3] >> 3;
    unsigned flag = raw[2] & 0x0fU;
    /* Connac2 RX_EVENT with flag 1 carries a normal MCU-delivered MPDU. */
    if(type == 7U && flag != 1U)
        return MT7921E_RX_EVENT;
    if(type == 2U || type == 8U || (type == 7U && flag == 1U))
        return MT7921E_RX_MPDU;
    return MT7921E_RX_OTHER;
}

/* Connac2 RXD groups follow the six-DWORD base in order 4, 1, 2, 3, 5. */
int mt7921e_rx_decode(const void *packet, size_t received, const uint8_t **mpdu,
                      size_t *frame_length, int8_t *rssi_dbm, uint8_t *channel,
                      mt7921e_dma_rx_security_t *security) {
    if(!mpdu || !frame_length || !rssi_dbm || !channel)
        return -1;
    *mpdu = NULL;
    *frame_length = 0;
    *rssi_dbm = -127;
    *channel = 0;
    if(security)
        memset(security, 0, sizeof(*security));
    if(received < 24U || mt7921e_rx_packet_type(packet, received) != MT7921E_RX_MPDU)
        return -1;

    const uint8_t *raw = packet;
    uint32_t rxd1 = (uint32_t) raw[4] | ((uint32_t) raw[5] << 8) |
                    ((uint32_t) raw[6] << 16) | ((uint32_t) raw[7] << 24);
    uint32_t rxd2 = (uint32_t) raw[8] | ((uint32_t) raw[9] << 8) |
                    ((uint32_t) raw[10] << 16) | ((uint32_t) raw[11] << 24);
    uint32_t rxd3 = (uint32_t) raw[12] | ((uint32_t) raw[13] << 8) |
                    ((uint32_t) raw[14] << 16) | ((uint32_t) raw[15] << 24);
    /* RXD4 payload format != 0 is a hardware-split A-MSDU. Do not feed
     * partial aggregates to the ordinary MPDU/CCMP replay path. */
    if(raw[16]&3U)return -1;

    if(security) {
        security->cipher_mode=(uint8_t)((rxd1>>16)&0x1fU);
        security->key_id=(uint8_t)((rxd1>>21)&0x03U);
        security->decrypted=(uint8_t)(
            security->cipher_mode!=0U &&
            (rxd1&((1U<<23)|(1U<<24)))==0U);
    }

    /*
     * Reject frames with FCS/ICV/MIC errors, an unsupported band, an
     * aggregated-MSDU error, a length error, or header translation. MyOS
     * consumes native 802.11 MPDUs and performs its own LLC/SNAP decap.
     */
    if((rxd1 & ((1U<<28)|(1U<<27)|(1U<<25)|(1U<<26)))!=0U ||
       (rxd2 & ((1U<<13)|(1U<<23)|(1U<<24)|(1U<<25)))!=0U) {
        return -1;
    }

    size_t offset = 24U;
    if(rxd1 & (1U << 14))
        offset += 16U; /* RXD group 4 */
    if(rxd1 & (1U << 11)) {
        /* Group 1 carries the six-byte PN for hardware-decrypted frames. */
        if(security && security->decrypted &&
           security->cipher_mode==MT7921E_RX_CIPHER_CCMP) {
            if(offset>received || received-offset<6U) {
                return -1;
            }
            const uint8_t *iv=raw+offset;
            /* Connac2 exposes the PN octets in reverse order. */
            security->packet_number=((uint64_t)iv[5]<<40) |
                ((uint64_t)iv[4]<<32) | ((uint64_t)iv[3]<<24) |
                ((uint64_t)iv[2]<<16) | ((uint64_t)iv[1]<<8) |
                (uint64_t)iv[0];
        }
        offset += 16U; /* RXD group 1 */
    }
    if(rxd1 & (1U << 12))
        offset += 8U;  /* RXD group 2 */

    if(rxd1 & (1U << 13)) {
        if(offset > received || received - offset < 8U) {
            return -1;
        }
        uint32_t prxv1 = (uint32_t) raw[offset + 4U] |
                         ((uint32_t) raw[offset + 5U] << 8) |
                         ((uint32_t) raw[offset + 6U] << 16) |
                         ((uint32_t) raw[offset + 7U] << 24);
        offset += 8U;
        if(rxd1 & (1U << 15)) {
            /* Group 5 carries the final RXV sample used for signal strength. */
            if(received - offset < 72U) {
                return -1;
            }
            prxv1 = (uint32_t) raw[offset + 24U] |
                    ((uint32_t) raw[offset + 25U] << 8) |
                    ((uint32_t) raw[offset + 26U] << 16) |
                    ((uint32_t) raw[offset + 27U] << 24);
            offset += 72U;
        }
        uint8_t rcpi0 = (uint8_t) prxv1;
        *rssi_dbm = (int8_t) (((int) rcpi0 - 220) / 2);
    }

    offset += (size_t) ((rxd2 >> 14) & 0x3U) * 2U;
    if(offset > received) {
        return -1;
    }

    if(received - offset < 16U)          /* a Block Ack request has 20 bytes */
        return -1;
    *channel = (uint8_t)((rxd3 >> 8) & 0xffU);
    *mpdu = raw + offset;
    *frame_length = received - offset;
    return 1;
}

int mt7921e_dma_rx_data_poll_batch(void *frame, size_t capacity,
                               size_t *frame_length, int8_t *rssi_dbm,
                               uint8_t *channel,
                               mt7921e_dma_rx_security_t *security) {
    if(!frame || !capacity || !frame_length || !rssi_dbm || !channel)
        return -1;
    *frame_length = 0;
    if(!rings_prepared || !dma_running || !dma_healthy())
        return -1;

    uint16_t idx = data_ring.consumer;
    uint32_t ctrl = data_ring.desc[idx].ctrl;
    if(!(ctrl & MT7921E_DESC_DMA_DONE))
        return 0;
    dma_rmb();
    size_t received = (ctrl & MT7921E_DESC_LEN0_MASK) >> MT7921E_DESC_LEN0_SHIFT;
    const uint8_t *raw = data_ring.buffers[idx], *mpdu;
    int result = -1;
    if(received <= data_ring.buffer_size && !consume_tx_free(raw, received)) {
        if(mt7921e_rx_packet_type(raw, received) == MT7921E_RX_EVENT) {
            mt7921e_mcu_rx_event(raw, received);
        } else {
            result = mt7921e_rx_decode(raw, received, &mpdu, frame_length, rssi_dbm,
                                       channel, security);
            if(result > 0) {
                if(*frame_length > capacity)
                    result = -2;
                else
                    memcpy(frame, mpdu, *frame_length);
            }
        }
    }
    rx_recycle(&data_ring, idx);
    if(data_ring.pending_recycle >= 16U) rx_publish(&data_ring);
    return result;
}

void mt7921e_dma_rx_data_flush(void) {
    if(rings_prepared && dma_running && dma_healthy()) rx_publish(&data_ring);
}

int mt7921e_dma_rx_data_poll_ex(void *frame, size_t capacity,
                               size_t *frame_length, int8_t *rssi_dbm,
                               uint8_t *channel,
                               mt7921e_dma_rx_security_t *security) {
    int result = mt7921e_dma_rx_data_poll_batch(frame, capacity, frame_length,
                                               rssi_dbm, channel, security);
    mt7921e_dma_rx_data_flush();
    return result;
}

/*
 * Stop WFDMA without resetting the block. Hardware requires the engines to
 * become idle before DMASHDL is disabled or the WFDMA reset is asserted.
 * This routine performs only the first, BAR0-accessible part of that sequence.
 *
 * Returns 0 when both engines are disabled and idle, -1 on invalid state or
 * timeout. On timeout ring memory must remain allocated.
 */

/*
 * Reset WFDMA0 and DMASHDL while keeping PCI bus mastering disabled.
 * This is an initialization-only operation: no TX descriptor may be in flight.
 * It deliberately does not enable either DMA engine.
 */
int mt7921e_dma_reset(void) {
    if(!rings_prepared || dma_mmio == NULL)
        return -1;

    if(mt7921e_dma_stop() < 0)
        return -1;

    for(uint16_t i = 0; i < data_tx_ring.count; i++)
        if(data_tx_ring.slots[i].busy)
            return -1;
    for(uint16_t i = 0; i < fwdl_ring.count; i++)
        if(fwdl_ring.slots[i].busy)
            return -1;
    for(uint16_t i = 0; i < mcu_ring.count; i++)
        if(mcu_ring.slots[i].busy)
            return -1;

    /*
     * Match Linux mt792x_dma_disable(): stop WFDMA and wait for idle
     * (mt7921e_dma_stop() above), disable DMASHDL, set bypass, then reset.
     */
    uint32_t ext = mmio_read32(dma_mmio, MT7921E_GLO_CFG_EXT0);
    mmio_write32(dma_mmio, MT7921E_GLO_CFG_EXT0,
                 ext & ~MT7921E_EXT0_DMASHDL_ENABLE);
    (void) mmio_read32(dma_mmio, MT7921E_GLO_CFG_EXT0);
    ext = mmio_read32(dma_mmio, MT7921E_GLO_CFG_EXT0);
    if(ext & MT7921E_EXT0_DMASHDL_ENABLE) {
        printk(KERN_ERR "mt7921e: unable to disable WFDMA-to-DMASHDL path\n");
        return -1;
    }

    if(l1_update(MT7921E_DMASHDL_SW_CONTROL, 0,
                 MT7921E_DMASHDL_BYPASS) < 0) {
        printk(KERN_ERR "mt7921e: unable to set DMASHDL bypass\n");
        return -1;
    }

    /* Reset only after WFDMA is idle and DMASHDL is bypassed. */
    uint32_t reset = mmio_read32(dma_mmio, MT7921E_WFDMA0_RESET);
    uint32_t reset_mask = MT7921E_RESET_LOGIC | MT7921E_RESET_DMASHDL;
    reset &= ~reset_mask;
    mmio_write32(dma_mmio, MT7921E_WFDMA0_RESET, reset);
    (void) mmio_read32(dma_mmio, MT7921E_WFDMA0_RESET);
    reset |= reset_mask;
    mmio_write32(dma_mmio, MT7921E_WFDMA0_RESET, reset);
    (void) mmio_read32(dma_mmio, MT7921E_WFDMA0_RESET);

    /* Reset software indices and restore the descriptor/ring programming. */
    data_tx_ring.producer = 0;
    fwdl_ring.producer = 0;
    mcu_ring.producer = 0;
    event_ring.consumer = 0;
    for(uint16_t i = 0; i < data_tx_ring.count; i++)
        data_tx_ring.desc[i].ctrl = MT7921E_DESC_DMA_DONE;
    for(uint16_t i = 0; i < fwdl_ring.count; i++)
        fwdl_ring.desc[i].ctrl = MT7921E_DESC_DMA_DONE;
    for(uint16_t i = 0; i < mcu_ring.count; i++)
        mcu_ring.desc[i].ctrl = MT7921E_DESC_DMA_DONE;
    for(uint16_t i = 0; i < event_ring.count; i++) {
        event_ring.desc[i].buf0 = (uint32_t) event_ring.buffer_dma[i];
        event_ring.desc[i].buf1 = 0;
        event_ring.desc[i].info = 0;
        event_ring.desc[i].ctrl =
            event_ring.buffer_size << MT7921E_DESC_LEN0_SHIFT;
    }
    event_wa_ring.consumer = 0;
    for(uint16_t i = 0; i < event_wa_ring.count; i++) {
        event_wa_ring.desc[i].buf0 = (uint32_t) event_wa_ring.buffer_dma[i];
        event_wa_ring.desc[i].buf1 = 0;
        event_wa_ring.desc[i].info = 0;
        event_wa_ring.desc[i].ctrl =
            event_wa_ring.buffer_size << MT7921E_DESC_LEN0_SHIFT;
    }
    for(uint16_t i = 0; i < data_ring.count; i++) {
        data_ring.desc[i].buf0 = (uint32_t) data_ring.buffer_dma[i];
        data_ring.desc[i].buf1 = 0;
        data_ring.desc[i].info = 0;
        data_ring.desc[i].ctrl =
            data_ring.buffer_size << MT7921E_DESC_LEN0_SHIFT;
    }

    prefetch_program();
    tx_ring_program(&data_tx_ring);
    tx_ring_program(&fwdl_ring);
    tx_ring_program(&mcu_ring);
    rx_ring_program(&event_ring);
    rx_ring_program(&event_wa_ring);
    rx_ring_program(&data_ring);
    dma_wmb();

    uint32_t global = mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    if(global & MT7921E_GLO_ACTIVE_MASK) {
        printk(KERN_ERR "mt7921e: WFDMA unexpectedly active after reset\n");
        return -1;
    }

    return 0;
}

/*
 * Start the prepared MCU, event and 802.11 data paths. The caller must have enabled PCI
 * bus mastering only after every descriptor and buffer is DMA-addressable.
 * RX is enabled before TX so firmware events cannot race an unarmed ring.
 */
int mt7921e_dma_start(void) {
    if(!rings_prepared || dma_pinned || dma_mmio == NULL || !dma_device ||
       (dma_device->dma_domain && !iommu_domain_healthy(dma_device->dma_domain)))
        return -1;

    uint32_t global = mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    if(global & (MT7921E_GLO_TX_DMA_BUSY | MT7921E_GLO_RX_DMA_BUSY))
        return -1;

    /*
     * Match the MT7921 PCI WFDMA mode configured by Linux before enabling
     * the engines. TX_WB_DDONE is required by descriptor reclamation.
     */
    /*
     * Match mt7921_dma_init()/mt7921_dma_enable() in Linux: these are the
     * bits explicitly enabled by the upstream PCIe driver. In particular,
     * do not force RX_WB_DDONE or rewrite DMA_SIZE/FIFO_DIS_CHECK here;
     * those bits are not part of the MT7921 enable sequence.
     */
    const uint32_t config_mask =
        MT7921E_GLO_TX_WB_DDONE |
        MT7921E_GLO_FIFO_LITTLE_ENDIAN |
        MT7921E_GLO_CSR_DISP_BASE_PTR_CHAIN_EN |
        MT7921E_GLO_OMIT_RX_INFO_PFET2 |
        MT7921E_GLO_OMIT_TX_INFO |
        MT7921E_GLO_CLK_GAT_DIS;
    const uint32_t config_value = config_mask;

    /* Only accept a fully enabled engine with the expected configuration. */
    if((global & (MT7921E_GLO_TX_DMA_EN | MT7921E_GLO_RX_DMA_EN)) ==
       (MT7921E_GLO_TX_DMA_EN | MT7921E_GLO_RX_DMA_EN) &&
       (global & config_mask) == config_value) {
        dma_running = 1;
        return 0;
    }
    if(global & (MT7921E_GLO_TX_DMA_EN | MT7921E_GLO_RX_DMA_EN)) {
        if(mt7921e_dma_stop() < 0)
            return -1;
        global = mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    }

    global &= ~config_mask;
    global |= config_value;
    ring_write(MT7921E_GLO_CFG, global);
    (void) mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    global = mmio_read32(dma_mmio, MT7921E_GLO_CFG);

    /*
     * Match mt7921_dma_enable() in Linux: reset every TX DMA pointer after
     * all queue registers/descriptors are programmed and before enabling the
     * engines. Resetting only WFDMA logic/DMASHDL does not reset DTX pointers.
     */
    ring_write(MT7921E_WFDMA0_RST_DTX_PTR, 0xffffffffU);
    (void) mmio_read32(dma_mmio, MT7921E_WFDMA0_RST_DTX_PTR);
    ring_write(MT7921E_WFDMA0_PRI_DLY_INT_CFG0, 0U);
    (void) mmio_read32(dma_mmio, MT7921E_WFDMA0_PRI_DLY_INT_CFG0);

    /* Publish all initial RX descriptors before giving the engine ownership. */
    dma_wmb();
    ring_write(MT7921E_GLO_CFG, global | MT7921E_GLO_RX_DMA_EN);
    (void) mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    global = mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    if(!(global & MT7921E_GLO_RX_DMA_EN))
        return -1;

    ring_write(MT7921E_GLO_CFG, global | MT7921E_GLO_TX_DMA_EN);
    (void) mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    global = mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    if((global & (MT7921E_GLO_TX_DMA_EN | MT7921E_GLO_RX_DMA_EN)) !=
       (MT7921E_GLO_TX_DMA_EN | MT7921E_GLO_RX_DMA_EN)) {
        (void) mt7921e_dma_stop();
        return -1;
    }

    dma_running = 1;
    /* Required by the MT7921 PCIe path to reinitialize MCU-side WFDMA. */
    if(l1_update(MT7921E_WFDMA_DUMMY_CR, 0,
                 MT7921E_WFDMA_NEED_REINIT) < 0) {
        printk(KERN_ERR "mt7921e: unable to set WFDMA NEED_REINIT\n");
        (void) mt7921e_dma_stop();
        return -1;
    }
    return 0;
}

/*
 * MAC settings of Linux mt7921_mac_init(), with one difference: A-MSDUs and
 * 802.11 headers stay as they came, because the driver parses whole MPDUs.
 */
int mt7921e_mac_setup(void) {
    int failed = 0;
    failed |= l1_update(MT7921E_MDP_DCR1, MT7921E_RX_LENGTH_MASK & ~MT7921E_RX_LENGTH_MAX,
                        MT7921E_RX_LENGTH_MAX);
    failed |= l1_update(MT7921E_MDP_DCR0,
                        MT7921E_MDP_DEAGGREGATE | MT7921E_MDP_TRANSLATE_HEADER, 0);
    /* Delimiters between the MPDUs of an aggregate leave time for the peer. */
    failed |= l1_update(MT7921E_TMAC_CTCR0, 0, MT7921E_TMAC_DELIMITER_TIME |
                        MT7921E_TMAC_DELIMITER_EN | MT7921E_TMAC_DELIMITER_VHT_EN);
    failed |= l1_update(MT7921E_WF_DMA_DCR0,
                        (MT7921E_RX_LENGTH_MASK & ~MT7921E_RX_LENGTH_MAX) | MT7921E_RXD_GROUP5_EN,
                        MT7921E_RX_LENGTH_MAX);
    return failed ? -1 : 0;
}

int mt7921e_dma_stop(void) {
    if(!rings_prepared || dma_mmio == NULL)
        return -1;

    uint32_t global = mmio_read32(dma_mmio, MT7921E_GLO_CFG);
    global &= ~(MT7921E_GLO_TX_DMA_EN |
                MT7921E_GLO_RX_DMA_EN |
                MT7921E_GLO_CSR_DISP_BASE_PTR_CHAIN_EN |
                MT7921E_GLO_OMIT_TX_INFO |
                MT7921E_GLO_OMIT_RX_INFO |
                MT7921E_GLO_OMIT_RX_INFO_PFET2);
    ring_write(MT7921E_GLO_CFG, global);

    /* Flush the posted MMIO write before polling engine status. */
    (void) mmio_read32(dma_mmio, MT7921E_GLO_CFG);

    for(uint32_t timeout = 0; timeout < 1000000U; timeout++) {
        global = mmio_read32(dma_mmio, MT7921E_GLO_CFG);
        if(!(global & MT7921E_GLO_ACTIVE_MASK)) {
            dma_running = 0;
            return 0;
        }
        __asm__ volatile("pause");
    }

    printk(KERN_ERR "mt7921e: WFDMA did not become idle; keeping DMA memory allocated\n");
    return -1;
}

int mt7921e_dma_release(void) {
    if(dma_pinned)return -1;
    if(!rings_prepared)return 0;
    if(mt7921e_dma_stop()<0 || pci_stop_dma_checked(dma_device)<0)return -1;
    if(free_rings()<0)return -1;
    rings_prepared=0;
    dma_running=0;
    dma_mmio=NULL;
    dma_device=NULL;
    return 0;
}

int mt7921e_dma_is_prepared(void) {
    return rings_prepared || dma_pinned;
}

int mt7921e_dma_rx_data_poll(void *frame, size_t capacity,
                             size_t *frame_length, int8_t *rssi_dbm,
                             uint8_t *channel) {
    return mt7921e_dma_rx_data_poll_ex(frame,capacity,frame_length,
                                       rssi_dbm,channel,NULL);
}
