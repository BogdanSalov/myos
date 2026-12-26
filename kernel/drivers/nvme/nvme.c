/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

/*
 * NVMe: PCI Express SSDs (PCI class 01.08.02)
 *
 *  - the controller is reset and enabled with an admin queue pair, then one I/O
 *    queue pair is created; one command at a time. With the APIC the
 *    completions interrupt (MSI-X or MSI) and the process sleeps meanwhile;
 *    otherwise they are polled (phase bit)
 *  - Identify Controller gives the model, Identify Namespace the size and the
 *    block size of every namespace (512 or 4096 bytes)
 *  - the rest of the kernel reads 512 byte sectors: with 4KB blocks a sector is
 *    a part of a block (writes read the block, change it and write it back)
 *  - every write is followed by a Flush (the disk may have a volatile cache)
 *  - namespaces are nvme0, nvme1... (/nvme0 in the filesystem)
 */

#include <proc/spinlock.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/timer.h>
#include <arch/x86_64/hal.h>
#include <drivers/device.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <drivers/pci.h>
#include <drivers/nvme.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/gdt.h>
#include <proc/waitq.h>

#define MAX_CTRL    4
#define MAX_NS      12
#define QSIZE       16          // entries of every queue

// Controller registers
#define REG_CAP     0x00        // 64 bit
#define REG_VS      0x08
#define REG_INTMS   0x0C
#define REG_INTMC   0x10
#define REG_CC      0x14
#define REG_CSTS    0x1C
#define REG_AQA     0x24
#define REG_ASQ     0x28        // 64 bit
#define REG_ACQ     0x30        // 64 bit

#define CC_EN       1
#define CSTS_RDY    1
#define CSTS_CFS    2           // fatal status

// Admin commands
#define ADM_CREATE_SQ   0x01
#define ADM_CREATE_CQ   0x05
#define ADM_IDENTIFY    0x06
// I/O commands
#define IO_FLUSH        0x00
#define IO_WRITE        0x01
#define IO_READ         0x02

typedef struct {
    uint32_t cdw0;          // opcode, command id
    uint32_t nsid;
    uint64_t reserved;
    uint64_t mptr;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
} __attribute__((packed)) sqe_t;

typedef struct {
    uint32_t result;
    uint32_t reserved;
    uint16_t sq_head;
    uint16_t sq_id;
    uint16_t cid;
    uint16_t status;        // bit 0: phase
} __attribute__((packed)) cqe_t;

typedef struct {
    sqe_t *sq;
    cqe_t *cq;
    uint64_t sq_phys, cq_phys;
    uint16_t sq_tail, cq_head;
    uint8_t phase;
    volatile uint32_t *sq_db, *cq_db;
} queue_t;

typedef struct {
    pci_dev_t *pci;
    volatile uint8_t *regs;
    uint32_t dstrd;         // doorbell stride (bytes)
    uint32_t timeout_ms;
    queue_t admin, io;
    uint16_t cid;
    uint8_t *buf;           // data: BUF_PAGES pages, contiguous
    uint64_t buf_phys;
    uint64_t *prp_list;     // the pages of buf after the first one (requests > 8KB)
    uint64_t prp_list_phys;
    mutex_t lock;           // the namespaces share the queue and the buffer
    uint8_t vector;         // interrupt vector 0 of the controller (0: polled)
    int msix;               // with MSI-X (else MSI)
    waitq_t wq;             // woken by the interrupt
    uint64_t irqs;
    char model[41], serial[21], firmware[9];
    uint32_t version;
    uint32_t nn;            // namespaces
    uint32_t max_transfer;  // bytes (0: no limit)
} nvme_ctrl_t;

typedef struct {
    nvme_ctrl_t *ctrl;
    uint32_t nsid;
    uint32_t block_size;
    uint64_t blocks;
    char sector[512];       // iobuf: the 512 byte sector of the block layer
} nvme_ns_t;

static nvme_ctrl_t ctrls[MAX_CTRL];
static int nctrls = 0;
static nvme_ns_t nss[MAX_NS];
static device_t devs[MAX_NS];
static int nns = 0;

static uint32_t rd32(nvme_ctrl_t *c, uint32_t off) {
    return *(volatile uint32_t *) (c->regs + off);
}

static uint64_t rd64(nvme_ctrl_t *c, uint32_t off) {
    return rd32(c, off) | ((uint64_t) rd32(c, off + 4) << 32);
}

static void wr32(nvme_ctrl_t *c, uint32_t off, uint32_t v) {
    *(volatile uint32_t *) (c->regs + off) = v;
}

static void wr64(nvme_ctrl_t *c, uint32_t off, uint64_t v) {
    wr32(c, off, (uint32_t) v);
    wr32(c, off + 4, (uint32_t) (v >> 32));
}

#define BUF_PAGES   32      // 128KB
#define MULTI_MAX   128     // sectors of one multi-sector request

static void *dma_pages(uint32_t n, uint64_t *phys) {
    void *p = pmm_malloc_contiguous(n);
    if(p == NULL)
        return NULL;
    *phys = (uint64_t) p;
    void *v = PHYS_TO_VIRT(p);
    memset(v, 0, n * 4096);
    return v;
}

static void *dma_page(uint64_t *phys) {
    void *p = pmm_malloc();
    if(p == NULL)
        return NULL;
    *phys = (uint64_t) p;
    void *v = PHYS_TO_VIRT(p);
    memset(v, 0, 4096);
    return v;
}

static int wait_ready(nvme_ctrl_t *c, int ready) {
    uint32_t start = get_total_ticks();
    while((rd32(c, REG_CSTS) & CSTS_RDY) != (uint32_t) ready) {
        if(rd32(c, REG_CSTS) & CSTS_CFS)
            return 0;
        if(get_total_ticks() - start > c->timeout_ms)
            return 0;
        asm volatile("pause");
    }
    return 1;
}

static int queue_alloc(nvme_ctrl_t *c, queue_t *q, int qid) {
    q->sq = dma_page(&q->sq_phys);
    q->cq = dma_page(&q->cq_phys);
    if(q->sq == NULL || q->cq == NULL)
        return 0;
    q->sq_tail = q->cq_head = 0;
    q->phase = 1;
    q->sq_db = (volatile uint32_t *) (c->regs + 0x1000 + (2 * qid) * c->dstrd);
    q->cq_db = (volatile uint32_t *) (c->regs + 0x1000 + (2 * qid + 1) * c->dstrd);
    return 1;
}

// The interrupt handler (any CPU) and the waiting process: no wakeup is lost
static spinlock_t nvme_lock = SPINLOCK_INIT("nvme");

/**
 * Interrupt (MSI-X entry 0 or MSI): a completion queue has new entries
 */
static void nvme_irq(struct regs *r) {
    for(int i = 0; i < nctrls; i++) {
        if(ctrls[i].vector == r->int_no) {
            ctrls[i].irqs++;
            uint64_t lf = spin_lock_irqsave(&nvme_lock);
            waitq_wake(&ctrls[i].wq);
            spin_unlock_irqrestore(&nvme_lock, lf);
        }
    }
}

/**
 * Submits a command and waits for its completion. Returns the status (0: success),
 * -1 on timeout. With interrupts the process sleeps until the completion
 */
static int submit(nvme_ctrl_t *c, queue_t *q, sqe_t *cmd, uint32_t *result) {
    cmd->cdw0 = (cmd->cdw0 & 0xFFFF) | ((uint32_t) (++c->cid) << 16);
    q->sq[q->sq_tail] = *cmd;
    q->sq_tail = (q->sq_tail + 1) % QSIZE;
    asm volatile("" ::: "memory");
    uint64_t flags = spin_lock_irqsave(&nvme_lock);
    *q->sq_db = q->sq_tail;

    uint32_t start = get_total_ticks();
    int polled = !c->vector;
    while(1) {
        volatile cqe_t *e = &q->cq[q->cq_head];
        if((e->status & 1) == q->phase) {
            uint16_t status = e->status >> 1;
            if(result)
                *result = e->result;
            q->cq_head = (q->cq_head + 1) % QSIZE;
            if(q->cq_head == 0)
                q->phase ^= 1;
            *q->cq_db = q->cq_head;
            spin_unlock_irqrestore(&nvme_lock, flags);
            return status;
        }
        if(get_total_ticks() - start > 5000) {
            spin_unlock_irqrestore(&nvme_lock, flags);
            return -1;
        }
        if(polled) {
            spin_unlock_irqrestore(&nvme_lock, flags);
            asm volatile("pause");
            flags = spin_lock_irqsave(&nvme_lock);
        } else if(waitq_sleep_lock(&c->wq, 100 * NSEC_PER_MSEC, &nvme_lock) < 0) {
            // Killed: the command still runs in the controller, wait for it anyway
            polled = 1;
        }
    }
}

static int admin(nvme_ctrl_t *c, uint8_t opcode, uint32_t nsid, uint64_t prp1, uint32_t cdw10, uint32_t cdw11) {
    sqe_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.cdw0 = opcode;
    cmd.nsid = nsid;
    cmd.prp1 = prp1;
    cmd.cdw10 = cdw10;
    cmd.cdw11 = cdw11;
    return submit(c, &c->admin, &cmd, NULL);
}

/**
 * Reads (or writes) block lba of a namespace into (from) the data page
 */
static int io_block(nvme_ns_t *ns, uint8_t opcode, uint64_t lba) {
    nvme_ctrl_t *c = ns->ctrl;
    sqe_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.cdw0 = opcode;
    cmd.nsid = ns->nsid;
    if(opcode != IO_FLUSH) {
        cmd.prp1 = c->buf_phys;
        cmd.cdw10 = (uint32_t) lba;
        cmd.cdw11 = (uint32_t) (lba >> 32);
        cmd.cdw12 = 0;          // one block (0 based)
    }
    return submit(c, &c->io, &cmd, NULL) == 0;
}

/**
 * Reads (writes) blocks [block, block + n) into (from) the data buffer
 */
static int io_blocks(nvme_ns_t *ns, uint8_t opcode, uint64_t block, uint32_t n) {
    nvme_ctrl_t *c = ns->ctrl;
    uint32_t bytes = n * ns->block_size;
    sqe_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.cdw0 = opcode;
    cmd.nsid = ns->nsid;
    cmd.prp1 = c->buf_phys;
    if(bytes > 8192)
        cmd.prp2 = c->prp_list_phys;
    else if(bytes > 4096)
        cmd.prp2 = c->buf_phys + 4096;
    cmd.cdw10 = (uint32_t) block;
    cmd.cdw11 = (uint32_t) (block >> 32);
    cmd.cdw12 = n - 1;
    return submit(c, &c->io, &cmd, NULL) == 0;
}

// Blocks that hold the sectors [lba, lba + count)
static void block_range(nvme_ns_t *ns, uint64_t lba, uint32_t count, uint64_t *first, uint32_t *n) {
    uint32_t spb = ns->block_size / 512;
    *first = lba / spb;
    *n = (uint32_t) ((lba + count - 1) / spb - *first + 1);
}

static int nvme_read_multi(device_t *dev, uint64_t lba, uint32_t count, void *buf) {
    nvme_ns_t *ns = (nvme_ns_t *) dev->priv;
    uint64_t first;
    uint32_t n;
    if(count == 0 || count > dev->max_multi || lba + count > dev->sectors)
        return -1;
    block_range(ns, lba, count, &first, &n);
    if(!io_blocks(ns, IO_READ, first, n))
        return -1;
    memcpy(buf, ns->ctrl->buf + (lba * 512 - first * ns->block_size), count * 512);
    return 1;
}

static int nvme_write_multi(device_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    nvme_ns_t *ns = (nvme_ns_t *) dev->priv;
    uint64_t first;
    uint32_t n;
    if(count == 0 || count > dev->max_multi || lba + count > dev->sectors)
        return -1;
    block_range(ns, lba, count, &first, &n);
    uint32_t spb = ns->block_size / 512;
    // Blocks only partly written: read them first (whole range, simpler)
    if((lba % spb || (lba + count) % spb) && !io_blocks(ns, IO_READ, first, n))
        return -1;
    memcpy(ns->ctrl->buf + (lba * 512 - first * ns->block_size), buf, count * 512);
    if(!io_blocks(ns, IO_WRITE, first, n))
        return -1;
    return 1;
}

static char *nvme_read(device_t *dev, uint32_t lba) {
    nvme_ns_t *ns = (nvme_ns_t *) dev->priv;
    uint64_t byte = (uint64_t) lba * 512;
    uint64_t block = byte / ns->block_size;
    if(block >= ns->blocks || !io_block(ns, IO_READ, block))
        return NULL;
    memcpy(ns->sector, ns->ctrl->buf + byte % ns->block_size, 512);
    return ns->sector;
}

static int nvme_write(device_t *dev, uint32_t lba) {
    nvme_ns_t *ns = (nvme_ns_t *) dev->priv;
    uint64_t byte = (uint64_t) lba * 512;
    uint64_t block = byte / ns->block_size;
    if(block >= ns->blocks)
        return -1;
    // Blocks bigger than a sector: keep the rest of the block
    if(ns->block_size > 512 && !io_block(ns, IO_READ, block))
        return -1;
    memcpy(ns->ctrl->buf + byte % ns->block_size, ns->sector, 512);
    if(!io_block(ns, IO_WRITE, block))
        return -1;
    return 1;
}

static int nvme_flush(device_t *dev) {
    return io_block((nvme_ns_t *) dev->priv, IO_FLUSH, 0) ? 0 : -EIO;
}

static void copy_string(char *out, uint8_t *in, int len) {
    memcpy(out, in, len);
    out[len] = 0;
    for(int k = len - 1; k >= 0 && (out[k] == ' ' || out[k] == 0); k--)
        out[k] = 0;
}

static void add_namespace(nvme_ctrl_t *c, uint32_t nsid) {
    if(nns >= MAX_NS)
        return;
    if(admin(c, ADM_IDENTIFY, nsid, c->buf_phys, 0, 0) != 0)    // CNS 0: namespace
        return;
    uint8_t *id = c->buf;
    uint64_t nsze = *(uint64_t *) id;
    if(nsze == 0)
        return;     // inactive namespace
    uint8_t flbas = id[26] & 0xF;
    uint32_t lbaf = *(uint32_t *) (id + 128 + flbas * 4);
    uint32_t lbads = (lbaf >> 16) & 0xFF;
    if(lbads < 9 || lbads > 12) {
        printk(KERN_WARNING "NVMe: namespace %u: block size 2^%u not supported\n", nsid, lbads);
        return;
    }
    nvme_ns_t *ns = &nss[nns];
    ns->ctrl = c;
    ns->nsid = nsid;
    ns->block_size = 1u << lbads;
    ns->blocks = nsze;

    device_t *dev = &devs[nns];
    memset(dev, 0, sizeof(*dev));
    dev->id = DEV_ID_NVME + nns;
    dev->type = DEV_NVME;
    snprintf(dev->mount, sizeof(dev->mount), "nvme%d", nns);
    strncpy(dev->model, c->model, sizeof(dev->model) - 1);
    dev->read = nvme_read;
    dev->write = nvme_write;
    dev->flush = nvme_flush;
    dev->iobuf = ns->sector;
    dev->read_multi = nvme_read_multi;
    dev->write_multi = nvme_write_multi;
    dev->io_lock = &c->lock;
    // One request: MULTI_MAX sectors, and the blocks around them within the buffer
    // and the limit of the controller
    uint32_t limit = BUF_PAGES * 4096 - ns->block_size;
    if(c->max_transfer && c->max_transfer < limit + ns->block_size)
        limit = c->max_transfer - ns->block_size;
    dev->max_multi = (limit / 512 < MULTI_MAX) ? limit / 512 : MULTI_MAX;
    if(dev->max_multi < 2)
        dev->read_multi = NULL, dev->write_multi = NULL;
    dev->priv = ns;
    dev->sectors = nsze * (ns->block_size / 512);
    dev->block_size = ns->block_size;
    nns++;
    printk("NVMe: %s: %s, namespace %u, %lu MB, %u byte blocks\n", dev->mount, c->model, nsid,
           (unsigned long) (dev->sectors / 2048), ns->block_size);
    device_register(dev);
}

static int setup_controller(pci_dev_t *pci, const pci_id_t *id) {
    (void) id;
    if(nctrls >= MAX_CTRL)
        return -1;
    pci_bar_t *bar = &pci->bar[0];
    if((bar->type != PCI_BAR_MEM32 && bar->type != PCI_BAR_MEM64) || bar->addr == 0)
        return -1;
    uint16_t cmd = pci_config_read16(pci->segment, pci->bus, pci->dev, pci->func, 0x04);
    pci_config_write16(pci->segment, pci->bus, pci->dev, pci->func, 0x04, cmd | 0x02 | 0x04 | (1 << 10));

    nvme_ctrl_t *c = &ctrls[nctrls];
    memset(c, 0, sizeof(*c));
    c->pci = pci;
    // Registers and the doorbells of the 2 queue pairs
    uint64_t size = bar->size ? bar->size : 0x4000;
    if(size > 0x10000)
        size = 0x10000;
    c->regs = (volatile uint8_t *) vmm_map_mmio(bar->addr, size, 0);
    if(c->regs == NULL)
        return -1;
    uint64_t cap = rd64(c, REG_CAP);
    c->dstrd = 4u << ((cap >> 32) & 0xF);
    c->timeout_ms = ((cap >> 24) & 0xFF) * 500;
    if(c->timeout_ms < 500)
        c->timeout_ms = 500;
    c->version = rd32(c, REG_VS);
    if(!(cap & (1ULL << 37))) {
        printk(KERN_ERR "NVMe: the controller doesn't support the NVM command set\n");
        return -1;
    }
    if(((cap >> 48) & 0xF) > 0) {
        printk(KERN_ERR "NVMe: the controller needs pages bigger than 4KB\n");
        return -1;
    }
    if((cap & 0xFFFF) + 1 < QSIZE) {
        printk(KERN_ERR "NVMe: queues too small\n");
        return -1;
    }

    // Reset: disable, set the admin queues, enable
    if(rd32(c, REG_CC) & CC_EN) {
        wr32(c, REG_CC, rd32(c, REG_CC) & ~CC_EN);
        if(!wait_ready(c, 0)) {
            printk(KERN_ERR "NVMe: the controller doesn't stop\n");
            return -1;
        }
    }
    c->buf = dma_pages(BUF_PAGES, &c->buf_phys);
    c->prp_list = dma_page(&c->prp_list_phys);
    if(c->buf == NULL || c->prp_list == NULL || !queue_alloc(c, &c->admin, 0) || !queue_alloc(c, &c->io, 1))
        return -1;
    for(int i = 1; i < BUF_PAGES; i++)
        c->prp_list[i - 1] = c->buf_phys + (uint64_t) i * 4096;
    c->lock = (mutex_t) MUTEX_INIT;
    c->wq = (waitq_t) WAITQ_INIT;
    // Interrupts: MSI-X entry 0 (or MSI) with the APIC, otherwise polling
    uint8_t vector = irq_alloc_vector();
    if(vector && pci_enable_msix(pci, 0, vector) == 0) {
        c->msix = 1;
        c->vector = vector;
    } else if(vector && pci_enable_msi(pci, vector) == 0) {
        c->vector = vector;
    }
    if(c->vector) {
        install_ir(c->vector, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &nvme_irq);
        irq_set_name(c->vector, "NVMe");
    }
    // The mask registers are only for pins and MSI (not MSI-X)
    if(!c->msix)
        wr32(c, REG_INTMS, 0xFFFFFFFF);
    wr32(c, REG_AQA, ((QSIZE - 1) << 16) | (QSIZE - 1));
    wr64(c, REG_ASQ, c->admin.sq_phys);
    wr64(c, REG_ACQ, c->admin.cq_phys);
    // NVM command set, 4KB pages, round robin, 64 byte SQ entries, 16 byte CQ entries
    wr32(c, REG_CC, CC_EN | (6 << 16) | (4 << 20));
    if(!wait_ready(c, 1)) {
        printk(KERN_ERR "NVMe: the controller doesn't start (status 0x%x)\n", rd32(c, REG_CSTS));
        return -1;
    }
    if(c->vector && !c->msix)
        wr32(c, REG_INTMC, 1);              // MSI: vector 0 unmasked

    // Identify Controller (CNS 1)
    if(admin(c, ADM_IDENTIFY, 0, c->buf_phys, 1, 0) != 0) {
        printk(KERN_ERR "NVMe: Identify failed\n");
        return -1;
    }
    copy_string(c->serial, c->buf + 4, 20);
    copy_string(c->model, c->buf + 24, 40);
    copy_string(c->firmware, c->buf + 64, 8);
    uint8_t mdts = c->buf[77];
    c->max_transfer = mdts ? (4096u << mdts) : 0;
    c->nn = *(uint32_t *) (c->buf + 516);

    // I/O queue pair 1: completion queue first
    // (physically contiguous, interrupts on vector 0 if the controller has one)
    if(admin(c, ADM_CREATE_CQ, 0, c->io.cq_phys, ((QSIZE - 1) << 16) | 1, c->vector ? 3 : 1) != 0 ||
       admin(c, ADM_CREATE_SQ, 0, c->io.sq_phys, ((QSIZE - 1) << 16) | 1, (1 << 16) | 1) != 0) {
        printk(KERN_ERR "NVMe: the I/O queues can't be created\n");
        return -1;
    }
    nctrls++;
    printk("NVMe: %02x:%02x.%x: %s\n", pci->bus, pci->dev, pci->func,
           c->msix ? "interrupts with MSI-X" : c->vector ? "interrupts with MSI" : "polled (no MSI)");
    uint32_t n = (c->nn > 16) ? 16 : c->nn;
    for(uint32_t nsid = 1; nsid <= n; nsid++)
        add_namespace(c, nsid);
    return 0;
}

static const pci_id_t nvme_ids[] = {
    PCI_CLASS_ID(0x01, 0x08, 0x02),
    PCI_ID_END
};

static pci_driver_t nvme_driver = {
    .name = "nvme",
    .ids = nvme_ids,
    .probe = setup_controller,
};

void nvme_init() {
    pci_register_driver(&nvme_driver);
}

/**
 * Text of /proc/disks for the NVMe disks
 */
void nvme_text(textbuf_t *t) {
    for(int i = 0; i < nctrls; i++) {
        nvme_ctrl_t *c = &ctrls[i];
        tb_printf(t, "NVMe controller %02x:%02x.%x: %s, serial %s, firmware %s, version %u.%u, %u namespace%s",
                  c->pci->bus, c->pci->dev, c->pci->func, c->model, c->serial, c->firmware, c->version >> 16,
                  (c->version >> 8) & 0xFF, c->nn, c->nn == 1 ? "" : "s");
        if(c->max_transfer)
            tb_printf(t, ", max transfer %u KB", c->max_transfer / 1024);
        tb_printf(t, "\n");
        if(c->vector)
            tb_printf(t, "  interrupts: %s vector 0x%x, %lu received\n", c->msix ? "MSI-X" : "MSI", c->vector,
                      (unsigned long) c->irqs);
        else
            tb_printf(t, "  interrupts: none (polled)\n");
    }
    for(int i = 0; i < nns; i++)
        tb_printf(t, "  %s: namespace %u, %lu blocks of %u bytes\n", devs[i].mount, nss[i].nsid,
                  (unsigned long) nss[i].blocks, nss[i].block_size);
}
