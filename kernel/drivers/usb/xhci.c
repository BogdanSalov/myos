/*
 * xHCI: USB 3 host controllers (PCI class 0C.03.30)
 *
 *  - the firmware's (BIOS/UEFI) use of the controller is ended (USB Legacy
 *    Support handoff, SMIs off), the controller is stopped and reset
 *  - one Command Ring, one Event Ring (interrupter 0), a Transfer Ring per
 *    endpoint; each ring is one page (256 TRBs, the last one a Link TRB)
 *  - interrupts with MSI-X or MSI when the APIC is on, else polled. The
 *    interrupt only wakes the waiters: whoever waits drains the Event Ring
 *    (under the controller's spinlock) and records the completions of all
 *  - only the root hub's ports (no hubs): a device is reset, gets a slot
 *    (Enable Slot, Address Device) and goes to the USB core (usb.c). Control
 *    and bulk transfers, one TD per endpoint at a time; interrupt IN transfers
 *    complete later (usb_urb_t): the "usb-io" kernel thread drains the Event
 *    Ring and calls their complete()
 *  - stalls, transaction errors and timeouts: the endpoint is reset (Reset
 *    Endpoint or Stop Endpoint) and its ring moved past the failed TD
 *  - devices plugged in at boot are found in xhci_init (before the root
 *    filesystem is chosen); later ones by the "usb" kernel thread
 *
 * All the memory the controller reads is whole pages from the PMM (below 4 GB,
 * aligned more than any xHCI structure needs).
 */

#include <arch/x86_64/percpu.h>
#include <proc/props.h>
#include <proc/spinlock.h>
#include <proc/info.h>
#include <proc/mutex.h>
#include <proc/waitq.h>
#include <proc/sched.h>
#include <proc/proc.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/timer.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/gdt.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <mm/kheap.h>
#include <drivers/pci.h>
#include <drivers/iommu.h>
#include <drivers/dma_mem.h>
#include <mm/memory.h>
#include <drivers/usb.h>
#include <boot_info.h>
#include <kmsg.h>
#include "xhci.h"

#define MAX_CTRL    4
#define MAX_SLOTS   32
#define MAX_PORTS   64
#define MAX_WAITS   64
#define MAX_ASYNC   16      // queued URBs per controller

#define CMD_TIMEOUT_MS      5000
#define CTRL_TIMEOUT_MS     5000
#define BULK_TIMEOUT_MS     20000

#define CC_GONE     258     // ours: the device was disconnected

typedef struct {
    xhci_trb_t *trb;
    uint64_t phys;
    uint32_t enq;
    uint8_t cycle;      // Producer Cycle State
} ring_t;

// Someone waiting for a command or a TD to complete
typedef struct {
    uint64_t trb[4];    // physical addresses of the TRBs (an event names one of them)
    uint32_t len[4];    // data bytes of each
    int n;
    int slot, dci;      // 0, 0: a command
    int control;        // a control TD: a short Data stage still ends with the Status stage
    volatile int done;
    int cc;
    uint32_t bytes;     // transferred
    int short_seen;
    int event_slot;     // Enable Slot: the slot id
    usb_urb_t *urb;     // an URB (no one waits: the "usb-io" thread completes it)
    struct slot *s;     // its slot
} wait_t;

struct xhci;

typedef struct slot {
    struct xhci *xc;
    int id;
    int port;
    int disabled;
    uint8_t *out;       // Device Context (DCBAA[id])
    uint64_t out_phys;
    uint8_t *in;        // Input Context
    uint64_t in_phys;
    ring_t *rings[32];  // by DCI
    uint8_t *ctrl;      // data of control transfers (one page)
    uint64_t ctrl_phys;
    usb_device_t udev;
} slot_t;

typedef struct xhci {
    usb_hcd_t hcd;
    pci_dev_t *pci;
    volatile uint8_t *cap, *op, *rt, *db;
    uint32_t version, max_slots, max_ports, ctx_size, n_scratch, hcc1;
    uint64_t *dcbaa;
    uint64_t dcbaa_phys;
    ring_t cmd;
    xhci_trb_t *evt;
    uint64_t evt_phys;
    uint32_t evt_deq;
    uint8_t evt_cycle;
    uint64_t *erst;
    uint64_t erst_phys;
    uint8_t port_proto[MAX_PORTS + 1];      // 2 or 3 (0: unknown)
    slot_t *slots[MAX_SLOTS + 1];
    slot_t *port_slot[MAX_PORTS + 1];
    wait_t *waits[MAX_WAITS];
    wait_t async[MAX_ASYNC];    // URBs (urb NULL: free)
    spinlock_t lock;        // Event Ring, waits[], ring enqueue + doorbell
    mutex_t cmd_mutex;      // one command at a time
    waitq_t wq;             // woken by the interrupt
    uint8_t vector;
    int msix;
    volatile uint64_t port_changed;     // bit (port - 1): a Port Status Change event
    volatile int dead;
    uint64_t irqs, events;
    const char *handoff;    // how the firmware gave it up
} xhci_t;

static xhci_t ctrls[MAX_CTRL];
static int nctrls = 0;

// The "usb" thread sleeps here
static waitq_t hotplug_wq = WAITQ_INIT;
// The "usb-io" thread: woken by the interrupt and by a completed URB
static waitq_t io_wq = WAITQ_INIT;
// Held by "usb-io" while it completes URBs: port_detach takes it to know no
// complete() of the device runs any more
static mutex_t io_mutex = MUTEX_INIT;
// Held while a device leaves xhci_t.port_slot, and by who shows them all
static mutex_t ports_mutex = MUTEX_INIT;
static usb_urb_t *retry_urbs;

/* Completion callbacks hold io_mutex. Detach removes entries under that lock. */
void xhci_defer_urb(usb_urb_t *u) {
    u->retry_next = retry_urbs;
    retry_urbs = u;
    waitq_wake(&io_wq);
}

static const usb_hcd_ops_t xhci_ops;

/* ------------------------------------------------------------------------- */
/* Registers, memory                                                         */
/* ------------------------------------------------------------------------- */

static inline uint32_t rd32(volatile uint8_t *base, uint32_t off) {
    return *(volatile uint32_t *) (base + off);
}

static inline void wr32(volatile uint8_t *base, uint32_t off, uint32_t v) {
    *(volatile uint32_t *) (base + off) = v;
}

static inline void wr64(volatile uint8_t *base, uint32_t off, uint64_t v) {
    wr32(base, off, (uint32_t) v);
    wr32(base, off + 4, (uint32_t) (v >> 32));
}

static inline volatile uint8_t *ir0(xhci_t *xc) {
    return xc->rt + RT_IR0;
}

static int dma_healthy(xhci_t *xc) {
    return !xc->dead && (!xc->pci->dma_domain || iommu_domain_healthy(xc->pci->dma_domain));
}
static void *xhci_dma_alloc(usb_hcd_t *h,size_t bytes,uint64_t *bus) {
    xhci_t *xc=h->priv;
    if(!dma_healthy(xc)) return NULL;
    return pci_dma_alloc(xc->pci,bytes,(xc->hcc1&1)?~0ULL:0xffffffffULL,bus);
}
static int xhci_dma_free(usb_hcd_t *h,void *cpu,size_t bytes,uint64_t bus) {
    xhci_t *xc=h->priv;
    if(!dma_healthy(xc)) return -EIO;
    int err=pci_dma_free(xc->pci,cpu,bytes,bus);
    if(err) {
        xc->dead=1;
        if(xc->pci->dma_domain) iommu_domain_quarantine(xc->pci->dma_domain);
    }
    return err;
}
static void *dma_page(xhci_t *xc,dma_addr_t *bus) {
    return xhci_dma_alloc(&xc->hcd,PAGE_SIZE,bus);
}

static int can_sleep() {
    return get_cur_thread() != NULL && preemptible();
}

// Sleeps if the scheduler runs, else waits
static void delay_ms(uint32_t ms) {
    if(can_sleep())
        sleep_ms(ms);
    else
        mdelay(ms);
}

// Waits until (reg & mask) == want, at most ms milliseconds
static int wait_reg(volatile uint8_t *base, uint32_t off, uint32_t mask, uint32_t want, uint32_t ms) {
    uint64_t end = clock_ns() + (uint64_t) ms * NSEC_PER_MSEC;
    while((rd32(base, off) & mask) != want) {
        if(clock_ns() > end)
            return 0;
        if(can_sleep())
            sleep_ms(1);
        else
            udelay(50);
    }
    return 1;
}

// Context i of an Input (0 = Input Control, 1 = Slot, 1 + DCI) or Device
// Context (0 = Slot, DCI): 32 or 64 bytes each
static inline uint32_t *ctx(xhci_t *xc, uint8_t *base, int i) {
    return (uint32_t *) (base + i * xc->ctx_size);
}

/* ------------------------------------------------------------------------- */
/* Rings                                                                     */
/* ------------------------------------------------------------------------- */

static void ring_reset(ring_t *r) {
    memset(r->trb, 0, 4096);
    r->trb[RING_TRBS - 1].param = r->phys;
    r->trb[RING_TRBS - 1].control = TRB_TYPE(TRB_LINK) | TRB_TC;
    r->enq = 0;
    r->cycle = 1;
}

static int ring_init(xhci_t *xc,ring_t *r) {
    r->trb = dma_page(xc,&r->phys);
    if(r->trb == NULL)
        return 0;
    ring_reset(r);
    return 1;
}

static ring_t *ring_new(xhci_t *xc) {
    ring_t *r = kmalloc(sizeof(ring_t));
    if(r == NULL)
        return NULL;
    if(!ring_init(xc,r)) {
        kfree(r);
        return NULL;
    }
    return r;
}

/**
 * Puts a TRB on the ring (the cycle bit is written last) and returns its
 * physical address. At the Link TRB the ring wraps and the cycle toggles
 */
static uint64_t ring_push(ring_t *r, uint64_t param, uint32_t status, uint32_t control) {
    volatile xhci_trb_t *t = &r->trb[r->enq];
    uint64_t phys = r->phys + (uint64_t) r->enq * sizeof(xhci_trb_t);
    t->param = param;
    t->status = status;
    asm volatile("" ::: "memory");
    t->control = (control & ~TRB_CYCLE) | r->cycle;
    if(++r->enq == RING_TRBS - 1) {
        // The Link TRB: part of the TD if this one chains
        volatile xhci_trb_t *link = &r->trb[RING_TRBS - 1];
        asm volatile("" ::: "memory");
        link->control = TRB_TYPE(TRB_LINK) | TRB_TC | (control & TRB_CHAIN) | r->cycle;
        r->cycle ^= 1;
        r->enq = 0;
    }
    return phys;
}

static uint64_t ring_enq_phys(ring_t *r) {
    return r->phys + (uint64_t) r->enq * sizeof(xhci_trb_t);
}

/* ------------------------------------------------------------------------- */
/* Events                                                                    */
/* ------------------------------------------------------------------------- */

static void wait_add(xhci_t *xc, wait_t *w) {
    for(int i = 0; i < MAX_WAITS; i++) {
        if(xc->waits[i] == NULL) {
            xc->waits[i] = w;
            return;
        }
    }
    // Can't happen (one command, one TD per endpoint): ends at once
    w->cc = CC_RESOURCE;
    w->done = 1;
}

static void wait_remove(xhci_t *xc, wait_t *w) {
    for(int i = 0; i < MAX_WAITS; i++)
        if(xc->waits[i] == w)
            xc->waits[i] = NULL;
}

static void transfer_event(xhci_t *xc, uint64_t ptr, uint32_t status, uint32_t control) {
    int slot = TRB_GET_SLOT(control), dci = TRB_GET_EP(control);
    int cc = status >> 24;
    uint32_t residual = status & 0xFFFFFF;
    if(control & (1 << 2))
        return;     // Event Data TRB (not used)
    for(int i = 0; i < MAX_WAITS; i++) {
        wait_t *w = xc->waits[i];
        if(w == NULL || w->done || w->slot != slot || w->dci != dci)
            continue;
        int idx = -1;
        for(int k = 0; k < w->n; k++)
            if(w->trb[k] == ptr)
                idx = k;
        if(idx < 0)
            continue;   // an older TD's late event (some controllers report a short TD twice)
        uint32_t before = 0, total = 0;
        for(int k = 0; k < w->n; k++) {
            if(k < idx)
                before += w->len[k];
            total += w->len[k];
        }
        if(cc == CC_SHORT_PACKET) {
            w->bytes = before + (w->len[idx] > residual ? w->len[idx] - residual : 0);
            w->short_seen = 1;
            if(w->control && idx < w->n - 1)
                return;     // the Status stage follows
            w->cc = CC_SUCCESS;
        } else {
            if(!w->short_seen)
                w->bytes = (cc == CC_SUCCESS) ? total - (residual < total ? residual : total)
                                              : before + (w->len[idx] > residual ? w->len[idx] - residual : 0);
            w->cc = cc;
        }
        w->done = 1;
        if(w->urb)
            waitq_wake(&io_wq);
        return;
    }
}

static void command_event(xhci_t *xc, uint64_t ptr, uint32_t status, uint32_t control) {
    for(int i = 0; i < MAX_WAITS; i++) {
        wait_t *w = xc->waits[i];
        if(w && !w->done && w->slot == 0 && w->dci == 0 && w->trb[0] == ptr) {
            w->cc = status >> 24;
            w->event_slot = TRB_GET_SLOT(control);
            w->done = 1;
            return;
        }
    }
}

/**
 * Takes the new events off the Event Ring (xc->lock held)
 */
static void drain(xhci_t *xc) {
    int n = 0;
    while(1) {
        volatile xhci_trb_t *e = &xc->evt[xc->evt_deq];
        uint32_t control = e->control;
        if((control & TRB_CYCLE) != xc->evt_cycle)
            break;
        asm volatile("" ::: "memory");
        uint64_t param = e->param;
        uint32_t status = e->status;
        switch(TRB_GET_TYPE(control)) {
        case TRB_EV_TRANSFER:
            transfer_event(xc, param, status, control);
            break;
        case TRB_EV_COMMAND:
            command_event(xc, param, status, control);
            break;
        case TRB_EV_PORT: {
            int port = (param >> 24) & 0xFF;
            if(port >= 1 && port <= MAX_PORTS)
                __atomic_or_fetch(&xc->port_changed, 1ULL << (port - 1), __ATOMIC_SEQ_CST);
            waitq_wake(&hotplug_wq);
            break;
        }
        case TRB_EV_HOST:
            printk(KERN_WARNING "xHCI: host controller event, code %u\n", status >> 24);
            break;
        }
        xc->events++;
        n++;
        if(++xc->evt_deq == RING_TRBS) {
            xc->evt_deq = 0;
            xc->evt_cycle ^= 1;
        }
    }
    if(n)
        wr64(ir0(xc), IR_ERDP, (xc->evt_phys + xc->evt_deq * sizeof(xhci_trb_t)) | ERDP_EHB);
    if(!xc->dead && (rd32(xc->op, OP_USBSTS) & (STS_HSE | STS_HCE))) {
        printk(KERN_ERR "xHCI: %02x:%02x.%x: the controller stopped (status 0x%x)\n", xc->pci->bus,
               xc->pci->dev, xc->pci->func, rd32(xc->op, OP_USBSTS));
        xc->dead = 1;
    }
}

/**
 * Interrupt (MSI-X entry 0 or MSI): only acknowledged here, the waiters drain
 */
static void xhci_irq(struct regs *r) {
    for(int i = 0; i < nctrls; i++) {
        xhci_t *xc = &ctrls[i];
        if(xc->vector != r->int_no)
            continue;
        xc->irqs++;
        wr32(xc->op, OP_USBSTS, STS_EINT);
        wr32(ir0(xc), IR_IMAN, IMAN_IE | IMAN_IP);
        uint64_t f = spin_lock_irqsave(&xc->lock);
        waitq_wake(&xc->wq);
        spin_unlock_irqrestore(&xc->lock, f);
        waitq_wake(&hotplug_wq);
        waitq_wake(&io_wq);
    }
}

/**
 * Waits until w completes, at most timeout_ms (xc->lock held, taken again
 * on return). Returns the completion code
 */
static int wait_for(xhci_t *xc, wait_t *w, uint32_t timeout_ms, uint64_t *flags) {
    uint64_t end = clock_ns() + (uint64_t) timeout_ms * NSEC_PER_MSEC;
    int polled = !xc->vector;
    while(1) {
        drain(xc);
        if(w->done)
            break;
        if(xc->dead) {
            w->cc = CC_DEAD;
            break;
        }
        if(clock_ns() > end) {
            w->cc = CC_TIMEOUT;
            break;
        }
        if(!can_sleep()) {
            // Boot: no sleeping
            spin_unlock_irqrestore(&xc->lock, *flags);
            udelay(20);
            *flags = spin_lock_irqsave(&xc->lock);
        } else if(polled) {
            spin_unlock_irqrestore(&xc->lock, *flags);
            sleep_ms(1);
            *flags = spin_lock_irqsave(&xc->lock);
        } else {
            waitq_reason("usb");
            // Killed: the TD still runs in the controller, wait for it anyway
            if(waitq_sleep_lock(&xc->wq, 20 * NSEC_PER_MSEC, &xc->lock) < 0)
                polled = 1;
        }
    }
    wait_remove(xc, w);
    return w->cc;
}

/* ------------------------------------------------------------------------- */
/* Commands                                                                  */
/* ------------------------------------------------------------------------- */

/**
 * Runs a command, returns its completion code (slot: the slot id of the event)
 */
static int command(xhci_t *xc, uint64_t param, uint32_t control, int *slot) {
    if(!dma_healthy(xc))
        return CC_DEAD;
    mutex_lock(&xc->cmd_mutex);
    wait_t w;
    memset(&w, 0, sizeof(w));
    w.n = 1;
    uint64_t f = spin_lock_irqsave(&xc->lock);
    w.trb[0] = ring_push(&xc->cmd, param, 0, control);
    wait_add(xc, &w);
    wr32(xc->db, 0, 0);
    int cc = wait_for(xc, &w, CMD_TIMEOUT_MS, &f);
    spin_unlock_irqrestore(&xc->lock, f);
    if(cc == CC_TIMEOUT) {
        // Abort the command; a controller that doesn't answer is given up
        wr64(xc->op, OP_CRCR, CRCR_CA);
        if(!wait_reg(xc->op, OP_CRCR, CRCR_CRR, 0, 1000)) {
            printk(KERN_ERR "xHCI: a command doesn't end, controller disabled\n");
            xc->dead = 1;
        }
        printk(KERN_WARNING "xHCI: command %u timed out\n", TRB_GET_TYPE(control));
    }
    mutex_unlock(&xc->cmd_mutex);
    if(slot)
        *slot = w.event_slot;
    return cc;
}

static int ep_state(slot_t *s, int dci) {
    return ctx(s->xc, s->out, dci)[0] & 7;
}

// The ring of the endpoint continues at its enqueue pointer (the failed TD is skipped)
static int set_dequeue(slot_t *s, int dci) {
    ring_t *r = s->rings[dci];
    return command(s->xc, ring_enq_phys(r) | r->cycle,
                   TRB_TYPE(TRB_SET_DEQ) | TRB_SLOT(s->id) | TRB_EP(dci), NULL);
}

/**
 * After an error or a timeout: the endpoint is halted (stall, transaction
 * error) or still running (timeout). Reset or stop it, then skip the TD
 */
static void ep_recover(slot_t *s, int dci) {
    if(s->udev.gone || s->xc->dead)
        return;
    int st = ep_state(s, dci);
    if(st == EP_STATE_HALTED)
        command(s->xc, 0, TRB_TYPE(TRB_RESET_EP) | TRB_SLOT(s->id) | TRB_EP(dci), NULL);
    else if(st == EP_STATE_RUNNING)
        command(s->xc, 0, TRB_TYPE(TRB_STOP_EP) | TRB_SLOT(s->id) | TRB_EP(dci), NULL);
    st = ep_state(s, dci);
    if(st == EP_STATE_STOPPED || st == EP_STATE_ERROR)
        set_dequeue(s, dci);
}

static int cc_errno(int cc) {
    switch(cc) {
    case CC_SUCCESS:
        return 0;
    case CC_STALL:
        return -EPIPE;
    case CC_TIMEOUT:
        return -ETIMEDOUT;
    case CC_GONE:
        return -ENODEV;
    default:
        return -EIO;
    }
}

/* ------------------------------------------------------------------------- */
/* Transfers                                                                 */
/* ------------------------------------------------------------------------- */

/**
 * Waits for a TD queued on (slot, dci); on an error the endpoint is recovered.
 * Returns the bytes transferred or a negative errno
 */
static int finish_td(slot_t *s, int dci, wait_t *w, uint32_t timeout_ms, uint64_t f) {
    xhci_t *xc = s->xc;
    int cc = wait_for(xc, w, timeout_ms, &f);
    spin_unlock_irqrestore(&xc->lock, f);
    if(cc == CC_SUCCESS)
        return (int) w->bytes;
    if(cc != CC_STALL && cc != CC_GONE && cc != CC_DEAD)
        printk(KERN_WARNING "xHCI: %s endpoint %d: %s (code %d)\n", s->udev.name, dci,
               cc == CC_TIMEOUT ? "timeout" : "error", cc);
    if(cc != CC_GONE && cc != CC_DEAD)
        ep_recover(s, dci);
    return cc_errno(cc);
}

static int xhci_control(usb_device_t *d, const usb_setup_t *setup, void *data) {
    slot_t *s = (slot_t *) d->hc;
    xhci_t *xc = s->xc;
    if(!dma_healthy(xc)) return -EIO;
    uint16_t len = setup->wLength;
    int in = (setup->bmRequestType & USB_DIR_IN) != 0;
    if(d->gone)
        return -ENODEV;
    if(len > 4096)
        return -EINVAL;
    if(len && !in)
        memcpy(s->ctrl, data, len);

    wait_t w;
    memset(&w, 0, sizeof(w));
    w.slot = s->id;
    w.dci = 1;
    w.control = 1;
    ring_t *r = s->rings[1];
    uint64_t sp;
    memcpy(&sp, setup, 8);
    uint64_t f = spin_lock_irqsave(&xc->lock);
    w.trb[w.n] = ring_push(r, sp, 8, TRB_TYPE(TRB_SETUP) | TRB_IDT | (len ? (in ? TRB_TRT_IN : TRB_TRT_OUT) : 0));
    w.len[w.n++] = 0;
    if(len) {
        w.trb[w.n] = ring_push(r, s->ctrl_phys, len, TRB_TYPE(TRB_DATA) | (in ? TRB_DIR_IN | TRB_ISP : 0));
        w.len[w.n++] = len;
    }
    // Status stage: the other direction (IN when there is no data)
    w.trb[w.n] = ring_push(r, 0, 0, TRB_TYPE(TRB_STATUS) | TRB_IOC | ((len && in) ? 0 : TRB_DIR_IN));
    w.len[w.n++] = 0;
    wait_add(xc, &w);
    wr32(xc->db, s->id * 4, 1);
    int n = finish_td(s, 1, &w, CTRL_TIMEOUT_MS, f);
    if(n > 0 && in)
        memcpy(data, s->ctrl, n);
    return n;
}

static int ep_dci(usb_endpoint_t *ep) {
    return (ep->addr & 0xF) * 2 + ((ep->addr & 0x80) ? 1 : 0);
}

static int xhci_bulk(usb_device_t *d, usb_endpoint_t *ep, uint64_t phys, uint32_t len) {
    slot_t *s = (slot_t *) d->hc;
    xhci_t *xc = s->xc;
    if(!dma_healthy(xc)) return -EIO;
    int dci = ep_dci(ep);
    ring_t *r = s->rings[dci];
    if(d->gone)
        return -ENODEV;
    if(r == NULL || len == 0)
        return -EINVAL;
    int in = (ep->addr & 0x80) != 0;
    uint32_t mps = ep->max_packet ? ep->max_packet : 512;

    wait_t w;
    memset(&w, 0, sizeof(w));
    w.slot = s->id;
    w.dci = dci;
    // TRBs may not cross a 64 KB boundary
    uint64_t addr = phys;
    uint32_t left = len;
    while(left && w.n < 4) {
        uint32_t room = 0x10000 - (uint32_t) (addr & 0xFFFF);
        w.len[w.n] = left < room ? left : room;
        addr += w.len[w.n];
        left -= w.len[w.n];
        w.n++;
    }
    if(left)
        return -EINVAL;

    uint64_t f = spin_lock_irqsave(&xc->lock);
    addr = phys;
    uint32_t done = 0;
    for(int k = 0; k < w.n; k++) {
        done += w.len[k];
        uint32_t packets = (len - done + mps - 1) / mps;      // TD Size: packets after this TRB
        if(packets > 31)
            packets = 31;
        uint32_t control = TRB_TYPE(TRB_NORMAL) | (in ? TRB_ISP : 0) | (k < w.n - 1 ? TRB_CHAIN : TRB_IOC);
        w.trb[k] = ring_push(r, addr, w.len[k] | (packets << 17), control);
        addr += w.len[k];
    }
    wait_add(xc, &w);
    wr32(xc->db, s->id * 4, dci);
    return finish_td(s, dci, &w, BULK_TIMEOUT_MS, f);
}

/**
 * The Interval field of an interrupt endpoint: 2^Interval * 125 us. High and
 * SuperSpeed bInterval is already that exponent + 1; full and low speed give
 * milliseconds (the largest power of two not above it, like Linux)
 */
static uint32_t ep_interval(int speed, usb_endpoint_t *ep) {
    int iv = ep->interval;
    if(speed >= USB_SPEED_HIGH || speed == 0) {
        iv = iv < 1 ? 1 : iv > 16 ? 16 : iv;
        return iv - 1;
    }
    if(iv < 1)
        iv = 1;
    int e = 3;      // 1 ms
    while(e < 10 && (1 << (e + 1)) <= iv * 8)
        e++;
    return e;
}

/**
 * Endpoint context i of the Input Context for ep with its new ring
 */
static void fill_ep(slot_t *s, usb_endpoint_t *ep, ring_t *r) {
    int dci = ep_dci(ep);
    uint32_t *c = ctx(s->xc, s->in, dci + 1);
    memset(c, 0, s->xc->ctx_size);
    int in = (ep->addr & 0x80) != 0;
    uint32_t type, interval = 0;
    if(ep->type == USB_EP_INTERRUPT) {
        type = in ? EP_INT_IN : EP_INT_OUT;
        interval = ep_interval(s->udev.speed, ep);
    } else {
        type = in ? EP_BULK_IN : EP_BULK_OUT;
    }
    c[0] = interval << 16;
    c[1] = (3 << 1) | (type << 3) | ((uint32_t) ep->max_burst << 8) | ((uint32_t) ep->max_packet << 16);
    c[2] = (uint32_t) r->phys | 1;
    c[3] = (uint32_t) (r->phys >> 32);
    c[4] = ep->max_packet;      // Average TRB Length (a hint)
    if(ep->type == USB_EP_INTERRUPT)
        c[4] |= ((uint32_t) ep->max_packet * (ep->max_burst + 1u)) << 16;     // Max ESIT Payload
}

// The slot context of the input = the current one, with Context Entries = last
static void copy_slot_ctx(slot_t *s, int last) {
    uint32_t *in = ctx(s->xc, s->in, 1), *out = ctx(s->xc, s->out, 0);
    memcpy(in, out, s->xc->ctx_size);
    int entries = (out[0] >> 27) & 0x1F;
    if(last > entries)
        entries = last;
    in[0] = (in[0] & ~(0x1Fu << 27)) | ((uint32_t) entries << 27);
    in[3] = 0;
}

/**
 * Configure Endpoint for the bulk and interrupt endpoints (isochronous ones
 * aren't supported yet)
 */
static int xhci_add_endpoints(usb_device_t *d, usb_endpoint_t **eps, int n) {
    slot_t *s = (slot_t *) d->hc;
    if(d->gone)
        return -ENODEV;
    memset(s->in, 0, 4096);
    uint32_t *icc = ctx(s->xc, s->in, 0);
    icc[1] = 1;
    int last = 1;
    for(int i = 0; i < n; i++) {
        usb_endpoint_t *ep = eps[i];
        if(ep->type != USB_EP_BULK && ep->type != USB_EP_INTERRUPT)
            continue;
        int dci = ep_dci(ep);
        if(dci < 2 || dci > 31)
            continue;
        if(s->rings[dci] == NULL && (s->rings[dci] = ring_new(s->xc)) == NULL)
            return -ENOMEM;
        ring_reset(s->rings[dci]);
        fill_ep(s, ep, s->rings[dci]);
        icc[1] |= 1u << dci;
        if(dci > last)
            last = dci;
    }
    if(icc[1] == 1)
        return 0;
    copy_slot_ctx(s, last);
    int cc = command(s->xc, s->in_phys, TRB_TYPE(TRB_CONFIG_EP) | TRB_SLOT(s->id), NULL);
    if(cc != CC_SUCCESS) {
        printk(KERN_ERR "xHCI: %s: Configure Endpoint failed (code %d)\n", d->name, cc);
        return -EIO;
    }
    return 0;
}

/**
 * The host side of an endpoint back to the start: halted → Reset Endpoint
 * (sequence number 0) + Set TR Dequeue; else stopped and configured again
 * (drop + add, fresh ring), which also resets the sequence number
 */
static int xhci_reset_endpoint(usb_device_t *d, usb_endpoint_t *ep) {
    slot_t *s = (slot_t *) d->hc;
    int dci = ep_dci(ep);
    if(d->gone)
        return -ENODEV;
    if(dci < 2 || s->rings[dci] == NULL)
        return -EINVAL;
    int st = ep_state(s, dci);
    if(st == EP_STATE_HALTED) {
        command(s->xc, 0, TRB_TYPE(TRB_RESET_EP) | TRB_SLOT(s->id) | TRB_EP(dci), NULL);
        return set_dequeue(s, dci) == CC_SUCCESS ? 0 : -EIO;
    }
    if(st == EP_STATE_RUNNING)
        command(s->xc, 0, TRB_TYPE(TRB_STOP_EP) | TRB_SLOT(s->id) | TRB_EP(dci), NULL);
    memset(s->in, 0, 4096);
    uint32_t *icc = ctx(s->xc, s->in, 0);
    icc[0] = 1u << dci;
    icc[1] = 1 | (1u << dci);
    ring_reset(s->rings[dci]);
    fill_ep(s, ep, s->rings[dci]);
    copy_slot_ctx(s, dci);
    int cc = command(s->xc, s->in_phys, TRB_TYPE(TRB_CONFIG_EP) | TRB_SLOT(s->id), NULL);
    return cc == CC_SUCCESS ? 0 : -EIO;
}

/**
 * Queues an URB: one Normal TRB; its event completes it in the "usb-io" thread
 */
static int xhci_submit(usb_device_t *d, usb_urb_t *u) {
    slot_t *s = (slot_t *) d->hc;
    xhci_t *xc = s->xc;
    if(!dma_healthy(xc)) return -EIO;
    int dci = ep_dci(u->ep);
    ring_t *r = s->rings[dci];
    if(r == NULL || u->len == 0 || u->len > 0x10000 - (u->phys & 0xFFFF))
        return -EINVAL;
    int in = (u->ep->addr & 0x80) != 0;
    uint64_t f = spin_lock_irqsave(&xc->lock);
    // Checked under the lock: port_detach sets gone, then takes it to drop the URBs
    if(d->gone || xc->dead) {
        spin_unlock_irqrestore(&xc->lock, f);
        return -ENODEV;
    }
    wait_t *w = NULL;
    for(int i = 0; i < MAX_ASYNC && w == NULL; i++)
        if(xc->async[i].urb == NULL)
            w = &xc->async[i];
    int room = 0;
    for(int i = 0; i < MAX_WAITS; i++)
        if(xc->waits[i] == NULL)
            room = 1;
    if(w == NULL || !room) {
        spin_unlock_irqrestore(&xc->lock, f);
        return -EBUSY;
    }
    memset(w, 0, sizeof(*w));
    w->urb = u;
    w->s = s;
    w->slot = s->id;
    w->dci = dci;
    w->n = 1;
    w->len[0] = u->len;
    w->trb[0] = ring_push(r, u->phys, u->len, TRB_TYPE(TRB_NORMAL) | TRB_IOC | (in ? TRB_ISP : 0));
    wait_add(xc, w);
    wr32(xc->db, s->id * 4, dci);
    spin_unlock_irqrestore(&xc->lock, f);
    waitq_wake(&io_wq);     // a polled controller: "usb-io" polls faster now
    return 0;
}

static const usb_hcd_ops_t xhci_ops = {
    .dma_alloc=xhci_dma_alloc,
    .dma_free=xhci_dma_free,
    .control = xhci_control,
    .bulk = xhci_bulk,
    .add_endpoints = xhci_add_endpoints,
    .reset_endpoint = xhci_reset_endpoint,
    .submit = xhci_submit,
};

/* ------------------------------------------------------------------------- */
/* Ports and slots                                                           */
/* ------------------------------------------------------------------------- */

static uint32_t portsc(xhci_t *xc, int port) {
    return rd32(xc->op, OP_PORTSC(port));
}

// Writes PORTSC keeping its state: set = the bits to write 1 to
static void portsc_write(xhci_t *xc, int port, uint32_t set) {
    uint32_t v = portsc(xc, port);
    wr32(xc->op, OP_PORTSC(port), (v & (PORT_RO | PORT_RWS)) | set);
}

static int port_usb3(xhci_t *xc, int port) {
    return xc->port_proto[port] == 3;
}

static int default_mps0(int speed) {
    switch(speed) {
    case USB_SPEED_LOW:
    case USB_SPEED_FULL:
        return 8;
    case USB_SPEED_HIGH:
        return 64;
    default:
        return 512;
    }
}

/**
 * Brings an attached port to Enabled: USB2 ports are reset, USB3 ports
 * train the link themselves (a warm reset if it's stuck). Returns the speed, 0
 */
static int port_enable(xhci_t *xc, int port) {
    uint32_t v = portsc(xc, port);
    if(!(v & PORT_CCS))
        return 0;
    if(port_usb3(xc, port)) {
        uint64_t end = clock_ns() + 500 * NSEC_PER_MSEC;
        while(!(portsc(xc, port) & PORT_PED) && clock_ns() < end) {
            int pls = PORT_PLS(portsc(xc, port));
            if(pls == PLS_INACTIVE || pls == PLS_COMPLIANCE) {
                portsc_write(xc, port, PORT_WPR);
                wait_reg(xc->op, OP_PORTSC(port), PORT_PRC, PORT_PRC, 500);
                portsc_write(xc, port, PORT_PRC | PORT_WRC);
            }
            delay_ms(5);
        }
    } else {
        portsc_write(xc, port, PORT_PR);
        if(!wait_reg(xc->op, OP_PORTSC(port), PORT_PRC, PORT_PRC, 500))
            printk(KERN_WARNING "xHCI: port %d: reset doesn't end\n", port);
        portsc_write(xc, port, PORT_PRC);
        delay_ms(10);       // reset recovery (USB 2.0 7.1.7.5)
    }
    v = portsc(xc, port);
    // Change bits of the reset/connection: cleared, the thread has nothing to do
    portsc_write(xc, port, v & PORT_CHANGES);
    if(!(v & PORT_PED) || !(v & PORT_CCS))
        return 0;
    int speed = PORT_SPEED(v);
    return speed ? speed : USB_SPEED_FULL;
}

static void slot_free_mem(slot_t *s) {
    for(int i = 0; i < 32; i++) {
        if(s->rings[i]) {
            (void)xhci_dma_free(&s->xc->hcd,s->rings[i]->trb,PAGE_SIZE,s->rings[i]->phys);
            kfree(s->rings[i]);
        }
    }
    if(s->out)
        (void)xhci_dma_free(&s->xc->hcd,s->out,PAGE_SIZE,s->out_phys);
    if(s->in)
        (void)xhci_dma_free(&s->xc->hcd,s->in,PAGE_SIZE,s->in_phys);
    if(s->ctrl)
        (void)xhci_dma_free(&s->xc->hcd,s->ctrl,PAGE_SIZE,s->ctrl_phys);
    kfree(s);
}

/**
 * Enable Slot + Address Device for the device on port. NULL on failure
 */
static slot_t *slot_create(xhci_t *xc, int port, int speed) {
    int id = 0;
    int cc = command(xc, 0, TRB_TYPE(TRB_ENABLE_SLOT), &id);
    if(cc != CC_SUCCESS || id <= 0 || id > (int) xc->max_slots) {
        printk(KERN_ERR "xHCI: port %d: Enable Slot failed (code %d)\n", port, cc);
        return NULL;
    }
    slot_t *s = kmalloc(sizeof(slot_t));
    if(s == NULL)
        goto disable;
    memset(s, 0, sizeof(*s));
    s->xc = xc;
    s->id = id;
    s->port = port;
    s->out = dma_page(xc,&s->out_phys);
    s->in = dma_page(xc,&s->in_phys);
    s->ctrl = dma_page(xc,&s->ctrl_phys);
    s->rings[1] = ring_new(xc);
    if(s->out == NULL || s->in == NULL || s->ctrl == NULL || s->rings[1] == NULL)
        goto fail;
    xc->dcbaa[id] = s->out_phys;

    usb_device_t *d = &s->udev;
    d->hcd = &xc->hcd;
    d->hc = s;
    d->port = port;
    d->speed = speed;
    d->ctrl_lock = (mutex_t) MUTEX_INIT;
    d->ep0.type = USB_EP_CONTROL;
    d->ep0.max_packet = default_mps0(speed);
    snprintf(d->name, sizeof(d->name), "%d-%d", xc->hcd.index, port);

    // Input: slot + endpoint 0
    uint32_t *icc = ctx(xc, s->in, 0);
    icc[1] = (1 << 0) | (1 << 1);
    uint32_t *sc = ctx(xc, s->in, 1);
    sc[0] = (1u << 27) | ((uint32_t) speed << 20);
    sc[1] = (uint32_t) port << 16;
    uint32_t *ep0 = ctx(xc, s->in, 2);
    ep0[1] = (3 << 1) | (EP_CONTROL << 3) | ((uint32_t) d->ep0.max_packet << 16);
    ep0[2] = (uint32_t) s->rings[1]->phys | 1;
    ep0[3] = (uint32_t) (s->rings[1]->phys >> 32);
    ep0[4] = 8;
    cc = command(xc, s->in_phys, TRB_TYPE(TRB_ADDRESS_DEVICE) | TRB_SLOT(id), NULL);
    if(cc != CC_SUCCESS) {
        printk(KERN_ERR "xHCI: port %d: Address Device failed (code %d)\n", port, cc);
        goto fail;
    }
    xc->slots[id] = s;
    return s;

fail:
    if(command(xc,0,TRB_TYPE(TRB_DISABLE_SLOT)|TRB_SLOT(id),NULL)==CC_SUCCESS) {
        xc->dcbaa[id]=0;
        if(s) slot_free_mem(s);
    } else {
        xc->dead=1;
        if(xc->pci->dma_domain) iommu_domain_quarantine(xc->pci->dma_domain);
        (void)pci_stop_dma_checked(xc->pci);
    }
    return NULL;
disable:
    if(command(xc,0,TRB_TYPE(TRB_DISABLE_SLOT)|TRB_SLOT(id),NULL)!=CC_SUCCESS) {
        xc->dead=1;
        if(xc->pci->dma_domain) iommu_domain_quarantine(xc->pci->dma_domain);
        (void)pci_stop_dma_checked(xc->pci);
    }
    return NULL;
}

/**
 * Endpoint 0's max packet size from the first 8 bytes of the device descriptor
 * (full speed: 8, 16, 32 or 64; SuperSpeed: 2^n)
 */
static int fix_mps0(slot_t *s) {
    usb_device_t *d = &s->udev;
    uint8_t desc[8];
    int n = usb_get_descriptor(d, USB_DT_DEVICE, 0, desc, 8);
    if(n < 8)
        return n < 0 ? n : -EIO;
    uint32_t mps = desc[7];
    if(d->speed >= USB_SPEED_SUPER)
        mps = (mps >= 5 && mps <= 9) ? (1u << mps) : 512;
    if(mps == 0 || mps == d->ep0.max_packet)
        return 0;
    xhci_t *xc = s->xc;
    memset(s->in, 0, 4096);
    ctx(xc, s->in, 0)[1] = 1 << 1;
    uint32_t *ep0 = ctx(xc, s->in, 2);
    memcpy(ep0, ctx(xc, s->out, 1), xc->ctx_size);
    ep0[1] = (ep0[1] & 0xFFFF) | (mps << 16);
    int cc = command(xc, s->in_phys, TRB_TYPE(TRB_EVAL_CONTEXT) | TRB_SLOT(s->id), NULL);
    if(cc != CC_SUCCESS)
        return -EIO;
    d->ep0.max_packet = mps;
    return 0;
}

static int slot_disable(xhci_t *xc,slot_t *s) {
    if(s->disabled) return 0;
    if(command(xc,0,TRB_TYPE(TRB_DISABLE_SLOT)|TRB_SLOT(s->id),NULL)!=CC_SUCCESS) {
        xc->dead=1;
        if(xc->pci->dma_domain) iommu_domain_quarantine(xc->pci->dma_domain);
        (void)pci_stop_dma_checked(xc->pci);
        return -EIO;
    }
    s->disabled=1;
    return 0;
}
static void slot_destroy(xhci_t *xc, slot_t *s, int keep_memory) {
    if(slot_disable(xc,s)) return; /* hardware may still reference every buffer */
    xc->dcbaa[s->id] = 0;
    xc->slots[s->id] = NULL;
    mutex_lock(&ports_mutex);
    if(xc->port_slot[s->port] == s)
        xc->port_slot[s->port] = NULL;
    mutex_unlock(&ports_mutex);
    // A device a class driver took stays referenced (its I/O fails): kept
    if(!keep_memory)
        slot_free_mem(s);
}

/**
 * A device on port: enable the port, give it a slot and an address, then
 * the USB core reads it and looks for a driver
 */
static void port_attach(xhci_t *xc, int port) {
    if(!dma_healthy(xc)) return;
    int speed = port_enable(xc, port);
    if(speed == 0)
        return;
    slot_t *s = slot_create(xc, port, speed);
    if(s == NULL)
        return;
    if(fix_mps0(s) < 0) {
        printk(KERN_WARNING "xHCI: port %d: the device doesn't answer\n", port);
        slot_destroy(xc, s, 0);
        return;
    }
    xc->port_slot[port] = s;
    if(usb_new_device(&s->udev) < 0) {
        slot_destroy(xc, s, 0);
        return;
    }
}

static void port_detach(xhci_t *xc, int port) {
    slot_t *s = xc->port_slot[port];
    if(s == NULL)
        return;
    s->udev.gone = 1;
    // Its URBs are dropped (no complete() for them), its waiters end now
    uint64_t f = spin_lock_irqsave(&xc->lock);
    for(int k = 0; k < MAX_ASYNC; k++) {
        wait_t *w = &xc->async[k];
        if(w->urb && w->s == s) {
            wait_remove(xc, w);
            w->urb = NULL;
        }
    }
    for(int i = 0; i < MAX_WAITS; i++) {
        wait_t *w = xc->waits[i];
        if(w && w->slot == s->id && !w->done) {
            w->cc = CC_GONE;
            w->done = 1;
        }
    }
    waitq_wake(&xc->wq);
    spin_unlock_irqrestore(&xc->lock, f);
    // A complete() of the device that "usb-io" runs right now ends first
    mutex_lock(&io_mutex);
    for(usb_urb_t **p = &retry_urbs; *p;) {
        usb_urb_t *u = *p;
        if(u->dev == &s->udev) {
            *p = u->retry_next;
            u->retry_next = NULL;
        } else {
            p = &u->retry_next;
        }
    }
    mutex_unlock(&io_mutex);
    int keep = s->udev.driver != NULL && s->udev.driver->keeps_device;
    /* Class DMA buffers can only be reclaimed after Disable Slot completes. */
    int disabled=slot_disable(xc,s);
    usb_disconnect(&s->udev);
    if(!disabled) slot_destroy(xc,s,keep);
}

/**
 * A Port Status Change: connected, disconnected (or both, quickly)
 */
static void port_event(xhci_t *xc, int port) {
    uint32_t v = portsc(xc, port);
    portsc_write(xc, port, v & PORT_CHANGES);
    if(xc->port_slot[port] && (!(v & PORT_CCS) || (v & PORT_CSC)))
        port_detach(xc, port);
    if((v & PORT_CCS) && xc->port_slot[port] == NULL && (v & (PORT_CSC | PORT_PED))) {
        delay_ms(100);      // debounce (USB 2.0 7.1.7.3)
        if(portsc(xc, port) & PORT_CCS)
            port_attach(xc, port);
    }
}

/* ------------------------------------------------------------------------- */
/* Controller                                                                */
/* ------------------------------------------------------------------------- */

/**
 * Extended capabilities: the firmware hands the controller over (USB Legacy
 * Support), and which ports are USB 2 and which USB 3 (Supported Protocol)
 */
static void ext_caps(xhci_t *xc) {
    uint32_t off = HCC1_XECP(xc->hcc1) * 4;
    xc->handoff = "no legacy support capability";
    for(int guard = 0; off && guard < 64; guard++) {
        uint32_t v = rd32(xc->cap, off);
        int id = v & 0xFF;
        if(id == XCAP_LEGACY) {
            if(v & LEGACY_BIOS_OWNED) {
                wr32(xc->cap, off, v | LEGACY_OS_OWNED);
                if(wait_reg(xc->cap, off, LEGACY_BIOS_OWNED, 0, 1000)) {
                    xc->handoff = "handed over by the firmware";
                } else {
                    // Firmware that doesn't let go: taken anyway (like Linux)
                    wr32(xc->cap, off, rd32(xc->cap, off) & ~LEGACY_BIOS_OWNED);
                    xc->handoff = "taken from the firmware (it didn't answer)";
                    printk(KERN_WARNING "xHCI: the firmware doesn't hand the controller over, taken anyway\n");
                }
            } else {
                wr32(xc->cap, off, v | LEGACY_OS_OWNED);
                xc->handoff = "not used by the firmware";
            }
            // No more SMIs from the controller
            uint32_t ctl = rd32(xc->cap, off + 4);
            wr32(xc->cap, off + 4, (ctl & LEGACY_DISABLE_SMI) | LEGACY_SMI_EVENTS);
        } else if(id == XCAP_PROTOCOL) {
            int major = v >> 24;
            uint32_t ports = rd32(xc->cap, off + 8);
            int first = ports & 0xFF, count = (ports >> 8) & 0xFF;
            for(int p = first; p < first + count && p <= MAX_PORTS; p++)
                if(p >= 1)
                    xc->port_proto[p] = major;
        }
        uint32_t next = (v >> 8) & 0xFF;
        off = next ? off + next * 4 : 0;
    }
}

/* The controller took its interrupts and rings but doesn't work. With translated
 * DMA that may be the reason: the probe fails, and the PCI code tries once more
 * with direct DMA. Otherwise the controller stays, for the list of devices. */
static int not_started(xhci_t *xc) {
    xc->dead = 1;
    if(!xc->pci->dma_domain)
        return 0;
    wr32(xc->op, OP_USBCMD, rd32(xc->op, OP_USBCMD) & ~(CMD_RUN | CMD_INTE));
    wait_reg(xc->op, OP_USBSTS, STS_HCH, STS_HCH, 100);
    nctrls--;
    return -1;
}

static int setup_controller(pci_dev_t *pci, const pci_id_t *id) {
    (void) id;
    if(nctrls >= MAX_CTRL)
        return -1;
    pci_bar_t *bar = &pci->bar[0];
    if((bar->type != PCI_BAR_MEM32 && bar->type != PCI_BAR_MEM64) || bar->addr == 0) {
        printk(KERN_ERR "xHCI: %02x:%02x.%x: no memory BAR\n", pci->bus, pci->dev, pci->func);
        return -1;
    }
    // D0 (the firmware may have left it powered down)
    uint16_t pm = pci_find_cap(pci, 0x01);
    if(pm) {
        uint16_t pmcsr = pci_config_read16(pci->segment, pci->bus, pci->dev, pci->func, pm + 4);
        if(pmcsr & 3) {
            pci_config_write16(pci->segment, pci->bus, pci->dev, pci->func, pm + 4, pmcsr & ~3);
            mdelay(10);
        }
    }
    uint16_t cmd = pci_config_read16(pci->segment, pci->bus, pci->dev, pci->func, 0x04);
    pci_config_write16(pci->segment, pci->bus, pci->dev, pci->func, 0x04, (cmd | 0x02) & ~0x04);

    xhci_t *xc = &ctrls[nctrls];
    memset(xc, 0, sizeof(*xc));
    xc->pci = pci;
    xc->lock = (spinlock_t) SPINLOCK_INIT("xhci");
    xc->cmd_mutex = (mutex_t) MUTEX_INIT;
    xc->wq = (waitq_t) WAITQ_INIT;
    xc->hcd.ops = &xhci_ops;
    xc->hcd.priv = xc;
    xc->hcd.index = nctrls + 1;
    uint64_t size = bar->size ? bar->size : 0x10000;
    if(size > 0x100000)
        size = 0x100000;
    xc->cap = (volatile uint8_t *) vmm_map_mmio(bar->addr, size, 0);
    if(xc->cap == NULL) {
        printk(KERN_ERR "xHCI: %02x:%02x.%x: registers at 0x%lx can't be mapped\n", pci->bus, pci->dev, pci->func,
               (unsigned long) bar->addr);
        return -1;
    }
    // CAPLENGTH and HCIVERSION read as one dword (some controllers only allow that)
    uint32_t cap0 = rd32(xc->cap, CAP_CAPLENGTH);
    uint32_t caplen = cap0 & 0xFF;
    xc->version = cap0 >> 16;
    uint32_t hcs1 = rd32(xc->cap, CAP_HCSPARAMS1), hcs2 = rd32(xc->cap, CAP_HCSPARAMS2);
    xc->hcc1 = rd32(xc->cap, CAP_HCCPARAMS1);
    xc->op = xc->cap + caplen;
    xc->rt = xc->cap + (rd32(xc->cap, CAP_RTSOFF) & ~0x1Fu);
    xc->db = xc->cap + (rd32(xc->cap, CAP_DBOFF) & ~0x3u);
    xc->max_slots = HCS1_MAX_SLOTS(hcs1) < MAX_SLOTS ? HCS1_MAX_SLOTS(hcs1) : MAX_SLOTS;
    xc->max_ports = HCS1_MAX_PORTS(hcs1) < MAX_PORTS ? HCS1_MAX_PORTS(hcs1) : MAX_PORTS;
    xc->ctx_size = (xc->hcc1 & HCC1_CSZ) ? 64 : 32;
    xc->n_scratch = HCS2_SCRATCH(hcs2);
    if(caplen < 0x20 || xc->max_slots == 0 || xc->max_ports == 0) {
        printk(KERN_ERR "xHCI: %02x:%02x.%x: bad capability registers\n", pci->bus, pci->dev, pci->func);
        return -1;
    }
    if(!(rd32(xc->op, OP_PAGESIZE) & 1)) {
        printk(KERN_ERR "xHCI: the controller doesn't support 4 KB pages\n");
        return -1;
    }

    ext_caps(xc);

    // Stop and reset (the firmware's driver left it running)
    if(!(rd32(xc->op, OP_USBSTS) & STS_HCH)) {
        wr32(xc->op, OP_USBCMD, rd32(xc->op, OP_USBCMD) & ~CMD_RUN);
        if(!wait_reg(xc->op, OP_USBSTS, STS_HCH, STS_HCH, 100)) {
            printk(KERN_WARNING "xHCI: the controller doesn't stop\n");
            return -1;
        }
    }
    wr32(xc->op, OP_USBCMD, CMD_HCRST);
    mdelay(1);
    if(!wait_reg(xc->op, OP_USBCMD, CMD_HCRST, 0, 1000) || !wait_reg(xc->op, OP_USBSTS, STS_CNR, 0, 1000)) {
        printk(KERN_ERR "xHCI: %02x:%02x.%x: reset doesn't end\n", pci->bus, pci->dev, pci->func);
        return -1;
    }

    if(pci_dma_prepare(pci)) return -1;
    // Data structures
    xc->dcbaa = dma_page(xc,&xc->dcbaa_phys);
    xc->evt = dma_page(xc,&xc->evt_phys);
    xc->erst = dma_page(xc,&xc->erst_phys);
    if(xc->dcbaa == NULL || xc->evt == NULL || xc->erst == NULL || !ring_init(xc,&xc->cmd)) {
        printk(KERN_ERR "xHCI: no memory\n");
        return -1;
    }
    if(xc->n_scratch) {
        uint64_t arr_phys;
        uint64_t *arr = dma_page(xc,&arr_phys);
        if(arr == NULL || xc->n_scratch > 512) {
            printk(KERN_ERR "xHCI: %u scratchpad pages: no memory\n", xc->n_scratch);
            return -1;
        }
        for(uint32_t i = 0; i < xc->n_scratch; i++) {
            uint64_t p;
            if(dma_page(xc,&p) == NULL) {
                printk(KERN_ERR "xHCI: %u scratchpad pages: no memory\n", xc->n_scratch);
                return -1;
            }
            arr[i] = p;
        }
        xc->dcbaa[0] = arr_phys;
    }
    // Before the addresses: a write of ERSTBA makes the controller read the table
    if(pci_enable_busmaster(pci)) return -1;
    wr32(xc->op, OP_CONFIG, (rd32(xc->op, OP_CONFIG) & ~0xFFu) | xc->max_slots);
    wr64(xc->op, OP_DCBAAP, xc->dcbaa_phys);
    wr64(xc->op, OP_CRCR, xc->cmd.phys | CRCR_RCS);
    wr32(xc->op, OP_DNCTRL, 0);

    // Event Ring: one segment, interrupter 0
    xc->erst[0] = xc->evt_phys;
    xc->erst[1] = RING_TRBS;
    xc->evt_cycle = 1;
    wr32(ir0(xc), IR_ERSTSZ, 1);
    wr64(ir0(xc), IR_ERDP, xc->evt_phys);
    wr64(ir0(xc), IR_ERSTBA, xc->erst_phys);
    wr32(ir0(xc), IR_IMOD, 160);        // at most one interrupt per 40 us

    // Interrupts: MSI-X entry 0 (or MSI) with the APIC, otherwise polled
    uint8_t vector = irq_alloc_vector();
    if(vector && pci_enable_msix(pci, 0, vector) == 0) {
        xc->msix = 1;
        xc->vector = vector;
    } else if(vector && pci_enable_msi(pci, vector) == 0) {
        xc->vector = vector;
    }
    if(xc->vector) {
        install_ir(xc->vector, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &xhci_irq);
        irq_set_name(xc->vector, "xHCI");
        wr32(ir0(xc), IR_IMAN, IMAN_IE | IMAN_IP);
    }
    nctrls++;

    wr32(xc->op, OP_USBCMD, CMD_RUN | (xc->vector ? CMD_INTE : 0) | CMD_HSEE);
    if(!wait_reg(xc->op, OP_USBSTS, STS_HCH, 0, 100)) {
        printk(KERN_ERR "xHCI: %02x:%02x.%x: the controller doesn't start\n", pci->bus, pci->dev, pci->func);
        return not_started(xc);
    }
    // The rings work?
    int cc = command(xc, 0, TRB_TYPE(TRB_NOOP_CMD), NULL);
    if(cc != CC_SUCCESS) {
        printk(KERN_ERR "xHCI: %02x:%02x.%x: no answer to a command (code %d), controller disabled\n",
               pci->bus, pci->dev, pci->func, cc);
        return not_started(xc);
    }
    printk("xHCI: %02x:%02x.%x: version %x.%02x, %u ports, %u slots, %u byte contexts, %u scratchpad pages, %s; %s\n",
           pci->bus, pci->dev, pci->func, xc->version >> 8, xc->version & 0xFF, xc->max_ports, xc->max_slots,
           xc->ctx_size, xc->n_scratch, xc->msix ? "MSI-X" : xc->vector ? "MSI" : "polled", xc->handoff);
    return 0;
}

/**
 * The ports at boot: power, wait for the links, then every connected port
 */
static void scan_ports(xhci_t *xc) {
    if(xc->dead)
        return;
    if(xc->hcc1 & HCC1_PPC) {
        int powered = 0;
        for(uint32_t p = 1; p <= xc->max_ports; p++) {
            if(!(portsc(xc, p) & PORT_PP)) {
                portsc_write(xc, p, PORT_PP);
                powered = 1;
            }
        }
        if(powered)
            mdelay(20);
    }
    // USB 3 links train after the reset (a port in Polling has a device that
    // isn't connected yet: up to 1 s more); connections debounce 100 ms
    mdelay(150);
    for(int waited = 0; waited < 1000; waited += 10) {
        int training = 0;
        for(uint32_t p = 1; p <= xc->max_ports; p++)
            if(port_usb3(xc, p) && PORT_PLS(portsc(xc, p)) == PLS_POLLING)
                training = 1;
        if(!training)
            break;
        mdelay(10);
    }
    for(uint32_t p = 1; p <= xc->max_ports; p++) {
        if(portsc(xc, p) & PORT_CCS)
            port_attach(xc, p);
        else
            portsc_write(xc, p, portsc(xc, p) & PORT_CHANGES);
    }
}

static const char *pls_name(int pls) {
    static const char *names[16] = {"U0", "U1", "U2", "U3", "Disabled", "RxDetect", "Inactive", "Polling",
                                    "Recovery", "HotReset", "Compliance", "Test", "?", "?", "?", "Resume"};
    return names[pls & 15];
}

// The devices at the ports are records of their own (usb_devices_list)
static void inspect(pci_dev_t *pci, props_t *p) {
    xhci_t *xc = ctrls;
    while(xc < ctrls + nctrls && xc->pci != pci)
        xc++;
    if(xc == ctrls + nctrls)
        return;
    prop_number(p, "controller", (uint64_t) xc->hcd.index);
    prop_flag(p, "works", !xc->dead);
    prop_text(p, "version", "%x.%02x", xc->version >> 8, xc->version & 0xFF);
    prop_number(p, "ports", xc->max_ports);
    prop_number(p, "slots", xc->max_slots);
    prop_number(p, "context size", xc->ctx_size);
    prop_number(p, "scratchpad pages", xc->n_scratch);
    prop_text(p, "firmware", "%s", xc->handoff);
    prop_interrupts(p, xc->msix ? "MSI-X" : "MSI", xc->vector, xc->irqs);
    prop_number(p, "events", xc->events);
    prop_hex(p, "USBSTS", rd32(xc->op, OP_USBSTS));
    for(uint32_t port = 1; port <= xc->max_ports; port++) {
        uint32_t v = portsc(xc, port);
        prop_part(p, "port %u", port);
        prop_text(p, "protocol", "USB%c", xc->port_proto[port] == 3 ? '3' : '2');
        prop_flag(p, "connected", (v & PORT_CCS) != 0);
        prop_flag(p, "enabled", (v & PORT_PED) != 0);
        prop_text(p, "link", "%s", pls_name(PORT_PLS(v)));
        if(v & PORT_CCS)
            prop_text(p, "speed", "%s", usb_speed_name(PORT_SPEED(v)));
        prop_flag(p, "power", (v & PORT_PP) != 0);
        prop_flag(p, "over-current", (v & PORT_OCA) != 0);
        prop_hex(p, "PORTSC", v);
    }
}

static const pci_id_t xhci_ids[] = {
    PCI_CLASS_ID(0x0C, 0x03, 0x30),
    PCI_ID_END
};

static pci_driver_t xhci_driver = {
    .name = "xhci",
    .ids = xhci_ids,
    .probe = setup_controller,
    .inspect = inspect,
};

void xhci_init() {
    pci_register_driver(&xhci_driver);
    for(int i = 0; i < nctrls; i++)
        scan_ports(&ctrls[i]);
}

/**
 * The "usb" kernel thread: Port Status Change events (devices plugged in and
 * out after boot); with polled controllers it also drains their events
 */
void xhci_hotplug_main() {
    while(1) {
        uint32_t seq = waitq_seq(&hotplug_wq);
        int polled = 0;
        for(int i = 0; i < nctrls; i++) {
            xhci_t *xc = &ctrls[i];
            if(xc->dead)
                continue;
            if(!xc->vector)
                polled = 1;
            uint64_t f = spin_lock_irqsave(&xc->lock);
            drain(xc);
            spin_unlock_irqrestore(&xc->lock, f);
            uint64_t changed = __atomic_exchange_n(&xc->port_changed, 0, __ATOMIC_SEQ_CST);
            for(uint32_t p = 1; p <= xc->max_ports; p++)
                if(changed & (1ULL << (p - 1)))
                    port_event(xc, p);
        }
        uint64_t f = irq_save();
        waitq_reason("usb-hotplug");
        waitq_sleep_seq(&hotplug_wq, seq, (polled ? 100 : 2000) * NSEC_PER_MSEC);
        irq_restore(f);
    }
}

/**
 * The "usb-io" kernel thread: completes the URBs. It drains every controller
 * (a polled one every 1 ms while it has URBs queued), then calls complete() of
 * the finished ones outside the controller's lock, with io_mutex held; after
 * an error the endpoint is recovered first
 */
void xhci_io_main() {
    typedef struct {
        usb_urb_t *u;
        slot_t *s;
        int dci, cc;
        uint32_t bytes;
    } finished_t;
    static finished_t done[MAX_ASYNC];
    while(1) {
        uint32_t seq = waitq_seq(&io_wq);
        int poll_fast = 0;
        mutex_lock(&io_mutex);
        for(usb_urb_t **p = &retry_urbs; *p;) {
            usb_urb_t *u = *p;
            int r = usb_submit(u);
            if(r == -EBUSY) {
                p = &u->retry_next;
                continue;
            }
            *p = u->retry_next;
            u->retry_next = NULL;
            if(r < 0 && r != -ENODEV)
                printk(KERN_WARNING "xHCI: %s: deferred URB failed (%d)\n", u->dev->name, r);
        }
        int retry_pending = retry_urbs != NULL;
        for(int i = 0; i < nctrls; i++) {
            xhci_t *xc = &ctrls[i];
            int n = 0;
            uint64_t f = spin_lock_irqsave(&xc->lock);
            if(!xc->dead)
                drain(xc);
            for(int k = 0; k < MAX_ASYNC; k++) {
                wait_t *w = &xc->async[k];
                if(w->urb == NULL)
                    continue;
                if(!w->done && xc->dead) {
                    w->cc = CC_DEAD;
                    w->done = 1;
                }
                if(!w->done) {
                    if(!xc->vector)
                        poll_fast = 1;
                    continue;
                }
                done[n].u = w->urb;
                done[n].s = w->s;
                done[n].dci = w->dci;
                done[n].cc = w->cc;
                done[n].bytes = w->bytes;
                n++;
                wait_remove(xc, w);
                w->urb = NULL;
            }
            spin_unlock_irqrestore(&xc->lock, f);
            for(int k = 0; k < n; k++) {
                finished_t *e = &done[k];
                int status = (int) e->bytes;
                if(e->cc != CC_SUCCESS) {
                    if(e->cc != CC_STALL && e->cc != CC_DEAD)
                        printk(KERN_DEBUG "xHCI: %s endpoint %d: error (code %d)\n", e->s->udev.name, e->dci, e->cc);
                    if(e->cc != CC_DEAD)
                        ep_recover(e->s, e->dci);
                    status = cc_errno(e->cc);
                }
                e->u->complete(e->u, status);
            }
        }
        mutex_unlock(&io_mutex);
        uint64_t f = irq_save();
        waitq_reason("usb-io");
        waitq_sleep_seq(&io_wq, seq, (poll_fast ? 1 : retry_pending ? 10 : 1000) * NSEC_PER_MSEC);
        irq_restore(f);
    }
}

int xhci_count() {
    return nctrls;
}

void usb_devices_list(info_buf_t *b) {
    mutex_lock(&ports_mutex);
    for(int i = 0; i < nctrls; i++)
        for(uint32_t port = 1; port <= ctrls[i].max_ports; port++)
            if(ctrls[i].port_slot[port])
                usb_device_info(b, &ctrls[i].port_slot[port]->udev);
    mutex_unlock(&ports_mutex);
}
