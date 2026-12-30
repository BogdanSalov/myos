/*
 * NVMe: PCI Express SSDs (PCI class 01.08.02). Interface: kernel/include/drivers/nvme.h
 *
 *  - an admin queue pair for the setup (polled) and an I/O queue pair for each CPU, each
 *    with its own MSI-X vector on that CPU. With MSI, or polled, there is one I/O queue
 *  - many commands at a time: a request takes a slot of its CPU's queue for each command
 *    and sleeps until the interrupt handler has finished all of them
 *  - the disk reads and writes the caller's buffer itself. Memory it can't reach (kernel
 *    stacks, odd addresses) goes through the page of the slot, 4 KB for each command
 *  - the rest of the kernel counts in 512 byte sectors: with bigger blocks, a write of a
 *    part of a block reads it, changes it and writes it back
 *  - Flush is sent only if the disk has a volatile cache and something was written
 *  - a command that doesn't end: the controller is reset, which also stops its DMA, and
 *    the commands it had are sent once more
 *  - namespaces are nvme0, nvme1... (/nvme0 in the filesystem)
 */

#include <kmsg.h>
#include <proc/props.h>
#include <proc/spinlock.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/percpu.h>
#include <arch/x86_64/timer.h>
#include <mm/memory.h>
#include <drivers/device.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <drivers/mmio.h>
#include <drivers/pci.h>
#include <drivers/dma_mem.h>
#include <drivers/iommu.h>
#include <drivers/nvme.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/gdt.h>
#include <proc/mutex.h>
#include <proc/sched.h>
#include <proc/waitq.h>

#define MAX_CTRL    4
#define MAX_NS      12
#define QSIZE       32          // entries of every queue
#define SLOTS       (QSIZE - 1) // commands at a time: a full queue has one entry free
#define MAX_IOQ     8           // I/O queues of a controller
#define MAX_VECTORS 16          // no more queues after so many: other devices need vectors too
#define MAX_COMMAND (512 * 1024)    // bytes of one command
#define MAX_REQUEST (2 * 1024 * 1024)
#define ADMIN_TIMEOUT   (5 * NSEC_PER_SEC)
#define IO_TIMEOUT      (30 * NSEC_PER_SEC)

// Controller registers
#define REG_CAP     0x00        // 64 bit
#define REG_VS      0x08
#define REG_CC      0x14
#define REG_CSTS    0x1C
#define REG_AQA     0x24
#define REG_ASQ     0x28        // 64 bit
#define REG_ACQ     0x30        // 64 bit

#define CC_EN       1
#define CSTS_RDY    1
#define CSTS_CFS    2           // fatal status

// Admin commands
#define ADM_DELETE_SQ   0x00
#define ADM_CREATE_SQ   0x01
#define ADM_CREATE_CQ   0x05
#define ADM_IDENTIFY    0x06
#define ADM_SET_FEATURES    0x09
#define FEATURE_QUEUES  7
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

struct nvme_ctrl;

// What a caller waits for: one or more commands of one queue. On its stack
typedef struct {
    int pending;            // commands not finished
    int status;             // of the first one that failed: from the disk, or STATUS_*
    waitq_t wq;
} request_t;

#define STATUS_RESET    (-1)    // the controller was reset meanwhile: nothing is known
#define STATUS_DEAD     (-2)    // the controller doesn't work any more

// A command in a queue; its index is the command id
typedef struct {
    request_t *req;         // NULL: the slot is free
    uint8_t *page;          // the PRP list, or the data the disk can't reach in place
    uint64_t page_phys;
    void *copy_to;          // read into page: goes here at the end
    uint32_t copy_from, copy_len;   // from this offset in page
} slot_t;

typedef struct {
    struct nvme_ctrl *ctrl;
    spinlock_t lock;        // everything below; the interrupt handler takes it
    sqe_t *sq;
    cqe_t *cq;
    uint64_t sq_phys, cq_phys;
    uint16_t sq_tail, cq_head;
    uint16_t sq_rung;       // the tail the controller knows
    uint8_t phase;
    uint32_t sq_db, cq_db;  // offsets of the doorbells
    uint32_t free;          // bit = free slot
    slot_t slots[SLOTS];
    waitq_t slot_wq;        // waiting for a free slot
    uint64_t progress;      // when a command last finished
    uint8_t vector;         // 0: polled
    uint64_t irqs;
} queue_t;

enum { CTRL_LIVE, CTRL_RESETTING, CTRL_DEAD };

typedef struct nvme_ctrl {
    pci_dev_t *pci;
    iommu_domain_t *domain;
    volatile uint8_t *regs;
    uint32_t timeout_ms;
    queue_t admin;          // no slots: one command at a time
    queue_t io[MAX_IOQ];
    int nio;
    uint8_t *id;            // a page for the answers of Identify
    uint64_t id_phys;
    // Changes only with recover_lock held; a queue is used only while it is CTRL_LIVE
    volatile int state;
    uint32_t resets;        // recoveries so far
    mutex_t recover_lock;
    int msix;               // with MSI-X (else MSI)
    char model[41], serial[21], firmware[9];
    uint32_t version;
    uint32_t nn;            // namespaces
    uint32_t max_transfer;  // bytes of one command
    int write_cache;        // volatile: needs Flush
} nvme_ctrl_t;

typedef struct {
    nvme_ctrl_t *ctrl;
    uint32_t nsid;
    uint32_t block_size;
    uint64_t blocks;
    device_t *dev;
    // Writes that ended, and how many of them the last Flush covered
    uint64_t written, flushed;
    mutex_t part_lock;      // read, change and write back a block, in part
    uint8_t *part;
} nvme_ns_t;

static nvme_ctrl_t ctrls[MAX_CTRL];
static int nctrls = 0;
static nvme_ns_t nss[MAX_NS];
static device_t devs[MAX_NS];
static int nns = 0;
static queue_t *vector_queue[256];
static int nvectors = 0;

static uint32_t rd32(nvme_ctrl_t *c, uint32_t off) {
    return mmio_read32(c->regs, off);
}

static uint64_t rd64(nvme_ctrl_t *c, uint32_t off) {
    return rd32(c, off) | ((uint64_t) rd32(c, off + 4) << 32);
}

static void wr32(nvme_ctrl_t *c, uint32_t off, uint32_t v) {
    mmio_write32(c->regs, off, v);
}

static void wr64(nvme_ctrl_t *c, uint32_t off, uint64_t v) {
    wr32(c, off, (uint32_t) v);
    wr32(c, off + 4, (uint32_t) (v >> 32));
}

static void *dma_page(nvme_ctrl_t *c,dma_addr_t *bus) {
    return dma_alloc_coherent_domain(c?c->domain:NULL,PAGE_SIZE,~(dma_addr_t)0,bus);
}

/* ------------------------------------------------------------------------- */
/* Queues                                                                    */
/* ------------------------------------------------------------------------- */

static int queue_alloc(nvme_ctrl_t *c, queue_t *q, int qid) {
    uint32_t stride = 4u << ((rd64(c, REG_CAP) >> 32) & 0xF);
    q->ctrl = c;
    spinlock_init(&q->lock, "nvme queue");
    q->sq = dma_page(c,&q->sq_phys);
    q->cq = dma_page(c,&q->cq_phys);
    q->sq_db = 0x1000 + 2 * qid * stride;
    q->cq_db = q->sq_db + stride;
    if(q->sq && q->cq)
        return 1;
    if(q->sq) (void)dma_free_coherent_domain(c->domain,q->sq,PAGE_SIZE,q->sq_phys);
    if(q->cq) (void)dma_free_coherent_domain(c->domain,q->cq,PAGE_SIZE,q->cq_phys);
    q->sq = NULL;
    q->cq = NULL;
    return 0;
}

// Empty, as the controller expects a new queue
static void queue_clear(queue_t *q) {
    q->sq_tail = q->sq_rung = q->cq_head = 0;
    q->phase = 1;
    memset(q->cq, 0, PAGE_SIZE);
}

// Puts a command in the queue; the controller sees it after ring()
static void push(queue_t *q, const sqe_t *cmd) {
    q->sq[q->sq_tail] = *cmd;
    q->sq_tail = (q->sq_tail + 1) % QSIZE;
}

static void ring(queue_t *q) {
    if(q->sq_rung != q->sq_tail) {
        q->sq_rung = q->sq_tail;
        wr32(q->ctrl, q->sq_db, q->sq_tail);
    }
}

// The next completion, or 0. Its doorbell is written by the caller
static int pop(queue_t *q, cqe_t *out) {
    volatile cqe_t *e = &q->cq[q->cq_head];
    if((e->status & 1) != q->phase)
        return 0;
    asm volatile("" ::: "memory");      // the rest of the entry is valid only now
    *out = *(cqe_t *) e;
    q->cq_head = (q->cq_head + 1) % QSIZE;
    if(q->cq_head == 0)
        q->phase ^= 1;
    return 1;
}

// The command of a slot ended (q->lock held)
static void finish(queue_t *q, int i, int status) {
    slot_t *s = &q->slots[i];
    request_t *r = s->req;
    if(status == 0 && s->copy_to)
        memcpy(s->copy_to, s->page + s->copy_from, s->copy_len);
    if(status != 0 && r->status == 0)
        r->status = status;
    s->req = NULL;
    q->free |= 1u << i;
    // The caller's stack: it can't return before we release q->lock
    if(--r->pending == 0)
        waitq_wake(&r->wq);
}

// Finishes the commands the controller has completed: how many (q->lock held)
static int reap(queue_t *q) {
    cqe_t e;
    int n = 0;
    if(q->ctrl->state != CTRL_LIVE)
        return 0;
    while(pop(q, &e)) {
        n++;
        if(e.cid < SLOTS && q->slots[e.cid].req)
            finish(q, e.cid, e.status >> 1);
        else
            printk(KERN_ERR "NVMe: completion of an unknown command %u\n", e.cid);
    }
    if(n) {
        wr32(q->ctrl, q->cq_db, q->cq_head);
        q->progress = clock_ns();
        waitq_wake_n(&q->slot_wq, n);
    }
    return n;
}

static void nvme_irq(struct regs *r) {
    queue_t *q = vector_queue[r->int_no & 0xFF];
    if(q == NULL)
        return;
    uint64_t f = spin_lock_irqsave(&q->lock);
    q->irqs++;
    reap(q);
    spin_unlock_irqrestore(&q->lock, f);
}

/* ------------------------------------------------------------------------- */
/* The controller: start, stop, recovery                                     */
/* ------------------------------------------------------------------------- */

static int wait_ready(nvme_ctrl_t *c, uint32_t ready) {
    uint64_t start = clock_ns();
    while(1) {
        uint32_t csts = rd32(c, REG_CSTS);
        if((csts & CSTS_RDY) == ready)
            return 1;
        if((ready && (csts & CSTS_CFS)) || clock_ns() - start > c->timeout_ms * NSEC_PER_MSEC)
            return 0;
        asm volatile("pause");
    }
}

// After it the controller has no commands and doesn't touch memory
static int stop_controller(nvme_ctrl_t *c) {
    if(rd32(c, REG_CC) & CC_EN)
        wr32(c, REG_CC, rd32(c, REG_CC) & ~CC_EN);
    return wait_ready(c, 0);
}

/**
 * An admin command, polled: the status (0: success), -1 on timeout. Only the setup and
 * the recovery send them, one at a time
 */
static int admin(nvme_ctrl_t *c, sqe_t *cmd, uint32_t *result) {
    queue_t *q = &c->admin;
    cqe_t e;
    push(q, cmd);
    ring(q);
    uint64_t start = clock_ns();
    while(!pop(q, &e)) {
        if(clock_ns() - start > ADMIN_TIMEOUT)
            return -1;
        asm volatile("pause");
    }
    wr32(c, q->cq_db, q->cq_head);
    if(result)
        *result = e.result;
    return e.status >> 1;
}

static int identify(nvme_ctrl_t *c, uint32_t nsid, uint32_t what) {
    sqe_t cmd = {.cdw0 = ADM_IDENTIFY, .nsid = nsid, .prp1 = c->id_phys, .cdw10 = what};
    return admin(c, &cmd, NULL);
}

// Enables a stopped controller, with an empty admin queue
static int start_controller(nvme_ctrl_t *c) {
    queue_clear(&c->admin);
    wr32(c, REG_AQA, ((QSIZE - 1) << 16) | (QSIZE - 1));
    wr64(c, REG_ASQ, c->admin.sq_phys);
    wr64(c, REG_ACQ, c->admin.cq_phys);
    // NVM command set, 4KB pages, round robin, 64 byte SQ entries, 16 byte CQ entries
    wr32(c, REG_CC, CC_EN | (6 << 16) | (4 << 20));
    return wait_ready(c, CSTS_RDY);
}

// How many I/O queues the controller gives us, at most want
static int ask_queues(nvme_ctrl_t *c, int want) {
    uint32_t n = want - 1, got;
    sqe_t cmd = {.cdw0 = ADM_SET_FEATURES, .cdw10 = FEATURE_QUEUES, .cdw11 = n << 16 | n};
    if(admin(c, &cmd, &got) != 0)
        return 1;
    if((got & 0xFFFF) < n)
        n = got & 0xFFFF;
    if(got >> 16 < n)
        n = got >> 16;
    return n + 1;
}

static int create_queues(nvme_ctrl_t *c) {
    for(int i = 0; i < c->nio; i++) {
        queue_t *q = &c->io[i];
        uint32_t id = i + 1, size = (QSIZE - 1) << 16;
        queue_clear(q);
        // Physically contiguous (1), with interrupts (2). Vector i is entry i of MSI-X
        sqe_t cq = {.cdw0 = ADM_CREATE_CQ, .prp1 = q->cq_phys, .cdw10 = size | id,
                    .cdw11 = q->vector ? (uint32_t) i << 16 | 3 : 1};
        sqe_t sq = {.cdw0 = ADM_CREATE_SQ, .prp1 = q->sq_phys, .cdw10 = size | id, .cdw11 = id << 16 | 1};
        if(admin(c, &cq, NULL) != 0 || admin(c, &sq, NULL) != 0)
            return 0;
    }
    return 1;
}

// Ends the commands of the I/O queues in good order, if the controller still listens
static void delete_queues(nvme_ctrl_t *c) {
    for(int i = 0; i < c->nio; i++) {
        sqe_t cmd = {.cdw0 = ADM_DELETE_SQ, .cdw10 = i + 1};
        if(admin(c, &cmd, NULL) != 0)
            break;
    }
}

/**
 * A command didn't end in time. The controller must not write into the caller's buffer
 * once the caller gives up, so everything it has is cancelled. resets: c->resets when
 * the caller saw that (another one may have done the work since)
 */
static void recover(nvme_ctrl_t *c, uint32_t resets) {
    mutex_lock(&c->recover_lock);
    if(c->state == CTRL_LIVE && c->resets == resets) {
        printk(KERN_ERR "NVMe: %s doesn't answer (status 0x%x): reset\n", c->model, rd32(c, REG_CSTS));
        c->state = CTRL_RESETTING;
        // Whoever holds a queue saw CTRL_LIVE: wait until they are done with it
        for(int i = 0; i < c->nio; i++) {
            uint64_t f = spin_lock_irqsave(&c->io[i].lock);
            spin_unlock_irqrestore(&c->io[i].lock, f);
        }
        // Resetting with commands on their way crashes the NVMe disk of QEMU 8.2
        delete_queues(c);
        int ok = stop_controller(c);
        if(!ok)
            pci_disable_busmaster(c->pci);
        for(int i = 0; i < c->nio; i++) {
            queue_t *q = &c->io[i];
            uint64_t f = spin_lock_irqsave(&q->lock);
            for(int k = 0; k < SLOTS; k++)
                if(q->slots[k].req)
                    finish(q, k, STATUS_RESET);
            queue_clear(q);
            waitq_wake(&q->slot_wq);
            spin_unlock_irqrestore(&q->lock, f);
        }
        ok = ok && (!c->domain || iommu_domain_healthy(c->domain)) &&
             start_controller(c) && ask_queues(c, c->nio) >= c->nio && create_queues(c);
        c->resets++;
        __atomic_store_n(&c->state, ok ? CTRL_LIVE : CTRL_DEAD, __ATOMIC_RELEASE);
        printk(KERN_ERR "NVMe: %s %s\n", c->model,
               ok ? "works again" : "doesn't start again: its disks give errors now");
    }
    mutex_unlock(&c->recover_lock);
}

/* ------------------------------------------------------------------------- */
/* Requests                                                                  */
/* ------------------------------------------------------------------------- */

/**
 * Waits for something to finish: sleeps on wq if nothing has (q->lock held, released
 * meanwhile). since: when the wait for the controller began
 */
static void wait_queue(queue_t *q, waitq_t *wq, uint64_t since, uint64_t *f) {
    nvme_ctrl_t *c = q->ctrl;
    if(reap(q))
        return;
    if(clock_ns() - since > IO_TIMEOUT) {
        uint32_t resets = c->resets;
        spin_unlock_irqrestore(&q->lock, *f);
        recover(c, resets);
        *f = spin_lock_irqsave(&q->lock);
        return;
    }
    // Before the scheduler runs nothing would end a sleep if the interrupt got lost
    if(q->vector && get_cur_thread()) {
        waitq_reason("disk");
        if(waitq_sleep_lock(wq, 100 * NSEC_PER_MSEC, &q->lock) >= 0)
            return;
        // Killed: it can't sleep, but the controller still uses the buffer
    }
    spin_unlock_irqrestore(&q->lock, *f);
    asm volatile("pause");
    *f = spin_lock_irqsave(&q->lock);
}

// A free slot for the request, -1 if it has failed already (q->lock held)
static int take_slot(queue_t *q, request_t *r, uint64_t *f) {
    nvme_ctrl_t *c = q->ctrl;
    uint64_t start = clock_ns();
    while(r->status == 0) {
        if(c->state == CTRL_DEAD) {
            r->status = STATUS_DEAD;
        } else if(c->state == CTRL_RESETTING) {
            spin_unlock_irqrestore(&q->lock, *f);
            mutex_lock(&c->recover_lock);
            mutex_unlock(&c->recover_lock);
            *f = spin_lock_irqsave(&q->lock);
        } else if(q->free) {
            int i = __builtin_ctz(q->free);
            q->free &= ~(1u << i);
            return i;
        } else {
            ring(q);
            wait_queue(q, &q->slot_wq, q->progress > start ? q->progress : start, f);
        }
    }
    return -1;
}

// The physical address of memory the disk can use in place
static int dma_address(const void *p, uint64_t len, uint64_t *phys) {
    uint64_t a = (uint64_t) p;
    if(a & 3)
        return 0;
    if((a >= HHDM_BASE && a - HHDM_BASE < HHDM_SIZE && len <= HHDM_SIZE - (a - HHDM_BASE)) ||
       (a < KERNEL_SPACE_END && len <= KERNEL_SPACE_END - a))
        return dma_map_direct(virt_to_phys((void *)p), len, ~(dma_addr_t)0, phys) == 0;
    return 0;
}

// The pages of [phys, phys + len): two in the command, more in the list of the slot
static void set_pages(sqe_t *cmd, slot_t *s, uint64_t phys, uint32_t len) {
    uint32_t first = PAGE_SIZE - phys % PAGE_SIZE;
    cmd->prp1 = phys;
    if(len <= first)
        return;
    phys += first;
    len -= first;
    if(len <= PAGE_SIZE) {
        cmd->prp2 = phys;
        return;
    }
    uint64_t *list = (uint64_t *) s->page;
    for(uint32_t i = 0; i * PAGE_SIZE < len; i++)
        list[i] = phys + (uint64_t) i * PAGE_SIZE;
    cmd->prp2 = s->page_phys;
}

/**
 * The command of a slot for the first of count sectors: how many it covers. Writes begin
 * and end at a block; the blocks around a read go to the page of the slot
 */
static uint32_t fill(nvme_ns_t *ns, slot_t *s, sqe_t *cmd, uint64_t lba, uint32_t count, uint8_t *buf) {
    uint32_t per_block = ns->block_size / 512, skip = lba % per_block;
    uint32_t n = count - count % per_block, blocks;
    uint64_t phys;
    if(n > ns->ctrl->max_transfer / 512)
        n = ns->ctrl->max_transfer / 512;
    s->copy_to = NULL;
    /* Translated controllers use permanently mapped per-slot bounce pages.
     * No physical addresses or temporary mappings under the queue spinlock. */
    if(!ns->ctrl->domain && skip == 0 && n > 0 && dma_address(buf, (uint64_t) n * 512, &phys)) {
        blocks = n / per_block;
        set_pages(cmd, s, phys, n * 512);
    } else {
        n = PAGE_SIZE / 512 - skip;
        if(n > count)
            n = count;
        blocks = (skip + n + per_block - 1) / per_block;
        cmd->prp1 = s->page_phys;
        if((cmd->cdw0 & 0xFF) == IO_WRITE) {
            memcpy(s->page, buf, n * 512);
        } else {
            s->copy_to = buf;
            s->copy_from = skip * 512;
            s->copy_len = n * 512;
        }
    }
    uint64_t block = lba / per_block;
    cmd->cdw10 = (uint32_t) block;
    cmd->cdw11 = (uint32_t) (block >> 32);
    cmd->cdw12 = blocks - 1;
    return n;
}

// Sends the commands of a request together and waits for all of them: the status
static int send(nvme_ns_t *ns, uint8_t opcode, uint64_t lba, uint32_t count, uint8_t *buf) {
    nvme_ctrl_t *c = ns->ctrl;
    // The thread may move to another CPU now: any queue works, its own is only faster
    queue_t *q = &c->io[this_cpu_read(id) % c->nio];
    request_t r = {0, 0, WAITQ_INIT};
    uint64_t f = spin_lock_irqsave(&q->lock);
    do {
        int i = take_slot(q, &r, &f);
        if(i < 0)
            break;
        slot_t *s = &q->slots[i];
        sqe_t cmd = {.cdw0 = opcode | (uint32_t) i << 16, .nsid = ns->nsid};
        s->copy_to = NULL;
        if(opcode != IO_FLUSH) {
            uint32_t n = fill(ns, s, &cmd, lba, count, buf);
            lba += n;
            buf += n * 512;
            count -= n;
        }
        s->req = &r;
        r.pending++;
        push(q, &cmd);
    } while(count > 0);
    ring(q);
    uint64_t start = clock_ns();
    while(r.pending > 0)
        wait_queue(q, &r.wq, start, &f);
    spin_unlock_irqrestore(&q->lock, f);
    return r.status;
}

static int request(nvme_ns_t *ns, uint8_t opcode, uint64_t lba, uint32_t count, void *buf) {
    int status = send(ns, opcode, lba, count, buf);
    if(status == STATUS_RESET)
        status = send(ns, opcode, lba, count, buf);
    if(status == 0)
        return 0;
    if(status != STATUS_DEAD)       // recover() has said that
        printk(KERN_ERR "NVMe: %s: %s failed, sector %lu, %u sectors, status 0x%x\n", ns->dev->mount,
               opcode == IO_READ ? "read" : opcode == IO_WRITE ? "write" : "flush", (unsigned long) lba, count, status);
    return -EIO;
}

/* ------------------------------------------------------------------------- */
/* The functions of the block device                                         */
/* ------------------------------------------------------------------------- */

static int in_range(device_t *dev, uint64_t lba, uint32_t count) {
    return count > 0 && lba < dev->sectors && count <= dev->sectors - lba;
}

static int nvme_read_multi(device_t *dev, uint64_t lba, uint32_t count, void *buf) {
    if(!in_range(dev, lba, count))
        return -1;
    return request(dev->priv, IO_READ, lba, count, buf) < 0 ? -1 : 1;
}

// Writes sectors of one block that has others too
static int write_part(nvme_ns_t *ns, uint64_t lba, uint32_t count, const uint8_t *buf) {
    uint32_t per_block = ns->block_size / 512, skip = lba % per_block;
    mutex_lock(&ns->part_lock);
    int r = request(ns, IO_READ, lba - skip, per_block, ns->part);
    if(r == 0) {
        memcpy(ns->part + skip * 512, buf, count * 512);
        r = request(ns, IO_WRITE, lba - skip, per_block, ns->part);
    }
    mutex_unlock(&ns->part_lock);
    return r;
}

static int write_sectors(nvme_ns_t *ns, uint64_t lba, uint32_t count, const uint8_t *buf) {
    uint32_t per_block = ns->block_size / 512, skip = lba % per_block;
    if(skip) {
        uint32_t n = per_block - skip < count ? per_block - skip : count;
        if(write_part(ns, lba, n, buf) < 0)
            return -1;
        lba += n;
        buf += n * 512;
        count -= n;
    }
    uint32_t tail = count % per_block;
    count -= tail;
    if(tail && write_part(ns, lba + count, tail, buf + count * 512) < 0)
        return -1;
    return count ? request(ns, IO_WRITE, lba, count, (void *) buf) : 0;
}

static int nvme_write_multi(device_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    nvme_ns_t *ns = (nvme_ns_t *) dev->priv;
    if(!in_range(dev, lba, count))
        return -1;
    int r = write_sectors(ns, lba, count, buf);
    // Also after an error: a part may have been written
    __atomic_add_fetch(&ns->written, 1, __ATOMIC_SEQ_CST);
    return r < 0 ? -1 : 1;
}

static int nvme_flush(device_t *dev) {
    nvme_ns_t *ns = (nvme_ns_t *) dev->priv;
    if(!ns->ctrl->write_cache)
        return 0;
    // A Flush covers the writes that ended before it was sent; one still running
    // doesn't count until it ends
    uint64_t written = __atomic_load_n(&ns->written, __ATOMIC_SEQ_CST);
    uint64_t flushed = __atomic_load_n(&ns->flushed, __ATOMIC_SEQ_CST);
    if(flushed >= written)
        return 0;
    if(request(ns, IO_FLUSH, 0, 0, NULL) < 0)
        return -EIO;
    while(flushed < written &&
          !__atomic_compare_exchange_n(&ns->flushed, &flushed, written, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
        ;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Setup                                                                     */
/* ------------------------------------------------------------------------- */

static void copy_string(char *out, uint8_t *in, int len) {
    memcpy(out, in, len);
    out[len] = 0;
    for(int k = len - 1; k >= 0 && (out[k] == ' ' || out[k] == 0); k--)
        out[k] = 0;
}

static void add_namespace(nvme_ctrl_t *c, uint32_t nsid) {
    if(nns >= MAX_NS)
        return;
    if(identify(c, nsid, 0) != 0)       // CNS 0: namespace
        return;
    uint8_t *id = c->id;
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
    device_t *dev = &devs[nns];
    uint64_t phys;
    ns->ctrl = c;
    ns->nsid = nsid;
    ns->block_size = 1u << lbads;
    ns->blocks = nsze;
    ns->dev = dev;
    ns->part_lock = (mutex_t) MUTEX_INIT;
    if(ns->block_size > 512 && (ns->part = dma_page(NULL,&phys)) == NULL)
        return;

    memset(dev, 0, sizeof(*dev));
    dev->id = DEV_ID_NVME + nns;
    dev->type = DEV_NVME;
    snprintf(dev->mount, sizeof(dev->mount), "nvme%d", nns);
    strlcpy(dev->model, c->model, sizeof(dev->model));
    dev->flush = nvme_flush;
    dev->read_multi = nvme_read_multi;
    dev->write_multi = nvme_write_multi;
    dev->max_multi = MAX_REQUEST / 512;
    dev->parallel = 1;
    dev->priv = ns;
    dev->sectors = nsze * (ns->block_size / 512);
    dev->block_size = ns->block_size;
    nns++;
    printk("NVMe: %s: %s, namespace %u, %lu MB, %u byte blocks\n", dev->mount, c->model, nsid,
           (unsigned long) (dev->sectors / 2048), ns->block_size);
    device_register(dev);
}

/**
 * An interrupt for I/O queue i, on CPU i: MSI-X, or MSI for the first queue. Without
 * one (no APIC) the queue is polled
 */
static void attach_irq(nvme_ctrl_t *c, int i) {
    queue_t *q = &c->io[i];
    // The first queue of a controller always gets one, if there is any
    uint8_t v = i == 0 || nvectors < MAX_VECTORS ? irq_alloc_vector() : 0;
    if(v == 0)
        return;
    nvectors++;
    vector_queue[v] = q;
    install_ir(v, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &nvme_irq);
    irq_set_home(v, i);
    if(pci_enable_msix(c->pci, i, v) == 0) {
        c->msix = 1;
    } else if(i > 0 || pci_enable_msi(c->pci, v) < 0) {
        vector_queue[v] = NULL;
        irq_free_vector(v);
        nvectors--;
        return;
    }
    irq_set_name(v, "NVMe");
    q->vector = v;
}

// The I/O queues, one for each CPU if the controller and the free vectors allow it
static int setup_queues(nvme_ctrl_t *c) {
    int want = pci_find_cap(c->pci, 0x11) ? cpu_online_count() : 1;
    if(want > MAX_IOQ)
        want = MAX_IOQ;
    want = ask_queues(c, want);
    for(int i = 0; i < want; i++) {
        queue_t *q = &c->io[i];
        attach_irq(c, i);
        if(q->vector == 0 && i > 0)
            break;
        if(!queue_alloc(c, q, i + 1))
            return 0;
        for(int k = 0; k < SLOTS; k++) {
            slot_t *s = &q->slots[k];
            if((s->page = dma_page(c,&s->page_phys)) == NULL)
                return 0;
        }
        q->free = (1u << SLOTS) - 1;
        c->nio++;
        if(!c->msix)
            break;
    }
    return create_queues(c);
}

static int start_disk(nvme_ctrl_t *c) {
    if(!stop_controller(c)) {
        printk(KERN_ERR "NVMe: the controller doesn't stop\n");
        return -1;
    }
    if((c->id = dma_page(c,&c->id_phys)) == NULL || !queue_alloc(c, &c->admin, 0))
        return -1;
    if(pci_enable_busmaster(c->pci) || !start_controller(c)) {
        printk(KERN_ERR "NVMe: the controller doesn't start (status 0x%x)\n", rd32(c, REG_CSTS));
        return -1;
    }
    if(identify(c, 0, 1) != 0) {        // CNS 1: controller
        printk(KERN_ERR "NVMe: Identify failed\n");
        return -1;
    }
    copy_string(c->serial, c->id + 4, 20);
    copy_string(c->model, c->id + 24, 40);
    copy_string(c->firmware, c->id + 64, 8);
    uint8_t mdts = c->id[77];           // a power of two, in pages; 0: no limit
    c->max_transfer = mdts > 0 && mdts < 7 ? PAGE_SIZE << mdts : MAX_COMMAND;
    c->write_cache = c->id[525] & 1;
    c->nn = *(uint32_t *) (c->id + 516);
    if(!setup_queues(c)) {
        printk(KERN_ERR "NVMe: the I/O queues can't be created\n");
        return -1;
    }
    return 0;
}

static int setup_controller(pci_dev_t *pci, const pci_id_t *id) {
    (void) id;
    if(nctrls >= MAX_CTRL)
        return -1;
    pci_bar_t *bar = &pci->bar[0];
    if((bar->type != PCI_BAR_MEM32 && bar->type != PCI_BAR_MEM64) || bar->addr == 0)
        return -1;
    uint16_t cmd = pci_config_read16(pci->segment, pci->bus, pci->dev, pci->func, 0x04);
    // Memory decoding on, INTx off. Do not start DMA before the queue addresses
    // are allocated and the optional IOMMU context is installed.
    pci_config_write16(pci->segment, pci->bus, pci->dev, pci->func, 0x04, (cmd | 0x02 | (1 << 10)) & ~0x04);

    nvme_ctrl_t *c = &ctrls[nctrls];
    memset(c, 0, sizeof(*c));
    c->pci = pci;
    c->recover_lock = (mutex_t) MUTEX_INIT;
    // Registers and the doorbells of the queue pairs
    uint64_t size = bar->size ? bar->size : 0x4000;
    if(size > 0x10000)
        size = 0x10000;
    c->regs = (volatile uint8_t *) vmm_map_mmio(bar->addr, size, 0);
    if(c->regs == NULL)
        return -1;
    uint64_t cap = rd64(c, REG_CAP);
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
    if(0x1000 + (2 * MAX_IOQ + 2) * (4ULL << ((cap >> 32) & 0xF)) > size) {
        printk(KERN_ERR "NVMe: the doorbells are too far apart\n");
        return -1;
    }
    if(iommu_nvme_requested()) {
        if(!stop_controller(c) || pci_stop_dma_checked(pci)) {
            pci->driver = "dma-quarantine";
            return -1;
        }
        int err=pci_iommu_attach(pci,&c->domain);
        if(err && c->domain) {
            pci->driver = "dma-quarantine";
            return -1;
        }
        if(err)
            printk(KERN_WARNING "NVMe: IOMMU attach unavailable (%d), retaining direct DMA\n",err);
        else if(c->domain)
            printk(KERN_INFO "NVMe: translated DMA domain enabled\n");
    }
    if(start_disk(c) < 0) {
        // Its memory and vectors stay taken: it may still use them
        pci_disable_busmaster(pci);
        if(c->domain) {
            iommu_domain_quarantine(c->domain);
            c->state = CTRL_DEAD;
            pci->driver = "dma-quarantine";
            nctrls++; /* do not reuse the queue storage or its IRQ pointers */
        }
        return -1;
    }
    nctrls++;
    printk("NVMe: %02x:%02x.%x: %d queue%s, %s\n", pci->bus, pci->dev, pci->func, c->nio, c->nio == 1 ? "" : "s",
           c->msix ? "interrupts with MSI-X" : c->io[0].vector ? "interrupts with MSI" : "polled (no MSI)");
    uint32_t n = (c->nn > 16) ? 16 : c->nn;
    for(uint32_t nsid = 1; nsid <= n; nsid++)
        add_namespace(c, nsid);
    return 0;
}

static void inspect(pci_dev_t *pci, props_t *p) {
    static const char *states[] = {"live", "resetting", "doesn't work any more"};
    nvme_ctrl_t *c = ctrls;
    while(c < ctrls + nctrls && c->pci != pci)
        c++;
    if(c == ctrls + nctrls)
        return;
    prop_text(p, "model", "%s", c->model);
    prop_text(p, "serial", "%s", c->serial);
    prop_text(p, "firmware", "%s", c->firmware);
    prop_text(p, "version", "%u.%u", c->version >> 16, (c->version >> 8) & 0xFF);
    prop_text(p, "state", "%s", states[c->state]);
    prop_number(p, "resets", c->resets);
    prop_flag(p, "translated DMA", c->domain != NULL);
    prop_number(p, "namespaces", c->nn);
    prop_number(p, "command size, KB", c->max_transfer / 1024);
    prop_flag(p, "write cache", c->write_cache);
    prop_hex(p, "CSTS", rd32(c, REG_CSTS));
    for(int i = 0; i < c->nio; i++) {
        queue_t *q = &c->io[i];
        prop_part(p, "queue %d", i);
        prop_number(p, "size", SLOTS);
        prop_number(p, "in flight", (uint64_t) (SLOTS - __builtin_popcount(__atomic_load_n(&q->free, __ATOMIC_RELAXED))));
        prop_interrupts(p, c->msix ? "MSI-X" : "MSI", q->vector, q->irqs);
    }
    for(int i = 0; i < nns; i++) {
        if(nss[i].ctrl != c)
            continue;
        prop_part(p, "%s", devs[i].mount);
        prop_number(p, "namespace", nss[i].nsid);
        prop_number(p, "blocks", nss[i].blocks);
        prop_number(p, "block size", nss[i].block_size);
    }
}

static const pci_id_t nvme_ids[] = {
    PCI_CLASS_ID(0x01, 0x08, 0x02),
    PCI_ID_END
};

static pci_driver_t nvme_driver = {
    .name = "nvme",
    .ids = nvme_ids,
    .probe = setup_controller,
    .inspect = inspect,
};

void nvme_init() {
    pci_register_driver(&nvme_driver);
}

