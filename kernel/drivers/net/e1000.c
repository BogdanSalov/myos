/*
 * Intel 8254x / 82574 gigabit Ethernet ("e1000"): legacy descriptors,
 * rings of 32 receive and 32 transmit descriptors, one 2 KB buffer (a
 * netbuf) per descriptor. Each card is a netdev_t "eth%d"; the driver knows
 * nothing about the protocols above it (kernel/net/core/dev.c).
 *
 * Interrupts: MSI if the card has it (82574L = QEMU e1000e). The handler only
 * reads ICR (that acknowledges it) and calls netdev_schedule. Without MSI
 * (82540EM = QEMU e1000: INTx, which isn't routed in APIC mode) the net
 * thread polls the card.
 *
 * Receive ring: only the net thread touches it (e1000_poll), no lock.
 * Transmit ring: any thread may send, under tx_lock; tx_clean is the oldest
 * descriptor the card may still be sending.
 */
#include <types.h>
#include <drivers/net/e1000.h>
#include <drivers/pci.h>
#include <drivers/iommu.h>
#include <net/netbuf.h>
#include <net/netdev.h>
#include <net/ethernet.h>
#include <mm/memory.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/timer.h>
#include <proc/props.h>
#include <proc/spinlock.h>
#include <shared/string.h>
#include <kmsg.h>

// Registers (offsets in BAR 0)
#define E1000_CTRL          0x0000U
#define E1000_STATUS        0x0008U
#define E1000_EERD          0x0014U
#define E1000_ICR           0x00C0U
#define E1000_IMS           0x00D0U
#define E1000_IMC           0x00D8U
#define E1000_RCTL          0x0100U
#define E1000_TCTL          0x0400U
#define E1000_TIPG          0x0410U
#define E1000_RDBAL         0x2800U
#define E1000_RDBAH         0x2804U
#define E1000_RDLEN         0x2808U
#define E1000_RDH           0x2810U
#define E1000_RDT           0x2818U
#define E1000_TDBAL         0x3800U
#define E1000_TDBAH         0x3804U
#define E1000_TDLEN         0x3808U
#define E1000_TDH           0x3810U
#define E1000_TDT           0x3818U
#define E1000_MTA_BASE      0x5200U
#define E1000_RAL0          0x5400U
#define E1000_RAH0          0x5404U

#define E1000_CTRL_LRST     (1U << 3)
#define E1000_CTRL_ASDE     (1U << 5)
#define E1000_CTRL_SLU      (1U << 6)
#define E1000_CTRL_ILOS     (1U << 7)
#define E1000_CTRL_RST      (1U << 26)
#define E1000_CTRL_VME      (1U << 30)
#define E1000_CTRL_PHY_RST  (1U << 31)
#define E1000_STATUS_LU     (1U << 1)
#define E1000_RAH_AV        (1U << 31)

#define E1000_RCTL_EN       (1U << 1)
#define E1000_RCTL_BAM      (1U << 15)
#define E1000_RCTL_BSIZE_2048 (0U << 16)
#define E1000_RCTL_SECRC    (1U << 26)

#define E1000_TCTL_EN       (1U << 1)
#define E1000_TCTL_PSP      (1U << 3)
#define E1000_TCTL_CT_SHIFT 4U
#define E1000_TCTL_COLD_SHIFT 12U

#define E1000_ICR_TXDW      (1U << 0)
#define E1000_ICR_LSC       (1U << 2)
#define E1000_ICR_RXDMT0    (1U << 4)
#define E1000_ICR_RXO       (1U << 6)
#define E1000_ICR_RXT0      (1U << 7)

#define E1000_RXD_STAT_DD   (1U << 0)
#define E1000_RXD_STAT_EOP  (1U << 1)
#define E1000_TXD_CMD_EOP   (1U << 0)
#define E1000_TXD_CMD_IFCS  (1U << 1)
#define E1000_TXD_CMD_RS    (1U << 3)
#define E1000_TXD_STAT_DD   (1U << 0)

#define RX_DESC_COUNT       32
#define TX_DESC_COUNT       32
#define MTA_ENTRIES         128
#define RX_BUF_SIZE         NETBUF_RX_SIZE  // RCTL.BSIZE 2048
#define ETH_FRAME_MAX       1514        // without the FCS (the card adds it)
#define E1000_MAX_CARDS     4

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint16_t length;
    uint16_t checksum;
    uint8_t  status;
    uint8_t  errors;
    uint16_t special;
} e1000_rx_desc_t;

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint16_t length;
    uint8_t  cso;
    uint8_t  cmd;
    uint8_t  status;
    uint8_t  css;
    uint16_t special;
} e1000_tx_desc_t;

typedef struct {
    pci_dev_t *pci;
    volatile uint8_t *mmio;
    netdev_t dev;
    uint8_t vector;             // 0: polled
    uint64_t irqs;

    volatile e1000_rx_desc_t *rx_descs;
    uint64_t rx_descs_phys;
    netbuf_t *rx_bufs[RX_DESC_COUNT];
    uint8_t *rx_dma,*tx_dma;
    uint64_t rx_dma_bus,tx_dma_bus;
    uint16_t rx_idx;            // next descriptor the card fills

    spinlock_t tx_lock;
    volatile e1000_tx_desc_t *tx_descs;
    uint64_t tx_descs_phys;
    netbuf_t *tx_bufs[TX_DESC_COUNT];
    uint16_t tx_idx;            // next free descriptor
    uint16_t tx_clean;          // oldest descriptor not reclaimed yet
} e1000_dev_t;

static e1000_dev_t *cards[E1000_MAX_CARDS];
static int ncards;

// The descriptors are written by the card: the compiler must not move
// accesses to them across the register writes that hand them over
#define barrier() asm volatile("" ::: "memory")

static inline uint32_t rd32(e1000_dev_t *d, uint32_t off) {
    return *(volatile uint32_t *) (d->mmio + off);
}

static inline void wr32(e1000_dev_t *d, uint32_t off, uint32_t val) {
    *(volatile uint32_t *) (d->mmio + off) = val;
}

static uint16_t eeprom_read16(e1000_dev_t *d, uint8_t addr) {
    wr32(d, E1000_EERD, ((uint32_t) addr << 8) | 1U);
    uint32_t val = 0;
    for(int i = 0; i < 100000; i++) {
        val = rd32(d, E1000_EERD);
        if(val & (1U << 4))
            break;
        asm volatile("pause");
    }
    return (uint16_t) (val >> 16);
}

/**
 * The MAC: receive address 0 (the card loads it from the EEPROM at reset),
 * else the EEPROM itself (then written to receive address 0)
 */
static void read_mac(e1000_dev_t *d) {
    uint8_t *mac = d->dev.dev_addr;
    uint32_t ral = rd32(d, E1000_RAL0);
    uint32_t rah = rd32(d, E1000_RAH0);
    if(rah & E1000_RAH_AV) {
        for(int i = 0; i < 4; i++)
            mac[i] = (uint8_t) (ral >> (8 * i));
        mac[4] = (uint8_t) rah;
        mac[5] = (uint8_t) (rah >> 8);
        return;
    }
    for(int i = 0; i < 3; i++) {
        uint16_t w = eeprom_read16(d, (uint8_t) i);
        mac[2 * i] = (uint8_t) w;
        mac[2 * i + 1] = (uint8_t) (w >> 8);
    }
    wr32(d, E1000_RAL0, mac[0] | (mac[1] << 8) | (mac[2] << 16) | ((uint32_t) mac[3] << 24));
    wr32(d, E1000_RAH0, mac[4] | (mac[5] << 8) | E1000_RAH_AV);
}

static int link_up(e1000_dev_t *d) {
    return (rd32(d, E1000_STATUS) & E1000_STATUS_LU) != 0;
}

/* ------------------------------------------------------------------------- */
/* Transmit                                                                  */
/* ------------------------------------------------------------------------- */

// Frees the buffers the card has sent, oldest first (tx_lock held)
static void reclaim_tx_locked(e1000_dev_t *d) {
    while(d->tx_clean != d->tx_idx) {
        uint16_t i = d->tx_clean;
        if(!(d->tx_descs[i].status & E1000_TXD_STAT_DD))
            break;
        barrier();
        netbuf_free(d->tx_bufs[i]);
        d->tx_bufs[i] = NULL;
        d->tx_descs[i].status = 0;
        d->tx_clean = (uint16_t) ((i + 1) % TX_DESC_COUNT);
    }
}

static int e1000_xmit(netdev_t *dev, netbuf_t *nb) {
    e1000_dev_t *d = (e1000_dev_t *) dev->priv;
    if((d->pci->dma_domain && !iommu_domain_healthy(d->pci->dma_domain)) || nb->len == 0 || nb->len > ETH_FRAME_MAX) {
        netbuf_free(nb);
        return -1;
    }
    uint64_t f = spin_lock_irqsave(&d->tx_lock);
    reclaim_tx_locked(d);
    uint16_t idx = d->tx_idx;
    uint16_t next = (uint16_t) ((idx + 1) % TX_DESC_COUNT);
    if(next == d->tx_clean) {               // ring full (one slot stays empty)
        spin_unlock_irqrestore(&d->tx_lock, f);
        netbuf_free(nb);
        return -1;
    }
    volatile e1000_tx_desc_t *desc = &d->tx_descs[idx];
    d->tx_bufs[idx] = nb;
    if(d->tx_dma) {
        memcpy(d->tx_dma+(size_t)idx*PAGE_SIZE,nb->data,nb->len);
        desc->addr=d->tx_dma_bus+(uint64_t)idx*PAGE_SIZE;
    } else desc->addr = netbuf_data_phys(nb);
    desc->length = (uint16_t) nb->len;
    desc->cso = 0;
    desc->cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_IFCS | E1000_TXD_CMD_RS;
    desc->status = 0;
    desc->css = 0;
    desc->special = 0;
    d->tx_idx = next;
    barrier();
    wr32(d, E1000_TDT, next);
    spin_unlock_irqrestore(&d->tx_lock, f);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Receive (net thread)                                                      */
/* ------------------------------------------------------------------------- */

static int e1000_poll(netdev_t *dev, int budget) {
    e1000_dev_t *d = (e1000_dev_t *) dev->priv;
    if(d->pci->dma_domain && !iommu_domain_healthy(d->pci->dma_domain)) return 0;

    uint64_t f = spin_lock_irqsave(&d->tx_lock);
    reclaim_tx_locked(d);
    spin_unlock_irqrestore(&d->tx_lock, f);

    netdev_carrier(dev, link_up(d));

    int n = 0;
    while(n < budget) {
        uint16_t idx = d->rx_idx;
        volatile e1000_rx_desc_t *desc = &d->rx_descs[idx];
        uint8_t status = desc->status;
        if(!(status & E1000_RXD_STAT_DD))
            break;
        barrier();
        netbuf_t *ready = d->rx_bufs[idx];
        uint16_t len = desc->length;
        // Frames longer than one buffer (no EOP) or with errors are dropped,
        // and so is this one when no new buffer can replace it
        int good = (status & E1000_RXD_STAT_EOP) && desc->errors == 0 && len > 0 && len <= RX_BUF_SIZE;
        netbuf_t *repl = good ? netbuf_alloc(RX_BUF_SIZE, NETBUF_HEADROOM) : NULL;
        if(d->rx_dma) {
            if(repl) {
                memcpy(repl->data,d->rx_dma+(size_t)idx*PAGE_SIZE,len);
                ready=repl;
            } else netdev_stat_add(good ? &dev->stats.rx_dropped : &dev->stats.rx_errors,1);
        } else if(repl) {
            d->rx_bufs[idx] = repl;
            desc->addr = netbuf_data_phys(repl);
        } else {
            netdev_stat_add(good ? &dev->stats.rx_dropped : &dev->stats.rx_errors, 1);
            netbuf_reset(ready, NETBUF_HEADROOM);
        }
        desc->status = 0;
        d->rx_idx = (uint16_t) ((idx + 1) % RX_DESC_COUNT);
        barrier();
        wr32(d, E1000_RDT, idx);            // the descriptor is the card's again
        n++;
        if(repl) {
            ready->len = len;
            netdev_rx(dev, ready);
        }
    }
    return n;
}

static void e1000_irq(struct regs *r) {
    for(int i = 0; i < ncards; i++) {
        e1000_dev_t *d = cards[i];
        if(d->vector != r->int_no)
            continue;
        if(rd32(d, E1000_ICR)) {            // reading acknowledges it
            d->irqs++;
            netdev_schedule(&d->dev);
        }
    }
}

static const netdev_ops_t e1000_ops = {
    .xmit = e1000_xmit,
    .poll = e1000_poll,
};

/* ------------------------------------------------------------------------- */
/* Setup                                                                     */
/* ------------------------------------------------------------------------- */

static void *dma_page(e1000_dev_t *d,uint64_t *bus) {
    return pci_dma_alloc(d->pci,PAGE_SIZE,~0ULL,bus);
}
static int alloc_packet_dma(e1000_dev_t *d) {
    if(!d->pci->dma_domain) return 0;
    d->rx_dma=pci_dma_alloc(d->pci,RX_DESC_COUNT*PAGE_SIZE,~0ULL,&d->rx_dma_bus);
    d->tx_dma=pci_dma_alloc(d->pci,TX_DESC_COUNT*PAGE_SIZE,~0ULL,&d->tx_dma_bus);
    return d->rx_dma && d->tx_dma ? 0 : -1;
}
static void free_rings(e1000_dev_t *d) {
    for(int i = 0; i < RX_DESC_COUNT; i++)
        netbuf_free(d->rx_bufs[i]);
    if(d->rx_descs_phys)
        (void)pci_dma_free(d->pci,(void *)d->rx_descs,PAGE_SIZE,d->rx_descs_phys);
    if(d->tx_descs_phys)
        (void)pci_dma_free(d->pci,(void *)d->tx_descs,PAGE_SIZE,d->tx_descs_phys);
    if(d->rx_dma) (void)pci_dma_free(d->pci,d->rx_dma,RX_DESC_COUNT*PAGE_SIZE,d->rx_dma_bus);
    if(d->tx_dma) (void)pci_dma_free(d->pci,d->tx_dma,TX_DESC_COUNT*PAGE_SIZE,d->tx_dma_bus);
}

static int init_rx_ring(e1000_dev_t *d) {
    d->rx_descs = (volatile e1000_rx_desc_t *) dma_page(d,&d->rx_descs_phys);
    if(d->rx_descs == NULL)
        return -1;
    for(int i = 0; i < RX_DESC_COUNT; i++) {
        if(d->rx_dma) { d->rx_descs[i].addr=d->rx_dma_bus+(uint64_t)i*PAGE_SIZE; continue; }
        netbuf_t *nb = netbuf_alloc(RX_BUF_SIZE, NETBUF_HEADROOM);
        if(nb == NULL)
            return -1;
        d->rx_bufs[i] = nb;
        d->rx_descs[i].addr = netbuf_data_phys(nb);
    }
    for(int i = 0; i < MTA_ENTRIES; i++)
        wr32(d, E1000_MTA_BASE + (uint32_t) i * 4U, 0);
    wr32(d, E1000_RDBAL, (uint32_t) d->rx_descs_phys);
    wr32(d, E1000_RDBAH, (uint32_t) (d->rx_descs_phys >> 32));
    wr32(d, E1000_RDLEN, sizeof(e1000_rx_desc_t) * RX_DESC_COUNT);
    wr32(d, E1000_RDH, 0);
    wr32(d, E1000_RDT, RX_DESC_COUNT - 1);
    d->rx_idx = 0;
    wr32(d, E1000_RCTL, E1000_RCTL_EN | E1000_RCTL_BAM | E1000_RCTL_BSIZE_2048 | E1000_RCTL_SECRC);
    return 0;
}

static int init_tx_ring(e1000_dev_t *d) {
    d->tx_descs = (volatile e1000_tx_desc_t *) dma_page(d,&d->tx_descs_phys);
    if(d->tx_descs == NULL)
        return -1;
    wr32(d, E1000_TDBAL, (uint32_t) d->tx_descs_phys);
    wr32(d, E1000_TDBAH, (uint32_t) (d->tx_descs_phys >> 32));
    wr32(d, E1000_TDLEN, sizeof(e1000_tx_desc_t) * TX_DESC_COUNT);
    wr32(d, E1000_TDH, 0);
    wr32(d, E1000_TDT, 0);
    d->tx_idx = 0;
    d->tx_clean = 0;
    // Inter packet gap: the values of the 8254x manual for copper
    wr32(d, E1000_TIPG, 10 | (8 << 10) | (6 << 20));
    wr32(d, E1000_TCTL, E1000_TCTL_EN | E1000_TCTL_PSP | (15U << E1000_TCTL_CT_SHIFT) |
                        (64U << E1000_TCTL_COLD_SHIFT));
    return 0;
}

static int e1000_probe(pci_dev_t *dev, const pci_id_t *id) {
    (void) id;
    if(ncards >= E1000_MAX_CARDS) {
        printk("e1000: %02x:%02x.%x not used (%d cards at most)\n", dev->bus, dev->dev, dev->func,
               E1000_MAX_CARDS);
        return -1;
    }
    pci_bar_t *bar = &dev->bar[0];
    if((bar->type != PCI_BAR_MEM32 && bar->type != PCI_BAR_MEM64) || bar->addr == 0 || bar->size == 0)
        return -1;

    // Memory space + bus master (DMA)
    uint16_t cmd = pci_config_read16(dev->segment, dev->bus, dev->dev, dev->func, 0x04);
    pci_config_write16(dev->segment, dev->bus, dev->dev, dev->func, 0x04, (cmd | (1U << 1)) & ~(1U << 2));

    void *mmio = vmm_map_mmio(bar->addr, bar->size, 0);
    if(mmio == NULL)
        return -1;
    e1000_dev_t *d = (e1000_dev_t *) kmalloc(sizeof(e1000_dev_t));
    if(d == NULL)
        return -1;
    memset(d, 0, sizeof(*d));
    d->pci = dev;
    d->mmio = (volatile uint8_t *) mmio;
    d->tx_lock = (spinlock_t) SPINLOCK_INIT("e1000 tx");

    // Reset: all interrupts masked before and after
    wr32(d, E1000_IMC, 0xFFFFFFFFU);
    wr32(d, E1000_CTRL, rd32(d, E1000_CTRL) | E1000_CTRL_RST);
    udelay(1000);
    for(int i = 0; i < 100000 && (rd32(d, E1000_CTRL) & E1000_CTRL_RST); i++)
        udelay(10);
    wr32(d, E1000_IMC, 0xFFFFFFFFU);
    (void) rd32(d, E1000_ICR);

    if((rd32(d,E1000_CTRL)&E1000_CTRL_RST) || pci_dma_prepare(dev)) { kfree(d); return -1; }
    ether_setup(&d->dev);
    read_mac(d);
    uint32_t ctrl = rd32(d, E1000_CTRL);
    ctrl &= ~(E1000_CTRL_LRST | E1000_CTRL_ILOS | E1000_CTRL_VME | E1000_CTRL_PHY_RST);
    wr32(d, E1000_CTRL, ctrl | E1000_CTRL_SLU | E1000_CTRL_ASDE);

    if(alloc_packet_dma(d)<0 || init_rx_ring(d) < 0 || init_tx_ring(d) < 0) {
        printk(KERN_ERR "e1000: out of memory for the rings\n");
        wr32(d, E1000_RCTL, 0);
        wr32(d, E1000_TCTL, 0);
        free_rings(d);
        kfree(d);
        return -1;
    }

    if(pci_enable_busmaster(dev)) { free_rings(d); kfree(d); return -1; }
    d->dev.driver = "e1000";
    d->dev.ops = &e1000_ops;
    d->dev.priv = d;
    d->dev.carrier = link_up(d);

    // MSI; else the net thread polls (no INTx routing)
    uint8_t vec = irq_alloc_vector();
    if(vec && pci_enable_msi(dev, vec) == 0) {
        d->vector = vec;
        d->dev.irq_driven = 1;
    }
    cards[ncards] = d;
    __atomic_store_n(&ncards, ncards + 1, __ATOMIC_RELEASE);
    if(d->vector) {
        install_ir(vec, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &e1000_irq);
        irq_set_name(vec, "e1000");
        wr32(d, E1000_IMS, E1000_ICR_RXT0 | E1000_ICR_RXO | E1000_ICR_RXDMT0 | E1000_ICR_TXDW | E1000_ICR_LSC);
        (void) rd32(d, E1000_ICR);
    }
    // Registered down: the interface configuration (ip= or ifconfig) brings it up
    if(netdev_register(&d->dev, "eth%d") < 0) {
        printk(KERN_ERR "e1000: too many network devices\n");
        return -1;
    }
    printk("%s: e1000 %02x:%02x.%x [%04x:%04x], %02x:%02x:%02x:%02x:%02x:%02x, %s\n", d->dev.name,
           dev->bus, dev->dev, dev->func, dev->vendor, dev->device, d->dev.dev_addr[0], d->dev.dev_addr[1],
           d->dev.dev_addr[2], d->dev.dev_addr[3], d->dev.dev_addr[4], d->dev.dev_addr[5],
           d->vector ? "MSI" : "polled (no MSI)");
    return 0;
}

static void e1000_inspect(pci_dev_t *pci, props_t *p) {
    for(int i = 0; i < ncards; i++) {
        e1000_dev_t *d = cards[i];
        if(d->pci != pci)
            continue;
        prop_text(p, "interface", "%s", d->dev.name);
        prop_flag(p, "link", d->dev.carrier);
        prop_interrupts(p, "MSI", d->vector, d->irqs);
        prop_hex(p, "CTRL", rd32(d, E1000_CTRL));
        prop_hex(p, "STATUS", rd32(d, E1000_STATUS));
        prop_hex(p, "RCTL", rd32(d, E1000_RCTL));
        prop_hex(p, "TCTL", rd32(d, E1000_TCTL));
        prop_number(p, "receive head", rd32(d, E1000_RDH));
        prop_number(p, "receive tail", rd32(d, E1000_RDT));
        prop_number(p, "transmit head", rd32(d, E1000_TDH));
        prop_number(p, "transmit tail", rd32(d, E1000_TDT));
    }
}

static const pci_id_t e1000_ids[] = {
    PCI_DEVICE_ID(0x8086, 0x100E),      // 82540EM (QEMU e1000, VirtualBox)
    PCI_DEVICE_ID(0x8086, 0x100C),      // 82544GC (QEMU e1000-82544gc)
    PCI_DEVICE_ID(0x8086, 0x100F),      // 82545EM (QEMU e1000-82545em, VMware)
    PCI_DEVICE_ID(0x8086, 0x10D3),      // 82574L (QEMU e1000e)
    PCI_ID_END
};

static pci_driver_t e1000_driver = {
    .name = "e1000",
    .ids = e1000_ids,
    .probe = e1000_probe,
    .inspect = e1000_inspect,
};

void e1000_init() {
    pci_register_driver(&e1000_driver);
}
