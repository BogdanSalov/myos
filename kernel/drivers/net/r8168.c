/*
 * Realtek RTL8111/RTL8168 gigabit Ethernet (PCI 10ec:8168): the PCI Express
 * chips of most desktop boards and laptops. Same shape as e1000.c: rings of
 * 64 receive and 64 transmit descriptors, one netbuf per descriptor, a
 * netdev_t "eth%d" per card.
 *
 * The register values and the start-up sequence follow Linux's r8169 driver
 * (drivers/net/ethernet/realtek/r8169_main.c), which is the only real
 * documentation of these chips. The chip generation comes from the XID bits
 * of TxConfig; the version numbers below are Linux's RTL_GIGA_MAC_VER_*, so
 * that the code can be compared with r8169 line by line. Fully set up is the
 * 8168H (version 46, PCI revision 0x15, the usual chip of Ryzen laptops);
 * 8168G gets its generation's start-up, older 8168 chips only the generic part.
 * Not done: PHY firmware patches and PHY tuning values (r8169_phy_config.c),
 * jumbo frames, checksum offload, DASH (out of band management) handshakes.
 *
 * Interrupts: MSI. Like Linux, the handler masks the chip's interrupts,
 * acknowledges them and schedules the net thread; poll unmasks them once the
 * rings are drained, and a status bit still set then raises a new MSI.
 * Without MSI the net thread polls the card. A net timer schedules every
 * card once a second anyway (lost interrupt, link state).
 *
 * Receive ring: only the net thread touches it (r8168_poll), no lock.
 * Transmit ring: any thread may send, under tx_lock.
 */
#include <types.h>
#include <drivers/net/r8168.h>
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

// Registers (offsets in the MMIO BAR)
#define R_MAC0              0x00
#define R_MAC4              0x04
#define R_MAR0              0x08        // multicast filter, 8 bytes
#define R_TX_DESC_LO        0x20        // normal priority transmit ring
#define R_TX_DESC_HI        0x24
#define R_CHIP_CMD          0x37        // 8 bit
#define R_TX_POLL           0x38        // 8 bit
#define R_INTR_MASK         0x3C        // 16 bit
#define R_INTR_STATUS       0x3E        // 16 bit, write 1 to clear
#define R_TX_CONFIG         0x40
#define R_RX_CONFIG         0x44
#define R_CFG9346           0x50        // config register lock
#define R_CONFIG2           0x53
#define R_CONFIG3           0x54
#define R_CONFIG5           0x56
#define R_PHYAR             0x60        // PHY access, chips before 8168G
#define R_PHY_STATUS        0x6C        // 8 bit
#define R_ERIDR             0x70        // extended registers (ERI)
#define R_ERIAR             0x74
#define R_EPHYAR            0x80        // PCIe PHY
#define R_OCPDR             0xB0        // MAC OCP registers (8168G+)
#define R_GPHY_OCP          0xB8        // PHY OCP registers (8168G+)
#define R_DLLPR             0xD0
#define R_MCU               0xD3
#define R_RX_MAX_SIZE       0xDA        // 16 bit
#define R_CPLUS_CMD         0xE0        // 16 bit
#define R_INTR_MITIGATE     0xE2        // 16 bit
#define R_RX_DESC_LO        0xE4
#define R_RX_DESC_HI        0xE8
#define R_MAX_TX_PACKET     0xEC        // 8 bit, units of 128 bytes
#define R_MISC              0xF0        // 8168E and later
#define R_MISC_1            0xF2

#define CMD_RESET           0x10
#define CMD_RX_EN           0x08
#define CMD_TX_EN           0x04
#define TXPOLL_NPQ          0x40        // the normal priority queue has work

#define INT_RX_OK           0x0001
#define INT_RX_ERR          0x0002
#define INT_TX_OK           0x0004
#define INT_TX_ERR          0x0008
#define INT_LINK_CHG        0x0020
#define INT_MASK            (INT_RX_OK | INT_RX_ERR | INT_TX_OK | INT_TX_ERR | INT_LINK_CHG)

#define TXCFG_AUTO_FIFO     (1U << 7)
#define TXCFG_EMPTY         (1U << 11)
#define TXCFG_DMA_UNLIMITED (7U << 8)
#define TXCFG_IFG_NORMAL    (3U << 24)

#define RXCFG_128_INT_EN    (1U << 15)
#define RXCFG_MULTI_EN      (1U << 14)
#define RXCFG_FIFO_NONE     (7U << 13)
#define RXCFG_EARLY_OFF     (1U << 11)
#define RXCFG_DMA_UNLIMITED (7U << 8)
#define RXCFG_ACCEPT_MASK   0x3FU
#define RX_ACCEPT_BCAST     0x08
#define RX_ACCEPT_MCAST     0x04
#define RX_ACCEPT_MYPHYS    0x02

#define CFG9346_UNLOCK      0xC0
#define CFG9346_LOCK        0x00
#define CONFIG2_CLKREQ_EN   (1U << 7)
#define CONFIG3_RDY_TO_L23  (1U << 1)
#define CONFIG5_ASPM_EN     (1U << 0)

#define PHYS_1000F          0x10
#define PHYS_100            0x08
#define PHYS_10             0x04
#define PHYS_LINK           0x02
#define PHYS_FULL_DUP       0x01

#define CPCMD_KEEP          ((1U << 13) | 3U)  // Normal_mode | INTT; no VLAN or checksum offload
#define DLLPR_PFM_EN        (1U << 6)
#define DLLPR_TX_10M_PS_EN  (1U << 7)
#define MISC_1_PFM_D3COLD   (1U << 6)
#define MISC_RXDV_GATED     (1U << 19)
#define MCU_NOW_IS_OOB      (1U << 7)
#define MCU_TX_EMPTY        (1U << 5)
#define MCU_RX_EMPTY        (1U << 4)
#define MCU_LINK_LIST_RDY   (1U << 1)

#define ACCESS_FLAG         0x80000000U // ERIAR/EPHYAR/PHYAR/OCP: busy or done
#define ERIAR_MASK_0001     (0x1U << 12)
#define ERIAR_MASK_0011     (0x3U << 12)
#define ERIAR_MASK_1111     (0xFU << 12)

#define MAX_TX_PACKET_EARLY 0x27        // EarlySize (8168E-VL and later)
#define MAX_TX_PACKET_MAX   (8064 >> 7)

// Descriptors (16 bytes; rings 256 byte aligned)
#define DESC_OWN            (1U << 31)  // the card's
#define DESC_EOR            (1U << 30)  // last of the ring
#define DESC_FS             (1U << 29)  // first segment of a frame
#define DESC_LS             (1U << 28)  // last segment
#define RXD_RWT             (1U << 22)
#define RXD_RES             (1U << 21)  // error summary
#define RXD_RUNT            (1U << 20)
#define RXD_CRC             (1U << 19)
#define RXD_LEN_MASK        0x3FFFU

// Clause 22 PHY registers
#define MII_BMCR            0x00
#define MII_ADVERTISE       0x04
#define MII_CTRL1000        0x09
#define BMCR_ANRESTART      (1U << 9)
#define BMCR_ISOLATE        (1U << 10)
#define BMCR_PDOWN          (1U << 11)
#define BMCR_ANENABLE       (1U << 12)
#define ADV_1000FULL        (1U << 9)
#define OCP_STD_PHY_BASE    0xA400

#define RX_DESC_COUNT       64
#define TX_DESC_COUNT       64
#define RX_BUF_SIZE         NETBUF_RX_SIZE
#define ETH_FRAME_MAX       1514        // without the FCS (the card adds it)
#define ETH_FRAME_MIN       60
#define ETH_FCS_LEN         4
#define R8168_MAX_CARDS     4
#define WATCHDOG_NS         1000000000ULL

typedef struct __attribute__((packed)) {
    uint32_t opts1;             // DESC_* | length (rx: buffer size, then frame size)
    uint32_t opts2;             // VLAN, checksum: unused
    uint64_t addr;
} r8168_desc_t;

typedef struct {
    pci_dev_t *pci;
    volatile uint8_t *mmio;
    netdev_t dev;
    int ver;                    // Linux RTL_GIGA_MAC_VER_*
    const char *chip;
    uint32_t xid;
    uint8_t vector;             // 0: polled
    uint64_t irqs;
    int link;                   // last PHY status shown (0: down)
    uint64_t last_poll;

    volatile r8168_desc_t *rx_descs;
    uint64_t rx_descs_phys;
    netbuf_t *rx_bufs[RX_DESC_COUNT];
    uint8_t *rx_dma,*tx_dma;
    uint64_t rx_dma_bus,tx_dma_bus;
    uint16_t rx_idx;            // next descriptor the card fills

    spinlock_t tx_lock;
    volatile r8168_desc_t *tx_descs;
    uint64_t tx_descs_phys;
    netbuf_t *tx_bufs[TX_DESC_COUNT];
    uint16_t tx_idx;            // next free descriptor
    uint16_t tx_clean;          // oldest descriptor not reclaimed yet
} r8168_dev_t;

static r8168_dev_t *cards[R8168_MAX_CARDS];
static int ncards;

#define barrier() asm volatile("" ::: "memory")

static inline uint8_t rd8(r8168_dev_t *d, uint32_t off) {
    return *(volatile uint8_t *) (d->mmio + off);
}

static inline uint16_t rd16(r8168_dev_t *d, uint32_t off) {
    return *(volatile uint16_t *) (d->mmio + off);
}

static inline uint32_t rd32(r8168_dev_t *d, uint32_t off) {
    return *(volatile uint32_t *) (d->mmio + off);
}

static inline void wr8(r8168_dev_t *d, uint32_t off, uint8_t val) {
    *(volatile uint8_t *) (d->mmio + off) = val;
}

static inline void wr16(r8168_dev_t *d, uint32_t off, uint16_t val) {
    *(volatile uint16_t *) (d->mmio + off) = val;
}

static inline void wr32(r8168_dev_t *d, uint32_t off, uint32_t val) {
    *(volatile uint32_t *) (d->mmio + off) = val;
}

static inline void mod8(r8168_dev_t *d, uint32_t off, uint8_t clear, uint8_t set) {
    wr8(d, off, (uint8_t) ((rd8(d, off) & ~clear) | set));
}

/*
 * Waits until (register & bits) is set (high) or clear: tries times, us
 * microseconds apart. 0, or -1 on time out (logged: the photo of the screen
 * is the only debugger on a real laptop)
 */
static int wait32(r8168_dev_t *d, uint32_t off, uint32_t bits, int high, int tries, int us, const char *what) {
    for(int i = 0; i < tries; i++) {
        if(((rd32(d, off) & bits) != 0) == high)
            return 0;
        udelay((uint64_t) us);
    }
    printk(KERN_WARNING "r8168: timeout waiting for %s\n", what);
    return -1;
}

static int wait8(r8168_dev_t *d, uint32_t off, uint8_t bits, uint8_t want, int tries, int us, const char *what) {
    for(int i = 0; i < tries; i++) {
        if((rd8(d, off) & bits) == want)
            return 0;
        udelay((uint64_t) us);
    }
    printk(KERN_WARNING "r8168: timeout waiting for %s\n", what);
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Indirect registers: ERI, MAC OCP, PCIe PHY, PHY                           */
/* ------------------------------------------------------------------------- */

static void eri_write(r8168_dev_t *d, uint32_t addr, uint32_t mask, uint32_t val) {
    wr32(d, R_ERIDR, val);
    wr32(d, R_ERIAR, ACCESS_FLAG | mask | addr);
    wait32(d, R_ERIAR, ACCESS_FLAG, 0, 100, 100, "ERI write");
}

static uint32_t eri_read(r8168_dev_t *d, uint32_t addr) {
    wr32(d, R_ERIAR, ERIAR_MASK_1111 | addr);
    if(wait32(d, R_ERIAR, ACCESS_FLAG, 1, 100, 100, "ERI read") < 0)
        return 0xFFFFFFFFU;
    return rd32(d, R_ERIDR);
}

static void eri_modify(r8168_dev_t *d, uint32_t addr, uint32_t clear, uint32_t set) {
    uint32_t v = eri_read(d, addr);
    eri_write(d, addr, ERIAR_MASK_1111, (v & ~clear) | set);
}

static void mac_ocp_write(r8168_dev_t *d, uint32_t reg, uint16_t val) {
    wr32(d, R_OCPDR, ACCESS_FLAG | (reg << 15) | val);
}

static uint16_t mac_ocp_read(r8168_dev_t *d, uint32_t reg) {
    wr32(d, R_OCPDR, reg << 15);
    return (uint16_t) rd32(d, R_OCPDR);
}

static void mac_ocp_modify(r8168_dev_t *d, uint32_t reg, uint16_t clear, uint16_t set) {
    mac_ocp_write(d, reg, (uint16_t) ((mac_ocp_read(d, reg) & ~clear) | set));
}

static void ephy_write(r8168_dev_t *d, uint32_t reg, uint16_t val) {
    wr32(d, R_EPHYAR, ACCESS_FLAG | val | ((reg & 0x1F) << 16));
    wait32(d, R_EPHYAR, ACCESS_FLAG, 0, 100, 10, "EPHY write");
    udelay(10);
}

static uint16_t ephy_read(r8168_dev_t *d, uint32_t reg) {
    wr32(d, R_EPHYAR, (reg & 0x1F) << 16);
    if(wait32(d, R_EPHYAR, ACCESS_FLAG, 1, 100, 10, "EPHY read") < 0)
        return 0xFFFF;
    return (uint16_t) rd32(d, R_EPHYAR);
}

// The PHY of 8168G and later is reached through OCP addresses
static void phy_ocp_write(r8168_dev_t *d, uint32_t reg, uint16_t val) {
    wr32(d, R_GPHY_OCP, ACCESS_FLAG | (reg << 15) | val);
    wait32(d, R_GPHY_OCP, ACCESS_FLAG, 0, 10, 25, "PHY OCP write");
}

static int phy_ocp_read(r8168_dev_t *d, uint32_t reg) {
    wr32(d, R_GPHY_OCP, reg << 15);
    if(wait32(d, R_GPHY_OCP, ACCESS_FLAG, 1, 10, 25, "PHY OCP read") < 0)
        return -1;
    return (int) (rd32(d, R_GPHY_OCP) & 0xFFFF);
}

// Standard (clause 22) PHY register of page 0
static void mdio_write(r8168_dev_t *d, int reg, uint16_t val) {
    if(d->ver >= 40) {
        phy_ocp_write(d, OCP_STD_PHY_BASE + (uint32_t) reg * 2, val);
        return;
    }
    wr32(d, R_PHYAR, ACCESS_FLAG | ((uint32_t) (reg & 0x1F) << 16) | val);
    wait32(d, R_PHYAR, ACCESS_FLAG, 0, 20, 25, "PHY write");
    udelay(20);
}

static int mdio_read(r8168_dev_t *d, int reg) {
    if(d->ver >= 40)
        return phy_ocp_read(d, OCP_STD_PHY_BASE + (uint32_t) reg * 2);
    wr32(d, R_PHYAR, (uint32_t) (reg & 0x1F) << 16);
    int ok = wait32(d, R_PHYAR, ACCESS_FLAG, 1, 20, 25, "PHY read") == 0;
    int v = ok ? (int) (rd32(d, R_PHYAR) & 0xFFFF) : -1;
    udelay(20);
    return v;
}

/* ------------------------------------------------------------------------- */
/* Chip identification                                                       */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint32_t mask, val;
    int ver;
    const char *name;
} chip_info_t;

// The 8168 part of Linux's rtl_chip_infos[] (XID = TxConfig bits 31..20 & 0xfcf);
// first match wins. 8101 (100 Mbit), 8125 (2.5 Gbit) and 8169 (PCI) are other drivers
static const chip_info_t chips[] = {
    {0x7cf, 0x54b, 52, "RTL8168fp/RTL8117"},
    {0x7cf, 0x54a, 52, "RTL8168fp/RTL8117"},
    {0x7cf, 0x502, 51, "RTL8168ep/8111ep"},
    {0x7cf, 0x541, 46, "RTL8168h/8111h"},
    {0x7cf, 0x6c0, 46, "RTL8168M"},
    {0x7cf, 0x5c8, 44, "RTL8411b"},
    {0x7cf, 0x509, 42, "RTL8168gu/8111gu"},
    {0x7cf, 0x4c0, 40, "RTL8168g/8111g"},
    {0x7c8, 0x488, 38, "RTL8411"},
    {0x7cf, 0x481, 36, "RTL8168f/8111f"},
    {0x7cf, 0x480, 35, "RTL8168f/8111f"},
    {0x7c8, 0x2c8, 34, "RTL8168evl/8111evl"},
    {0x7cf, 0x2c1, 32, "RTL8168e/8111e"},
    {0x7c8, 0x2c0, 33, "RTL8168e/8111e"},
    {0x7cf, 0x281, 25, "RTL8168d/8111d"},
    {0x7c8, 0x280, 26, "RTL8168d/8111d"},
    {0x7cf, 0x28a, 28, "RTL8168dp/8111dp"},
    {0x7cf, 0x28b, 31, "RTL8168dp/8111dp"},
    {0x7cf, 0x3c9, 23, "RTL8168cp/8111cp"},
    {0x7cf, 0x3c8, 18, "RTL8168cp/8111cp"},
    {0x7c8, 0x3c8, 24, "RTL8168cp/8111cp"},
    {0x7cf, 0x3c0, 19, "RTL8168c/8111c"},
    {0x7cf, 0x3c2, 20, "RTL8168c/8111c"},
    {0x7cf, 0x3c3, 21, "RTL8168c/8111c"},
    {0x7c8, 0x3c0, 22, "RTL8168c/8111c"},
    {0x7c8, 0x380, 17, "RTL8168b/8111b"},
};

#define NCHIPS ((int) (sizeof(chips) / sizeof(chips[0])))

// 8168E-VL and later (Linux rtl_is_8168evl_up)
static int is_evl_up(r8168_dev_t *d) {
    return d->ver >= 34 && d->ver <= 52;
}

/* ------------------------------------------------------------------------- */
/* MAC address                                                               */
/* ------------------------------------------------------------------------- */

static int valid_mac(const uint8_t *m) {
    int zero = 1;
    for(int i = 0; i < ETH_ALEN; i++)
        if(m[i])
            zero = 0;
    return !zero && !(m[0] & 1);       // not 0, not multicast/broadcast
}

/**
 * The factory address: 8168E-VL and later keep it in ERI 0xe0 (the MAC0
 * register may have been changed by the firmware or a previous OS), older
 * chips load it into MAC0 at reset. None valid: a random local address.
 * Written back to MAC0/MAC4 (the unicast filter)
 */
static void init_mac(r8168_dev_t *d) {
    uint8_t *mac = d->dev.dev_addr;
    memset(mac, 0, ETH_ALEN);
    if(is_evl_up(d) && d->ver != 34) {
        uint32_t lo = eri_read(d, 0xE0);
        uint32_t hi = eri_read(d, 0xE4);
        for(int i = 0; i < 4; i++)
            mac[i] = (uint8_t) (lo >> (8 * i));
        mac[4] = (uint8_t) hi;
        mac[5] = (uint8_t) (hi >> 8);
    }
    if(!valid_mac(mac))
        for(int i = 0; i < ETH_ALEN; i++)
            mac[i] = rd8(d, R_MAC0 + (uint32_t) i);
    if(!valid_mac(mac)) {
        uint64_t r = clock_ns() * 0x9E3779B97F4A7C15ULL;
        for(int i = 0; i < ETH_ALEN; i++)
            mac[i] = (uint8_t) (r >> (8 * i));
        mac[0] = (uint8_t) ((mac[0] & 0xFE) | 0x02);     // unicast, locally administered
        printk(KERN_WARNING "r8168: no MAC address in the chip, using a random one\n");
    }
    wr8(d, R_CFG9346, CFG9346_UNLOCK);
    wr32(d, R_MAC4, mac[4] | ((uint32_t) mac[5] << 8));
    (void) rd8(d, R_CHIP_CMD);
    wr32(d, R_MAC0, mac[0] | ((uint32_t) mac[1] << 8) | ((uint32_t) mac[2] << 16) | ((uint32_t) mac[3] << 24));
    (void) rd8(d, R_CHIP_CMD);
    wr8(d, R_CFG9346, CFG9346_LOCK);
}

/* ------------------------------------------------------------------------- */
/* Link                                                                      */
/* ------------------------------------------------------------------------- */

static int link_up(r8168_dev_t *d) {
    return (rd8(d, R_PHY_STATUS) & PHYS_LINK) != 0;
}

static const char *speed_text(uint8_t st) {
    return (st & PHYS_1000F) ? "1000" : (st & PHYS_100) ? "100" : (st & PHYS_10) ? "10" : "?";
}

/**
 * The PHY: powered up (the firmware may have left it powered down when it
 * didn't use the network), gigabit advertised, autonegotiation (re)started.
 * A link the firmware already brought up is left alone: a restart costs
 * about 3 seconds of negotiation
 */
static void init_phy(r8168_dev_t *d) {
    int bmcr = mdio_read(d, MII_BMCR);
    if(bmcr < 0) {
        printk(KERN_WARNING "r8168: the PHY doesn't answer\n");
        return;
    }
    int renegotiate = 0;
    if(d->ver == 46) {
        // Linux keeps EEE off on the 8168H (link drops): the internal PHY's
        // EEE advertisement is page 0xa5d register 0x10. A change only
        // counts after a new negotiation
        int eee = phy_ocp_read(d, 0xA5D0);
        if(eee > 0) {
            phy_ocp_write(d, 0xA5D0, 0);
            renegotiate = 1;
        }
    }
    int up = link_up(d);
    if(up && !renegotiate && (bmcr & BMCR_ANENABLE) && !(bmcr & (BMCR_PDOWN | BMCR_ISOLATE)))
        return;
    int c1000 = mdio_read(d, MII_CTRL1000);
    if(c1000 >= 0)
        mdio_write(d, MII_CTRL1000, (uint16_t) (c1000 | ADV_1000FULL));
    bmcr &= ~(BMCR_PDOWN | BMCR_ISOLATE);
    mdio_write(d, MII_BMCR, (uint16_t) (bmcr | BMCR_ANENABLE | BMCR_ANRESTART));
}

static void update_link(r8168_dev_t *d) {
    uint8_t st = rd8(d, R_PHY_STATUS);
    int up = (st & PHYS_LINK) != 0;
    int shown = up ? (int) st : 0;
    if(shown != d->link) {
        if(up)
            printk("%s: link up, %s Mbps %s duplex\n", d->dev.name, speed_text(st),
                   (st & PHYS_FULL_DUP) ? "full" : "half");
        else
            printk("%s: link down\n", d->dev.name);
        d->link = shown;
    }
    netdev_carrier(&d->dev, up);
}

/* ------------------------------------------------------------------------- */
/* Transmit                                                                  */
/* ------------------------------------------------------------------------- */

// Frees the buffers the card has sent, oldest first (tx_lock held)
static void reclaim_tx_locked(r8168_dev_t *d) {
    while(d->tx_clean != d->tx_idx) {
        uint16_t i = d->tx_clean;
        if(d->tx_descs[i].opts1 & DESC_OWN)
            break;
        barrier();
        netbuf_free(d->tx_bufs[i]);
        d->tx_bufs[i] = NULL;
        d->tx_clean = (uint16_t) ((i + 1) % TX_DESC_COUNT);
    }
}

static int r8168_xmit(netdev_t *dev, netbuf_t *nb) {
    r8168_dev_t *d = (r8168_dev_t *) dev->priv;
    if((d->pci->dma_domain && !iommu_domain_healthy(d->pci->dma_domain)) || nb->len == 0 || nb->len > ETH_FRAME_MAX) {
        netbuf_free(nb);
        return -1;
    }
    // Short frames padded with zeros here: several 8168 versions pad them
    // badly themselves (Linux rtl_test_hw_pad_bug)
    if(nb->len < ETH_FRAME_MIN) {
        size_t pad = ETH_FRAME_MIN - nb->len;
        if(netbuf_tailroom(nb) < pad) {
            netbuf_free(nb);
            return -1;
        }
        memset(netbuf_put(nb, pad), 0, pad);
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
    volatile r8168_desc_t *desc = &d->tx_descs[idx];
    d->tx_bufs[idx] = nb;
    if(d->tx_dma) {
        memcpy(d->tx_dma+(size_t)idx*PAGE_SIZE,nb->data,nb->len);
        desc->addr=d->tx_dma_bus+(uint64_t)idx*PAGE_SIZE;
    } else desc->addr = netbuf_data_phys(nb);
    desc->opts2 = 0;
    barrier();
    desc->opts1 = DESC_OWN | DESC_FS | DESC_LS | (idx == TX_DESC_COUNT - 1 ? DESC_EOR : 0) | (uint32_t) nb->len;
    d->tx_idx = next;
    barrier();
    wr8(d, R_TX_POLL, TXPOLL_NPQ);
    spin_unlock_irqrestore(&d->tx_lock, f);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Receive (net thread)                                                      */
/* ------------------------------------------------------------------------- */

// Gives the descriptor back to the card with its buffer
static void rx_give(r8168_dev_t *d, uint16_t idx) {
    volatile r8168_desc_t *desc = &d->rx_descs[idx];
    desc->addr=d->rx_dma?d->rx_dma_bus+(uint64_t)idx*PAGE_SIZE:netbuf_data_phys(d->rx_bufs[idx]);
    desc->opts2 = 0;
    barrier();
    desc->opts1 = DESC_OWN | (idx == RX_DESC_COUNT - 1 ? DESC_EOR : 0) | RX_BUF_SIZE;
}

static int r8168_poll(netdev_t *dev, int budget) {
    r8168_dev_t *d = (r8168_dev_t *) dev->priv;
    if(d->pci->dma_domain && !iommu_domain_healthy(d->pci->dma_domain)) return 0;
    d->last_poll = clock_ns();

    uint64_t f = spin_lock_irqsave(&d->tx_lock);
    reclaim_tx_locked(d);
    spin_unlock_irqrestore(&d->tx_lock, f);

    update_link(d);

    int n = 0;
    while(n < budget) {
        uint16_t idx = d->rx_idx;
        uint32_t status = d->rx_descs[idx].opts1;
        if(status & DESC_OWN)
            break;
        barrier();
        netbuf_t *ready = d->rx_bufs[idx];
        uint32_t len = status & RXD_LEN_MASK;
        // Errors, frames longer than one buffer (not both FS and LS) and
        // frames that can't be replaced by a new buffer are dropped
        int whole = (status & (DESC_FS | DESC_LS)) == (DESC_FS | DESC_LS);
        int good = whole && !(status & RXD_RES) && len >= ETH_HLEN + ETH_FCS_LEN && len <= RX_BUF_SIZE;
        netbuf_t *repl = good ? netbuf_alloc(RX_BUF_SIZE, NETBUF_HEADROOM) : NULL;
        if(d->rx_dma) {
            if(repl) {
                memcpy(repl->data,d->rx_dma+(size_t)idx*PAGE_SIZE,len-ETH_FCS_LEN);
                ready=repl;
            } else netdev_stat_add(good ? &dev->stats.rx_dropped : &dev->stats.rx_errors,1);
        } else if(repl) {
            d->rx_bufs[idx] = repl;
        } else {
            netdev_stat_add(good ? &dev->stats.rx_dropped : &dev->stats.rx_errors, 1);
            netbuf_reset(ready, NETBUF_HEADROOM);
        }
        rx_give(d, idx);
        d->rx_idx = (uint16_t) ((idx + 1) % RX_DESC_COUNT);
        n++;
        if(repl) {
            ready->len = len - ETH_FCS_LEN;
            netdev_rx(dev, ready);
        }
    }
    // Drained: interrupts back on (a status bit set meanwhile raises a new MSI)
    if(d->vector && n < budget)
        wr16(d, R_INTR_MASK, INT_MASK);
    return n;
}

static void r8168_irq(struct regs *r) {
    for(int i = 0; i < ncards; i++) {
        r8168_dev_t *d = cards[i];
        if(d->vector != r->int_no)
            continue;
        uint16_t st = rd16(d, R_INTR_STATUS);
        if(st == 0 || st == 0xFFFF)
            continue;
        wr16(d, R_INTR_MASK, 0);
        wr16(d, R_INTR_STATUS, st);
        d->irqs++;
        netdev_schedule(&d->dev);
    }
}

// Net thread timer: every card polled at least once a second
static void r8168_watchdog(uint64_t now) {
    for(int i = 0; i < ncards; i++) {
        r8168_dev_t *d = cards[i];
        if(d->vector && now - d->last_poll >= WATCHDOG_NS)
            netdev_schedule(&d->dev);
    }
}

static const netdev_ops_t r8168_ops = {
    .xmit = r8168_xmit,
    .poll = r8168_poll,
};

/* ------------------------------------------------------------------------- */
/* Setup                                                                     */
/* ------------------------------------------------------------------------- */

static void *dma_page(r8168_dev_t *d,uint64_t *bus) {
    return pci_dma_alloc(d->pci,PAGE_SIZE,~0ULL,bus);
}
static int alloc_packet_dma(r8168_dev_t *d) {
    if(!d->pci->dma_domain) return 0;
    d->rx_dma=pci_dma_alloc(d->pci,RX_DESC_COUNT*PAGE_SIZE,~0ULL,&d->rx_dma_bus);
    d->tx_dma=pci_dma_alloc(d->pci,TX_DESC_COUNT*PAGE_SIZE,~0ULL,&d->tx_dma_bus);
    return d->rx_dma && d->tx_dma ? 0 : -1;
}
static void free_rings(r8168_dev_t *d) {
    for(int i = 0; i < RX_DESC_COUNT; i++)
        netbuf_free(d->rx_bufs[i]);
    if(d->rx_descs_phys)
        (void)pci_dma_free(d->pci,(void *)d->rx_descs,PAGE_SIZE,d->rx_descs_phys);
    if(d->tx_descs_phys)
        (void)pci_dma_free(d->pci,(void *)d->tx_descs,PAGE_SIZE,d->tx_descs_phys);
    if(d->rx_dma) (void)pci_dma_free(d->pci,d->rx_dma,RX_DESC_COUNT*PAGE_SIZE,d->rx_dma_bus);
    if(d->tx_dma) (void)pci_dma_free(d->pci,d->tx_dma,TX_DESC_COUNT*PAGE_SIZE,d->tx_dma_bus);
}

static int alloc_rings(r8168_dev_t *d) {
    d->rx_descs = (volatile r8168_desc_t *) dma_page(d,&d->rx_descs_phys);
    d->tx_descs = (volatile r8168_desc_t *) dma_page(d,&d->tx_descs_phys);
    if(d->rx_descs == NULL || d->tx_descs == NULL)
        return -1;
    for(int i = 0; i < RX_DESC_COUNT; i++) {
        if(d->rx_dma) { rx_give(d,(uint16_t)i); continue; }
        d->rx_bufs[i] = netbuf_alloc(RX_BUF_SIZE, NETBUF_HEADROOM);
        if(d->rx_bufs[i] == NULL)
            return -1;
        rx_give(d, (uint16_t) i);
    }
    d->rx_idx = 0;
    d->tx_idx = 0;
    d->tx_clean = 0;
    return 0;
}

static void irq_mask_and_ack(r8168_dev_t *d) {
    wr16(d, R_INTR_MASK, 0);
    wr16(d, R_INTR_STATUS, 0xFFFF);
    (void) rd8(d, R_CHIP_CMD);
}

// RxConfig without the accept bits (Linux rtl_init_rxcfg)
static void init_rxcfg(r8168_dev_t *d) {
    uint32_t v;
    if(d->ver <= 17)
        v = RXCFG_FIFO_NONE | RXCFG_DMA_UNLIMITED;
    else if(d->ver <= 24 || (d->ver >= 34 && d->ver <= 36) || d->ver == 38)
        v = RXCFG_128_INT_EN | RXCFG_MULTI_EN | RXCFG_DMA_UNLIMITED;
    else if(d->ver >= 40)
        v = RXCFG_128_INT_EN | RXCFG_MULTI_EN | RXCFG_DMA_UNLIMITED | RXCFG_EARLY_OFF;
    else
        v = RXCFG_128_INT_EN | RXCFG_DMA_UNLIMITED;
    wr32(d, R_RX_CONFIG, v);
}

static void hw_reset(r8168_dev_t *d) {
    wr8(d, R_CHIP_CMD, CMD_RESET);
    wait8(d, R_CHIP_CMD, CMD_RESET, 0, 100, 100, "chip reset");
}

/**
 * 8168G and later (Linux rtl_hw_init_8168g): receive data from the PHY
 * gated off, the MAC taken from the out of band firmware (NOW_IS_OOB), its
 * link list / shared FIFO re-initialized. Without this the 8168G/H may
 * receive nothing
 */
static void hw_init_8168g(r8168_dev_t *d) {
    wr32(d, R_MISC, rd32(d, R_MISC) | MISC_RXDV_GATED);
    udelay(2000);
    wait32(d, R_TX_CONFIG, TXCFG_EMPTY, 1, 42, 100, "TX FIFO empty");
    wait8(d, R_MCU, MCU_TX_EMPTY | MCU_RX_EMPTY, MCU_TX_EMPTY | MCU_RX_EMPTY, 42, 100, "RX/TX FIFO empty");
    mod8(d, R_CHIP_CMD, CMD_TX_EN | CMD_RX_EN, 0);
    udelay(1000);
    mod8(d, R_MCU, MCU_NOW_IS_OOB, 0);
    mac_ocp_modify(d, 0xE8DE, 1U << 14, 0);
    wait8(d, R_MCU, MCU_LINK_LIST_RDY, MCU_LINK_LIST_RDY, 42, 100, "link list ready");
    mac_ocp_modify(d, 0xE8DE, 0, 1U << 15);
    wait8(d, R_MCU, MCU_LINK_LIST_RDY, MCU_LINK_LIST_RDY, 42, 100, "link list ready");
}

static void disable_rxdvgate(r8168_dev_t *d) {
    wr32(d, R_MISC, rd32(d, R_MISC) & ~MISC_RXDV_GATED);
}

static void set_fifo_and_pause(r8168_dev_t *d) {
    eri_write(d, 0xC8, ERIAR_MASK_1111, (0x08U << 16) | 0x02);
    eri_write(d, 0xE8, ERIAR_MASK_1111, (0x10U << 16) | 0x06);
    eri_write(d, 0xCC, ERIAR_MASK_0001, 0x38);
    eri_write(d, 0xD0, ERIAR_MASK_0001, 0x48);
}

static void reset_packet_filter(r8168_dev_t *d) {
    eri_modify(d, 0xDC, 1U << 0, 0);
    eri_modify(d, 0xDC, 0, 1U << 0);
}

// Linux rtl_hw_start_8168g (the part without PCIe PHY values)
static void hw_start_8168g(r8168_dev_t *d) {
    set_fifo_and_pause(d);
    reset_packet_filter(d);
    eri_write(d, 0x2F8, ERIAR_MASK_0011, 0x1D8F);
    disable_rxdvgate(d);
    eri_write(d, 0xC0, ERIAR_MASK_0011, 0);
    eri_write(d, 0xB8, ERIAR_MASK_0011, 0);
    eri_modify(d, 0x2FC, 0x06, 0x01);
    eri_modify(d, 0x1B0, 1U << 12, 0);
    mod8(d, R_CONFIG3, CONFIG3_RDY_TO_L23, 0);
}

// Linux rtl_hw_start_8168h_1
static void hw_start_8168h(r8168_dev_t *d) {
    static const struct {
        uint8_t reg;
        uint16_t clear, set;
    } ephy[] = {
        {0x1E, 0x0800, 0x0001},
        {0x1D, 0x0000, 0x0800},
        {0x05, 0xFFFF, 0x2089},
        {0x06, 0xFFFF, 0x5881},
        {0x04, 0xFFFF, 0x854A},
        {0x01, 0xFFFF, 0x068B},
    };
    for(size_t i = 0; i < sizeof(ephy) / sizeof(ephy[0]); i++)
        ephy_write(d, ephy[i].reg, (uint16_t) ((ephy_read(d, ephy[i].reg) & ~ephy[i].clear) | ephy[i].set));

    set_fifo_and_pause(d);
    reset_packet_filter(d);
    eri_modify(d, 0xDC, 0, 0x001C);
    eri_write(d, 0x5F0, ERIAR_MASK_0011, 0x4F87);
    disable_rxdvgate(d);
    eri_write(d, 0xC0, ERIAR_MASK_0011, 0);
    eri_write(d, 0xB8, ERIAR_MASK_0011, 0);
    mod8(d, R_DLLPR, DLLPR_PFM_EN, 0);
    mod8(d, R_MISC_1, MISC_1_PFM_D3COLD, 0);
    mod8(d, R_DLLPR, DLLPR_TX_10M_PS_EN, 0);
    eri_modify(d, 0x1B0, 1U << 12, 0);
    mod8(d, R_CONFIG3, CONFIG3_RDY_TO_L23, 0);

    // The PHY's saw counter calibrates the MAC's 1 ms timer (page 0xc42 reg 0x13)
    int saw = phy_ocp_read(d, 0xC426);
    if(saw > 0 && (saw & 0x3FFF) > 0)
        mac_ocp_modify(d, 0xD412, 0x0FFF, (uint16_t) ((16000000 / (saw & 0x3FFF)) & 0x0FFF));

    mac_ocp_modify(d, 0xE056, 0x00F0, 0x0000);
    mac_ocp_modify(d, 0xE052, 0x6000, 0x8008);
    mac_ocp_modify(d, 0xE0D6, 0x01FF, 0x017F);
    mac_ocp_modify(d, 0xD420, 0x0FFF, 0x047F);
    mac_ocp_write(d, 0xE63E, 0x0001);
    mac_ocp_write(d, 0xE63E, 0x0000);
    mac_ocp_write(d, 0xC094, 0x0000);
    mac_ocp_write(d, 0xC09E, 0x0000);
}

/**
 * PCIe power saving off: ASPM and clock request in the chip and in the
 * link control register. Linux keeps L1 off on these chips too (random
 * stalls of the card, even system hangs)
 */
static void disable_aspm(r8168_dev_t *d) {
    pci_dev_t *p = d->pci;
    uint16_t cap = pci_find_cap(p, 0x10);
    if(cap) {
        uint16_t lnkctl = pci_config_read16(p->segment, p->bus, p->dev, p->func, (uint16_t) (cap + 0x10));
        pci_config_write16(p->segment, p->bus, p->dev, p->func, (uint16_t) (cap + 0x10),
                           (uint16_t) (lnkctl & ~3U));
    }
    if(d->ver < 32)
        return;
    if(d->ver >= 46)
        mac_ocp_modify(d, 0xE092, 0x00FF, 0);
    mod8(d, R_CONFIG2, CONFIG2_CLKREQ_EN, 0);
    mod8(d, R_CONFIG5, CONFIG5_ASPM_EN, 0);
}

/**
 * Linux rtl_hw_start for an 8168: the rings must be filled. Leaves the
 * receiver and transmitter on, interrupts masked
 */
static void hw_start(r8168_dev_t *d) {
    pci_dev_t *p = d->pci;
    wr8(d, R_CFG9346, CFG9346_UNLOCK);
    disable_aspm(d);
    wr16(d, R_CPLUS_CMD, (uint16_t) (rd16(d, R_CPLUS_CMD) & CPCMD_KEEP));
    if(d->ver == 46)
        mac_ocp_write(d, 0xE048, 1500 + ETH_HLEN + 0x20);      // EEE TX idle timer

    wr8(d, R_MAX_TX_PACKET, is_evl_up(d) ? MAX_TX_PACKET_EARLY : MAX_TX_PACKET_MAX);
    if(d->ver >= 40 && p->ecam)
        pci_config_write8(p->segment, p->bus, p->dev, p->func, 0x070F, 0x27);    // ASPM entry latency
    if(d->ver == 46)
        hw_start_8168h(d);
    else if(d->ver >= 40)
        hw_start_8168g(d);
    else if(d->ver >= 34)
        disable_rxdvgate(d);
    wr16(d, R_INTR_MITIGATE, 0);
    if(d->ver >= 40)
        mac_ocp_modify(d, 0xC0AC, 0, 0x1F80);       // these events end ASPM L1

    wr16(d, R_RX_MAX_SIZE, RX_BUF_SIZE + 1);
    wr32(d, R_TX_DESC_HI, (uint32_t) (d->tx_descs_phys >> 32));
    wr32(d, R_TX_DESC_LO, (uint32_t) d->tx_descs_phys);
    wr32(d, R_RX_DESC_HI, (uint32_t) (d->rx_descs_phys >> 32));
    wr32(d, R_RX_DESC_LO, (uint32_t) d->rx_descs_phys);
    wr8(d, R_CFG9346, CFG9346_LOCK);
    (void) rd8(d, R_CHIP_CMD);

    wr8(d, R_CHIP_CMD, CMD_TX_EN | CMD_RX_EN);
    init_rxcfg(d);
    wr32(d, R_TX_CONFIG, TXCFG_DMA_UNLIMITED | TXCFG_IFG_NORMAL | (is_evl_up(d) ? TXCFG_AUTO_FIFO : 0));
    // Own address and broadcast; no multicast (nothing above uses it)
    wr32(d, R_MAR0 + 4, 0);
    wr32(d, R_MAR0, 0);
    wr32(d, R_RX_CONFIG, (rd32(d, R_RX_CONFIG) & ~RXCFG_ACCEPT_MASK) | RX_ACCEPT_BCAST | RX_ACCEPT_MYPHYS);
}

/**
 * Configuration space: D0 (a firmware that didn't use the card may have put
 * it in D3hot; leaving D3hot may reset the BARs, so they are put back), then
 * memory decoding. Bus mastering is turned on only after the chip reset (the
 * firmware's own driver may have left the receiver running on its buffers)
 */
static void pci_wake(pci_dev_t *p) {
    uint16_t pm = pci_find_cap(p, 0x01);
    if(pm) {
        uint16_t csr = pci_config_read16(p->segment, p->bus, p->dev, p->func, (uint16_t) (pm + 4));
        if(csr & 3) {
            uint32_t bars[6];
            for(int i = 0; i < 6; i++)
                bars[i] = pci_config_read32(p->segment, p->bus, p->dev, p->func, (uint16_t) (0x10 + i * 4));
            pci_config_write16(p->segment, p->bus, p->dev, p->func, (uint16_t) (pm + 4), (uint16_t) (csr & ~3U));
            mdelay(10);
            for(int i = 0; i < 6; i++)
                pci_config_write32(p->segment, p->bus, p->dev, p->func, (uint16_t) (0x10 + i * 4), bars[i]);
            printk("r8168: %02x:%02x.%x woken from D%u\n", p->bus, p->dev, p->func, csr & 3U);
        }
    }
    uint16_t cmd = pci_config_read16(p->segment, p->bus, p->dev, p->func, 0x04);
    pci_config_write16(p->segment, p->bus, p->dev, p->func, 0x04, (cmd | (1U << 1)) & ~(1U << 2));
}

static int r8168_probe(pci_dev_t *dev, const pci_id_t *id) {
    (void) id;
    if(ncards >= R8168_MAX_CARDS) {
        printk("r8168: %02x:%02x.%x not used (%d cards at most)\n", dev->bus, dev->dev, dev->func,
               R8168_MAX_CARDS);
        return -1;
    }
    // The first memory BAR (BAR 2 on these chips; BAR 0 is I/O ports)
    pci_bar_t *bar = NULL;
    for(int i = 0; i < 6 && bar == NULL; i++)
        if((dev->bar[i].type == PCI_BAR_MEM32 || dev->bar[i].type == PCI_BAR_MEM64) && dev->bar[i].addr &&
           dev->bar[i].size)
            bar = &dev->bar[i];
    if(bar == NULL) {
        printk(KERN_ERR "r8168: %02x:%02x.%x has no memory BAR\n", dev->bus, dev->dev, dev->func);
        return -1;
    }
    pci_wake(dev);
    void *mmio = vmm_map_mmio(bar->addr, bar->size, 0);
    if(mmio == NULL)
        return -1;
    r8168_dev_t *d = (r8168_dev_t *) kmalloc(sizeof(r8168_dev_t));
    if(d == NULL)
        return -1;
    memset(d, 0, sizeof(*d));
    d->pci = dev;
    d->mmio = (volatile uint8_t *) mmio;
    d->tx_lock = (spinlock_t) SPINLOCK_INIT("r8168 tx");

    uint32_t txconfig = rd32(d, R_TX_CONFIG);
    if(txconfig == 0xFFFFFFFFU) {
        printk(KERN_ERR "r8168: %02x:%02x.%x doesn't answer (TxConfig reads all ones)\n", dev->bus, dev->dev,
               dev->func);
        kfree(d);
        return -1;
    }
    d->xid = (txconfig >> 20) & 0xFCF;
    for(int i = 0; i < NCHIPS && d->chip == NULL; i++)
        if((d->xid & chips[i].mask) == chips[i].val) {
            d->ver = chips[i].ver;
            d->chip = chips[i].name;
        }
    if(d->chip == NULL) {
        printk(KERN_ERR "r8168: %02x:%02x.%x: unknown chip, XID %03x (not an RTL8168?)\n", dev->bus, dev->dev,
               dev->func, (unsigned) d->xid);
        kfree(d);
        return -1;
    }

    // Quiet chip, out of the firmware's hands, reset (Linux rtl_init_one)
    init_rxcfg(d);
    irq_mask_and_ack(d);
    if(d->ver >= 40)
        hw_init_8168g(d);
    hw_reset(d);
    if((rd8(d,R_CHIP_CMD)&CMD_RESET) || pci_dma_prepare(dev)) { kfree(d); return -1; }
    ether_setup(&d->dev);
    init_mac(d);

    if(alloc_packet_dma(d)<0 || alloc_rings(d) < 0) {
        printk(KERN_ERR "r8168: out of memory for the rings\n");
        free_rings(d);
        kfree(d);
        return -1;
    }
    init_phy(d);
    if(pci_enable_busmaster(dev)) { free_rings(d); kfree(d); return -1; }
    hw_start(d);

    d->dev.driver = "r8168";
    d->dev.ops = &r8168_ops;
    d->dev.priv = d;

    // MSI; else the net thread polls (no INTx routing)
    uint8_t vec = irq_alloc_vector();
    if(vec && pci_enable_msi(dev, vec) == 0) {
        d->vector = vec;
        d->dev.irq_driven = 1;
    }
    if(ncards == 0)
        net_timer_register(r8168_watchdog);
    cards[ncards] = d;
    __atomic_store_n(&ncards, ncards + 1, __ATOMIC_RELEASE);
    if(d->vector) {
        install_ir(vec, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &r8168_irq);
        irq_set_name(vec, "r8168");
        wr16(d, R_INTR_STATUS, 0xFFFF);
        wr16(d, R_INTR_MASK, INT_MASK);
    }
    // Registered down: the interface configuration (ip=, netd, ifconfig) brings it up
    if(netdev_register(&d->dev, "eth%d") < 0) {
        printk(KERN_ERR "r8168: too many network devices\n");
        return -1;
    }
    uint8_t *m = d->dev.dev_addr;
    printk("%s: %s (XID %03x) %02x:%02x.%x rev %02x, %02x:%02x:%02x:%02x:%02x:%02x, %s\n", d->dev.name, d->chip,
           (unsigned) d->xid, dev->bus, dev->dev, dev->func, dev->revision, m[0], m[1], m[2], m[3], m[4], m[5],
           d->vector ? "MSI" : "polled (no MSI)");
    update_link(d);
    return 0;
}

static void r8168_inspect(pci_dev_t *pci, props_t *p) {
    for(int i = 0; i < ncards; i++) {
        r8168_dev_t *d = cards[i];
        if(d->pci != pci)
            continue;
        uint8_t st = rd8(d, R_PHY_STATUS);
        prop_text(p, "interface", "%s", d->dev.name);
        prop_text(p, "chip", "%s", d->chip);
        prop_hex(p, "XID", d->xid);
        prop_number(p, "version", (uint64_t) d->ver);
        prop_flag(p, "link", (st & PHYS_LINK) != 0);
        if(st & PHYS_LINK)
            prop_text(p, "speed", "%s Mbps %s duplex", speed_text(st), (st & PHYS_FULL_DUP) ? "full" : "half");
        prop_interrupts(p, "MSI", d->vector, d->irqs);
        prop_hex(p, "PHYstatus", st);
        prop_hex(p, "IntrMask", rd16(d, R_INTR_MASK));
        prop_hex(p, "IntrStatus", rd16(d, R_INTR_STATUS));
    }
}

static const pci_id_t r8168_ids[] = {
    PCI_DEVICE_ID(0x10EC, 0x8168),      // RTL8111/8168 B..H, EP, FP
    PCI_DEVICE_ID(0x10EC, 0x8161),      // RTL8111/8168 sold under another device id
    PCI_DEVICE_ID(0x1186, 0x4300),      // D-Link DGE-528T rev B (8168 inside; rev A is an 8169: refused by XID)
    PCI_ID_END
};

static pci_driver_t r8168_driver = {
    .name = "r8168",
    .ids = r8168_ids,
    .probe = r8168_probe,
    .inspect = r8168_inspect,
};

void r8168_init() {
    pci_register_driver(&r8168_driver);
}
