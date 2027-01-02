/*
 * AHCI: SATA disks (PCI class 01.06.01)
 *
 *  - the controller is taken from the firmware (BIOS/OS handoff) and put in AHCI
 *    mode; commands run one at a time in command slot 0. With the APIC the
 *    controller interrupts with MSI and the process waits (wait queue) without
 *    using the CPU; without MSI the commands are polled
 *  - every port with a SATA disk (signature 0x101) gets a command list, a FIS
 *    receive area and a command table in one 4KB page
 *  - the controller reads and writes the caller's memory directly. Only what it can't
 *    reach (above 4GB for some, or outside the direct map) goes through a 64KB buffer
 *  - IDENTIFY DEVICE gives the model and the size; sectors are read and written
 *    with READ/WRITE DMA EXT (LBA48), and FLUSH CACHE EXT when the block layer asks
 *  - the disks are sda, sdb... (/sda in the filesystem)
 */

#include <kmsg.h>
#include <proc/props.h>
#include <proc/spinlock.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/timer.h>
#include <mm/memory.h>
#include <drivers/device.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <drivers/pci.h>
#include <drivers/iommu.h>
#include <drivers/dma_mem.h>
#include <drivers/ahci.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/gdt.h>
#include <proc/waitq.h>
#include <proc/mutex.h>

#define MAX_DISKS   12

// HBA registers
#define HBA_CAP     0x00
#define HBA_GHC     0x04
#define HBA_IS      0x08
#define HBA_PI      0x0C
#define HBA_VS      0x10
#define HBA_CAP2    0x24
#define HBA_BOHC    0x28

#define GHC_AE      (1u << 31)      // AHCI enable
#define GHC_IE      (1u << 1)       // interrupt enable

// Port registers (port i at 0x100 + i * 0x80)
#define PX_CLB      0x00
#define PX_CLBU     0x04
#define PX_FB       0x08
#define PX_FBU      0x0C
#define PX_IS       0x10
#define PX_IE       0x14
#define PX_CMD      0x18
#define PX_TFD      0x20
#define PX_SIG      0x24
#define PX_SSTS     0x28
#define PX_SCTL     0x2C
#define PX_SERR     0x30
#define PX_CI       0x38

#define CMD_ST      (1u << 0)       // start
#define CMD_SUD     (1u << 1)       // spin up
#define CMD_POD     (1u << 2)       // power on
#define CMD_FRE     (1u << 4)       // FIS receive enable
#define CMD_FR      (1u << 14)      // FIS receive running
#define CMD_CR      (1u << 15)      // command list running

#define TFD_ERR     0x01
#define TFD_DRQ     0x08
#define TFD_BSY     0x80
#define IS_TFES     (1u << 30)      // task file error
// Port interrupts: FIS received (D2H register, PIO setup, DMA setup, set device bits),
// descriptor processed, interface and host bus errors, task file error
#define PORT_IE     ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 5) | \
                     (1u << 27) | (1u << 28) | (1u << 29) | (1u << 30))

#define SIG_SATA    0x00000101
#define SIG_ATAPI   0xEB140101

// ATA commands
#define ATA_IDENTIFY        0xEC
#define ATA_READ_DMA_EXT    0x25
#define ATA_WRITE_DMA_EXT   0x35
#define ATA_FLUSH_EXT       0xEA

typedef struct {
    uint16_t flags;         // bits 0-4: FIS length in dwords, bit 6: write
    uint16_t prdtl;         // entries of the PRD table
    uint32_t prdbc;         // bytes transferred
    uint32_t ctba;          // command table address
    uint32_t ctbau;
    uint32_t reserved[4];
} __attribute__((packed)) cmd_header_t;

typedef struct {
    uint32_t dba;           // data address
    uint32_t dbau;
    uint32_t reserved;
    uint32_t dbc;           // bytes - 1 (bit 31: interrupt)
} __attribute__((packed)) prd_t;

typedef struct {
    uint8_t cfis[64];       // command FIS
    uint8_t acmd[16];
    uint8_t reserved[48];
    prd_t prdt[8];
} __attribute__((packed)) cmd_table_t;

typedef struct {
    pci_dev_t *pci;
    volatile uint8_t *hba;  // registers of the controller
    volatile uint8_t *port; // registers of the port
    int port_no;
    cmd_header_t *cl;       // command list (32 headers)
    cmd_table_t *ct;        // command table of slot 0
    uint64_t ct_phys;
    uint8_t *buf;           // BUF_SECTORS, for memory that the controller can't reach
    dma_addr_t buf_dma;
    uint64_t dma_end;       // the end of what it can
    int lba48;
    char serial[21];
    char firmware[9];
    int ncq_depth;
    uint32_t link_speed;    // 1: 1.5 Gb/s, 2: 3 Gb/s, 3: 6 Gb/s
    int irq;                // the controller interrupts (MSI): wait on wq
    waitq_t wq;
    volatile uint32_t irq_status;   // PX_IS bits cleared by the interrupt handler
} ahci_disk_t;

static ahci_disk_t disks[MAX_DISKS];
static device_t devs[MAX_DISKS];
static int ndisks = 0;

typedef struct {
    pci_dev_t *pci;
    volatile uint8_t *hba;
    uint32_t cap, version, ports_implemented;
    int nports;
    uint8_t vector;         // MSI vector, 0: polled
    uint64_t irqs;          // interrupts received
} ahci_ctrl_t;

#define MAX_CTRL 4
static ahci_ctrl_t ctrls[MAX_CTRL];
static int nctrls = 0;

static uint32_t rd(volatile uint8_t *base, uint32_t off) {
    return *(volatile uint32_t *) (base + off);
}

static void wr(volatile uint8_t *base, uint32_t off, uint32_t v) {
    *(volatile uint32_t *) (base + off) = v;
}

/**
 * Waits until (reg & mask) == value, at most ms milliseconds. Returns 1 if it did
 */
static int wait_reg(volatile uint8_t *base, uint32_t off, uint32_t mask, uint32_t value, uint32_t ms) {
    uint32_t start = get_total_ticks();
    while((rd(base, off) & mask) != value) {
        if(get_total_ticks() - start > ms)
            return 0;
        asm volatile("pause");
    }
    return 1;
}

// Sectors of one command, and of the buffer
#define MULTI_SECTORS   2048
#define BUF_SECTORS     128

static void *dma_pages(pci_dev_t *pci,uint32_t n, uint64_t end, dma_addr_t *bus) {
    return pci_dma_alloc(pci,(size_t)n * PAGE_SIZE, end - 1, bus);
}

// The interrupt handler (any CPU) and the waiting process: no wakeup is lost
static spinlock_t ahci_lock = SPINLOCK_INIT("ahci");

/**
 * MSI of a controller: clears the status of the ports that interrupted and
 * wakes the processes that wait for them
 */
static void ahci_irq(struct regs *r) {
    uint64_t lf = spin_lock_irqsave(&ahci_lock);
    for(int i = 0; i < nctrls; i++) {
        ahci_ctrl_t *c = &ctrls[i];
        if(c->vector != r->int_no)
            continue;
        c->irqs++;
        uint32_t is = rd(c->hba, HBA_IS);
        for(int p = 0; p < 32; p++) {
            if(!(is & (1u << p)))
                continue;
            // The status of every port that interrupted is cleared (else the
            // controller interrupts again at once), also of a port being set up
            volatile uint8_t *port = c->hba + 0x100 + p * 0x80;
            uint32_t pis = rd(port, PX_IS);
            wr(port, PX_IS, pis);
            for(int k = 0; k <= ndisks && k < MAX_DISKS; k++) {
                ahci_disk_t *d = &disks[k];
                if(d->hba == c->hba && d->port_no == p) {
                    d->irq_status |= pis;
                    waitq_wake(&d->wq);
                }
            }
        }
        wr(c->hba, HBA_IS, is);
    }
    spin_unlock_irqrestore(&ahci_lock, lf);
}

static void port_stop(volatile uint8_t *port) {
    wr(port, PX_CMD, rd(port, PX_CMD) & ~CMD_ST);
    wait_reg(port, PX_CMD, CMD_CR, 0, 500);
    wr(port, PX_CMD, rd(port, PX_CMD) & ~CMD_FRE);
    wait_reg(port, PX_CMD, CMD_FR, 0, 500);
}

static void port_start(volatile uint8_t *port) {
    wait_reg(port, PX_CMD, CMD_CR, 0, 500);
    wr(port, PX_CMD, rd(port, PX_CMD) | CMD_FRE);
    wr(port, PX_CMD, rd(port, PX_CMD) | CMD_ST);
}

/**
 * After an error or a timeout: the controller lets go of the command, so that it can't
 * write into memory that the caller frees, and takes new ones
 */
static void port_recover(ahci_disk_t *d) {
    volatile uint8_t *port = d->port;
    port_stop(port);
    if((rd(port, PX_CMD) & CMD_CR) || (rd(port, PX_TFD) & (TFD_BSY | TFD_DRQ))) {
        // The disk hangs: the link is reset (COMRESET, at least 1 ms)
        wr(port, PX_CMD, rd(port, PX_CMD) | CMD_FRE);
        uint32_t sctl = rd(port, PX_SCTL) & ~0xFu, start = get_total_ticks();
        wr(port, PX_SCTL, sctl | 1);
        while(get_total_ticks() - start < 3)
            asm volatile("pause");
        wr(port, PX_SCTL, sctl);
        wait_reg(port, PX_SSTS, 0xF, 3, 100);
        wr(port, PX_SERR, 0xFFFFFFFF);
        wait_reg(port, PX_TFD, TFD_BSY | TFD_DRQ, 0, 1000);
    }
    wr(port, PX_SERR, 0xFFFFFFFF);
    port_start(port);
}

/**
 * Runs an ATA command in slot 0 with len bytes of data at a physical address (0: none).
 * Returns 1 on success
 */
static int ahci_command(ahci_disk_t *d, uint8_t command, uint64_t lba, uint16_t count, uint64_t phys,
                        uint32_t len, int write) {
    if(d->pci->dma_domain && !iommu_domain_healthy(d->pci->dma_domain)) return 0;
    volatile uint8_t *port = d->port;
    // The device must not be busy
    if(!wait_reg(port, PX_TFD, TFD_BSY | TFD_DRQ, 0, 1000))
        return 0;
    wr(port, PX_IS, 0xFFFFFFFF);    // clear old status
    d->irq_status = 0;

    cmd_header_t *h = &d->cl[0];
    h->flags = 5 | (write ? (1 << 6) : 0);     // 5 dwords: a register H2D FIS
    h->prdtl = len ? 1 : 0;
    h->prdbc = 0;

    cmd_table_t *t = d->ct;
    memset(t, 0, sizeof(cmd_table_t));
    if(len) {
        t->prdt[0].dba = (uint32_t) phys;
        t->prdt[0].dbau = (uint32_t) (phys >> 32);
        t->prdt[0].dbc = len - 1;
    }
    uint8_t *f = t->cfis;
    f[0] = 0x27;                    // register FIS, host to device
    f[1] = 0x80;                    // command (not device control)
    f[2] = command;
    f[4] = lba & 0xFF;
    f[5] = (lba >> 8) & 0xFF;
    f[6] = (lba >> 16) & 0xFF;
    f[7] = 1 << 6;                  // LBA mode
    f[8] = (lba >> 24) & 0xFF;
    f[9] = (lba >> 32) & 0xFF;
    f[10] = (lba >> 40) & 0xFF;
    f[12] = count & 0xFF;
    f[13] = count >> 8;

    asm volatile("" ::: "memory");  // the table is written before the command starts
    uint64_t flags = spin_lock_irqsave(&ahci_lock);
    wr(port, PX_CI, 1);
    uint32_t start = get_total_ticks();
    int polled = !d->irq;
    int ok = 1;
    while(rd(port, PX_CI) & 1) {
        uint32_t spent = get_total_ticks() - start;
        if(((d->irq_status | rd(port, PX_IS)) & IS_TFES) || spent > 5000) {
            ok = 0;     // error, or 5 seconds: the disk doesn't answer
            break;
        }
        if(polled) {
            spin_unlock_irqrestore(&ahci_lock, flags);
            asm volatile("pause");
            flags = spin_lock_irqsave(&ahci_lock);
        } else {
            waitq_reason("disk");
            // Killed: the command is still running in the disk, wait for it anyway
            if(waitq_sleep_lock(&d->wq, 100 * NSEC_PER_MSEC, &ahci_lock) < 0)
                polled = 1;
        }
        // (a lost interrupt costs at most 100 ms: the status is read again)
    }
    spin_unlock_irqrestore(&ahci_lock, flags);
    if(!ok || ((d->irq_status | rd(port, PX_IS)) & IS_TFES) || (rd(port, PX_TFD) & TFD_ERR)) {
        port_recover(d);
        return 0;
    }
    return 1;
}

/**
 * Reads into in or writes from out (the other one is NULL)
 */
static int transfer(device_t *dev, uint64_t lba, uint32_t count, uint8_t *in, const uint8_t *out) {
    ahci_disk_t *d = (ahci_disk_t *) dev->priv;
    if(count == 0 || count > MULTI_SECTORS || lba + count > dev->sectors)
        return -1;
    uint8_t command = out ? ATA_WRITE_DMA_EXT : ATA_READ_DMA_EXT;
    /* Use the persistent device-owned DMA bounce allocation. */
    for(uint32_t done = 0, n; done < count; done += n) {
        n = count - done < BUF_SECTORS ? count - done : BUF_SECTORS;
        if(out)
            memcpy(d->buf, out + done * 512, n * 512);
        if(!ahci_command(d, command, lba + done, n, d->buf_dma, n * 512, out != NULL))
            return -1;
        if(in)
            memcpy(in + done * 512, d->buf, n * 512);
    }
    return 1;
}

static int ahci_read_multi(device_t *dev, uint64_t lba, uint32_t count, void *buf) {
    return transfer(dev, lba, count, buf, NULL);
}

static int ahci_write_multi(device_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    return transfer(dev, lba, count, NULL, buf);
}

static int ahci_flush(device_t *dev) {
    return ahci_command((ahci_disk_t *) dev->priv, ATA_FLUSH_EXT, 0, 0, 0, 0, 0) ? 0 : -EIO;
}

static void ata_string(char *out, uint16_t *id, int first, int words) {
    for(int k = 0; k < words; k++) {
        out[k * 2] = id[first + k] >> 8;
        out[k * 2 + 1] = id[first + k] & 0xFF;
    }
    out[words * 2] = 0;
    for(int k = words * 2 - 1; k >= 0 && out[k] == ' '; k--)
        out[k] = 0;
    char *s = out;
    while(*s == ' ')
        s++;
    if(s != out)
        memcpy(out, s, strlen(s) + 1);
}

/**
 * Sets up a port with a SATA disk and registers it. Returns 1 on success, -1: there
 * is a disk, but it doesn't answer
 */
static int setup_port(pci_dev_t *pci,volatile uint8_t *hba, int p, uint32_t cap, int irq) {
    volatile uint8_t *port = hba + 0x100 + p * 0x80;
    uint32_t ssts = rd(port, PX_SSTS);
    if((ssts & 0xF) != 3)
        return 0;       // no device, or no communication
    uint32_t sig = rd(port, PX_SIG);
    if(sig != SIG_SATA) {
        if(sig == SIG_ATAPI)
            printk("AHCI: port %d: CD/DVD drive (not supported)\n", p);
        return 0;
    }
    if(ndisks >= MAX_DISKS)
        return 0;
    ahci_disk_t *d = &disks[ndisks];
    memset(d, 0, sizeof(*d));
    d->pci = pci;
    d->hba = hba;
    d->port = port;
    d->port_no = p;
    d->link_speed = (ssts >> 4) & 0xF;

    port_stop(port);
    if(rd(port,PX_CMD)&(CMD_CR|CMD_FR)) return 0;
    d->dma_end = (cap & (1u << 31)) ? HHDM_SIZE : 1ULL << 32;
    dma_addr_t mem_phys;
    uint8_t *mem = dma_pages(pci,1, d->dma_end, &mem_phys);
    d->buf = dma_pages(pci,BUF_SECTORS * 512 / PAGE_SIZE, d->dma_end, &d->buf_dma);
    if(mem == NULL || d->buf == NULL) {
        if(mem) (void)pci_dma_free(pci,mem,PAGE_SIZE,mem_phys);
        if(d->buf) (void)pci_dma_free(pci,d->buf,BUF_SECTORS*512,d->buf_dma);
        d->buf = NULL;
        return 0;
    }
    // One page: command list (1KB) at 0, received FIS (256B) at 1KB, command table at 2KB
    d->cl = (cmd_header_t *) mem;
    d->ct = (cmd_table_t *) (mem + 2048);
    d->ct_phys = mem_phys + 2048;
    d->cl[0].ctba = (uint32_t) d->ct_phys;
    d->cl[0].ctbau = (uint32_t) (d->ct_phys >> 32);
    wr(port, PX_CLB, (uint32_t) mem_phys);
    wr(port, PX_CLBU, (uint32_t) (mem_phys >> 32));
    wr(port, PX_FB, (uint32_t) (mem_phys + 1024));
    wr(port, PX_FBU, (uint32_t) ((mem_phys + 1024) >> 32));
    wr(port, PX_SERR, 0xFFFFFFFF);
    wr(port, PX_IS, 0xFFFFFFFF);
    d->wq = (waitq_t) WAITQ_INIT;
    d->irq = irq;
    wr(port, PX_IE, irq ? PORT_IE : 0);
    if(cap & (1u << 27))        // staggered spin up
        wr(port, PX_CMD, rd(port, PX_CMD) | CMD_SUD | CMD_POD);
    if(pci_enable_busmaster(pci)) return 0;
    port_start(port);

    if(!ahci_command(d, ATA_IDENTIFY, 0, 0, d->buf_dma, 512, 0)) {
        printk(KERN_ERR "AHCI: port %d: IDENTIFY failed\n", p);
        return -1;
    }
    uint16_t *id = (uint16_t *) d->buf;
    device_t *dev = &devs[ndisks];
    memset(dev, 0, sizeof(*dev));
    ata_string(dev->model, id, 27, 20);
    ata_string(d->serial, id, 10, 10);
    ata_string(d->firmware, id, 23, 4);
    d->lba48 = (id[83] & (1 << 10)) ? 1 : 0;
    d->ncq_depth = (id[76] & (1 << 8)) ? (id[75] & 0x1F) + 1 : 0;
    uint64_t sectors = d->lba48 ? (id[100] | ((uint64_t) id[101] << 16) | ((uint64_t) id[102] << 32) |
                                   ((uint64_t) id[103] << 48))
                                : (id[60] | ((uint32_t) id[61] << 16));
    // Logical sectors bigger than 512 bytes are not supported (rare: "4Kn" disks)
    if((id[106] & 0xC000) == 0x4000 && (id[106] & (1 << 12)) &&
       ((id[117] | ((uint32_t) id[118] << 16)) * 2) != 512) {
        printk(KERN_WARNING "AHCI: port %d: %s has sectors bigger than 512 bytes (not supported)\n", p, dev->model);
        return 0;
    }

    dev->id = DEV_ID_AHCI + ndisks;
    dev->type = DEV_AHCI;
    snprintf(dev->mount, sizeof(dev->mount), "sd%c", 'a' + ndisks);
    dev->flush = ahci_flush;
    dev->read_multi = ahci_read_multi;
    dev->write_multi = ahci_write_multi;
    dev->max_multi = MULTI_SECTORS;
    dev->priv = d;
    dev->sectors = sectors;
    dev->block_size = 512;
    ndisks++;
    printk("AHCI: %s: %s, %lu MB\n", dev->mount, dev->model, (unsigned long) (sectors / 2048));
    device_register(dev);
    return 1;
}

/**
 * Takes the controller from the firmware (BIOS/OS handoff, AHCI 1.2+)
 */
static void bios_handoff(volatile uint8_t *hba) {
    if(!(rd(hba, HBA_CAP2) & 1))
        return;
    wr(hba, HBA_BOHC, rd(hba, HBA_BOHC) | (1 << 1));   // OS owned semaphore
    wait_reg(hba, HBA_BOHC, 1 << 0, 0, 25);             // BIOS owned semaphore cleared
    if(rd(hba, HBA_BOHC) & (1 << 4))                    // BIOS busy: it may take 2 seconds
        wait_reg(hba, HBA_BOHC, 1 << 4, 0, 2000);
}

static int setup_controller(pci_dev_t *pci, const pci_id_t *id) {
    (void) id;
    pci_bar_t *bar = &pci->bar[5];
    if(bar->type != PCI_BAR_MEM32 && bar->type != PCI_BAR_MEM64)
        return -1;
    if(bar->addr == 0)
        return -1;
    // Memory decoding on, legacy interrupts off; keep DMA disabled until ready
    uint16_t cmd = pci_config_read16(pci->segment, pci->bus, pci->dev, pci->func, 0x04);
    pci_config_write16(pci->segment, pci->bus, pci->dev, pci->func, 0x04, (cmd | 0x02 | (1 << 10)) & ~0x04);
    uint64_t size = bar->size ? bar->size : 0x1100;
    volatile uint8_t *hba = (volatile uint8_t *) vmm_map_mmio(bar->addr, size, 0);
    if(hba == NULL)
        return -1;

    bios_handoff(hba);
    wr(hba, HBA_GHC, rd(hba, HBA_GHC) | GHC_AE);
    wr(hba, HBA_GHC, rd(hba, HBA_GHC) & ~GHC_IE);
    uint32_t cap = rd(hba, HBA_CAP);
    uint32_t pi = rd(hba, HBA_PI);
    if(nctrls >= MAX_CTRL)
        return -1;
    for(int p=0;p<32;p++) if(pi&(1u<<p)) {
        volatile uint8_t *port=hba+0x100+p*0x80;
        port_stop(port);
        if(rd(port,PX_CMD)&(CMD_CR|CMD_FR)) {
            pci->driver="dma-quarantine";
            return -1;
        }
    }
    if(pci_dma_prepare(pci)) return -1;
    ahci_ctrl_t *c = &ctrls[nctrls++];
    memset(c, 0, sizeof(*c));
    c->pci = pci;
    c->hba = hba;
    c->cap = cap;
    c->version = rd(hba, HBA_VS);
    c->ports_implemented = pi;
    c->nports = (cap & 0x1F) + 1;
    
    // Interrupts with MSI (needs the APIC), otherwise polling
    uint8_t vector = irq_alloc_vector();
    if(vector && pci_enable_msi(pci, vector) == 0) {
        c->vector = vector;
        install_ir(vector, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &ahci_irq);
        irq_set_name(vector, "AHCI (MSI)");
        wr(hba, HBA_IS, 0xFFFFFFFF);
        wr(hba, HBA_GHC, rd(hba, HBA_GHC) | GHC_IE);
    }
    int disks_ok = 0, silent = 0;
    for(int p = 0; p < 32; p++) {
        int r = (pi & (1u << p)) ? setup_port(pci,hba, p, cap, c->vector != 0) : 0;
        disks_ok += r > 0;
        silent += r < 0;
    }
    if(pci->dma_domain && silent && !disks_ok) {
        // Maybe because of the translation: the PCI code tries once more without it
        wr(hba, HBA_GHC, rd(hba, HBA_GHC) & ~GHC_IE);
        for(int p = 0; p < 32; p++)
            if(pi & (1u << p))
                port_stop(hba + 0x100 + p * 0x80);
        nctrls--;
        return -1;
    }
    printk("AHCI: %02x:%02x.%x: %s\n", pci->bus, pci->dev, pci->func,
           c->vector ? "interrupts with MSI" : "polled (no MSI)");
    return 0;
}

static void inspect(pci_dev_t *pci, props_t *p) {
    static const char *speeds[] = {"?", "1.5 Gb/s", "3 Gb/s", "6 Gb/s"};
    ahci_ctrl_t *c = ctrls;
    while(c < ctrls + nctrls && c->pci != pci)
        c++;
    if(c == ctrls + nctrls)
        return;
    uint32_t v = c->version;
    prop_text(p, "version", "%x.%x", v >> 16, ((v >> 8) & 0xFF) ? ((v >> 8) & 0xFF) : (v & 0xFF));
    prop_number(p, "ports", (uint64_t) c->nports);
    prop_number(p, "command slots", ((c->cap >> 8) & 0x1F) + 1);
    prop_flag(p, "64 bit DMA", (c->cap & (1u << 31)) != 0);
    prop_flag(p, "NCQ", (c->cap & (1u << 30)) != 0);
    prop_flag(p, "staggered spin-up", (c->cap & (1u << 27)) != 0);
    prop_interrupts(p, "MSI", c->vector, c->irqs);
    for(int i = 0; i < ndisks; i++) {
        ahci_disk_t *d = &disks[i];
        if(d->hba != c->hba)
            continue;
        volatile uint8_t *regs = d->port;
        prop_part(p, "%s", devs[i].mount);
        prop_number(p, "port", (uint64_t) d->port_no);
        prop_text(p, "link", "%s", d->link_speed <= 3 ? speeds[d->link_speed] : "?");
        prop_text(p, "serial", "%s", d->serial);
        prop_text(p, "firmware", "%s", d->firmware);
        prop_flag(p, "LBA48", d->lba48);
        prop_flag(p, "NCQ", d->ncq_depth != 0);
        prop_hex(p, "PxCMD", rd(regs, PX_CMD));
        prop_hex(p, "PxTFD", rd(regs, PX_TFD));
        prop_hex(p, "PxSSTS", rd(regs, PX_SSTS));
        prop_hex(p, "PxSERR", rd(regs, PX_SERR));
    }
}

static const pci_id_t ahci_ids[] = {
    PCI_CLASS_ID(0x01, 0x06, 0x01),
    PCI_ID_END
};

static pci_driver_t ahci_driver = {
    .name = "ahci",
    .ids = ahci_ids,
    .probe = setup_controller,
    .inspect = inspect,
};

void ahci_init() {
    pci_register_driver(&ahci_driver);
}

