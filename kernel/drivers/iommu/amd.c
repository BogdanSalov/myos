/* AMD IOMMU: start, device table, commands and events. A started unit lets
 * every requester through until a domain is attached to it.
 * AMD publication 48882, sections 2.2.2 and 2.4, MMIO register definitions.
 */
#include <drivers/iommu.h>
#include <drivers/dma_mem.h>
#include <drivers/pci.h>
#include <arch/x86_64/clock.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <kmsg.h>
#include <proc/spinlock.h>
#include <shared/errno.h>
#include "amd_control.h"

#define DEV_BASE 0x0000
#define CMD_BASE 0x0008
#define EVT_BASE 0x0010
#define CONTROL  0x0018
#define EFR      0x0030
#define CMD_HEAD 0x2000
#define CMD_TAIL 0x2008
#define EVT_HEAD 0x2010
#define EVT_TAIL 0x2018
#define STATUS   0x2020
#define EN       (1ULL << 0)
#define EVT_EN   (1ULL << 2)
#define CMD_EN   (1ULL << 12)
#define COHERENT (1ULL << 10)
#define RUN_MASK AMD_IOMMU_LEGACY_RUN
#define RING_LEN PAGE_SIZE
#define DTE_LEN  (65536u * 32u)
#define RING_ENCODING (8ULL << 56)
#define INV_ALL  (8u << 28)
#define INV_DOMAIN (3u << 28)
#define INV_DOMAIN_ALL 0x7ffffffffffff003ULL
#define WAIT_CMD (1u << 28)
#define IA       (1ULL << 6)

typedef struct {
    volatile uint8_t *regs;
    void *table, *cmd, *evt, *sem;
    dma_addr_t table_pa, cmd_pa, evt_pa, sem_pa;
    uint32_t tail;
    uint64_t seq;
    uint64_t overflows;
    int active, log_failed;
    int command_failed;
} amd_unit_t;

static amd_unit_t instances[IOMMU_MAX_UNITS];
static spinlock_t event_lock = SPINLOCK_INIT("iommu-events");

static uint64_t read_reg(amd_unit_t *a, unsigned off) {
    return *(volatile uint64_t *)(a->regs + off);
}
static void write_reg(amd_unit_t *a, unsigned off, uint64_t v) {
    *(volatile uint64_t *)(a->regs + off) = v;
}
static int wait_status(amd_unit_t *a, uint64_t mask, uint64_t value) {
    uint64_t start = clock_ns();
    for(unsigned i = 0; i < 1000000; i++) {
        if((read_reg(a, STATUS) & mask) == value)
            return 0;
        if(clock_ns() - start >= 100 * NSEC_PER_MSEC)
            break;
        asm volatile("pause");
    }
    return -1;
}
static int submit(amd_unit_t *a, const uint32_t words[4]) {
    uint32_t next = (a->tail + 16) % RING_LEN;
    uint64_t head = read_reg(a, CMD_HEAD);
    if(head == RING_LEN)
        head = 0; /* QEMU shows the end of the ring before it wraps */
    if(__atomic_load_n(&a->command_failed,__ATOMIC_ACQUIRE) ||
       head >= RING_LEN || (head & 15) || next == head)
        return -1;
    memcpy((uint8_t *)a->cmd + a->tail, words, 16);
    dma_wmb();
    a->tail = next;
    write_reg(a, CMD_TAIL, next);
    return 0;
}
static int complete(amd_unit_t *a) {
    uint64_t seq = ++a->seq;
    uint32_t wait[4] = {(uint32_t)a->sem_pa | 1u, /* completion store; no optional flush flag */
        (uint32_t)(a->sem_pa >> 32) | WAIT_CMD,
        (uint32_t)seq, (uint32_t)(seq >> 32)};
    if(submit(a, wait)) {
        __atomic_store_n(&a->command_failed,1,__ATOMIC_RELEASE);
        return -1;
    }
    uint64_t start = clock_ns();
    for(unsigned i = 0; i < 1000000; i++) {
        if(__atomic_load_n(&a->command_failed,__ATOMIC_ACQUIRE)) break;
        if(*(volatile uint64_t *)a->sem == seq) {
            dma_rmb();
            return 0;
        }
        if(clock_ns() - start >= 100 * NSEC_PER_MSEC)
            break;
        asm volatile("pause");
    }
    __atomic_store_n(&a->command_failed,1,__ATOMIC_RELEASE);
    return -1;
}

static int invalidate_all(amd_unit_t *a) {
    const uint32_t inv[4] = {0, INV_ALL, 0, 0};
    if(submit(a,inv) || complete(a)) {
        __atomic_store_n(&a->command_failed,1,__ATOMIC_RELEASE);
        return -EIO;
    }
    return 0;
}
static int invalidate_domain(amd_unit_t *a, unsigned did) {
    /* Whole-domain invalidation including intermediate table-walk cache. */
    const uint32_t inv[4] = {0, INV_DOMAIN | did,
        (uint32_t)INV_DOMAIN_ALL, (uint32_t)(INV_DOMAIN_ALL >> 32)};
    if(submit(a,inv) || complete(a)) {
        __atomic_store_n(&a->command_failed,1,__ATOMIC_RELEASE);
        return -EIO;
    }
    return 0;
}

static void free_unpublished(amd_unit_t *a) {
    dma_free_coherent(a->table, DTE_LEN);
    dma_free_coherent(a->cmd, RING_LEN);
    dma_free_coherent(a->evt, RING_LEN);
    dma_free_coherent(a->sem, PAGE_SIZE);
    a->table = a->cmd = a->evt = a->sem = NULL;
}

void iommu_amd_probe(iommu_unit_t *u, unsigned index, int enable) {
    amd_unit_t *a = &instances[index];
    a->regs = vmm_map_mmio(u->base, 3 * PAGE_SIZE, 0);
    if(!a->regs) {
        u->state = IOMMU_FAILED;
        return;
    }
    uint64_t control = read_reg(a, CONTROL);
    if(control == ~0ULL) {
        u->state = IOMMU_FAILED;
        return;
    }
    u->cap = control;
    /* Block types 11h and 40h exist only for units with the extended feature
     * register; with 10h the capability of the PCI function tells. */
    if(u->type != 0x10 || (u->capability >= 0x40 &&
       (pci_config_read32(u->segment, u->requester >> 8, (u->requester >> 3) & 31,
                          u->requester & 7, u->capability) & (1u << 27))))
        u->ecap = read_reg(a, EFR);
    /* A disabled remapper can retain firmware PPR policy (including the
     * reset-default Block StopMark bit). Do not mistake it for active DMA. */
    uint64_t status=read_reg(a,STATUS);
    uint64_t passive=amd_iommu_passive_control(u->ecap);
    if(status==~0ULL){u->state=IOMMU_FAILED;return;}
    if(!amd_iommu_control_idle(control,status,u->ecap)) {
        printk(KERN_INFO "iommu: AMD-Vi ownership blocked ctrl=0x%lx status=0x%lx unsupported=0x%lx\n",
               control,status,control&~passive);
        u->state = IOMMU_FIRMWARE_ACTIVE;
        return;
    }
    if(!enable)
        return;
    printk(KERN_INFO "iommu: AMD-Vi inactive ctrl=0x%lx status=0x%lx; acquiring legacy remapper\n",control,status);
    if(u->host_disabled || u->ecap==~0ULL || !(u->ecap & IA) ||
       (u->ecap & (1ULL << 63))) {
        printk(KERN_INFO "iommu: AMD-Vi unsupported type=0x%x HATDIS=%u EFR=0x%lx\n",
               (unsigned)u->type,(unsigned)u->host_disabled,u->ecap);
        /* Require invalidate-all; no SNP takeover. */
        u->state = IOMMU_UNSUPPORTED;
        return;
    }
    /* Coherent is a software-controlled setting, not a capability bit.
     * Enable it on an inactive unit before publishing any DMA tables. */
    uint64_t start=amd_iommu_start_control(control,u->flags);
    if(control!=start){
        write_reg(a,CONTROL,start);
        uint64_t got=read_reg(a,CONTROL);
        if(!(got&COHERENT)){
            write_reg(a,CONTROL,control);
            u->state=IOMMU_FAILED;
            printk(KERN_WARNING "iommu: AMD-Vi coherent enable failed\n");
            return;
        }
        start=got; /* a unit may not have all of the HyperTransport settings */
    }
    a->table = dma_alloc_coherent(DTE_LEN, 0xffffffffULL, &a->table_pa);
    a->cmd = dma_alloc_coherent(RING_LEN, 0xffffffffULL, &a->cmd_pa);
    a->evt = dma_alloc_coherent(RING_LEN, 0xffffffffULL, &a->evt_pa);
    a->sem = dma_alloc_coherent(PAGE_SIZE, 0xffffffffULL, &a->sem_pa);
    if(!a->table || !a->cmd || !a->evt || !a->sem) {
        printk(KERN_ERR "iommu: AMD-Vi control allocation failed DTE=%d CMD=%d EVT=%d SEM=%d\n",
            !!a->table,!!a->cmd,!!a->evt,!!a->sem);
        free_unpublished(a);
        write_reg(a,CONTROL,control);
        u->state = IOMMU_FAILED;
        return;
    }
    /* All-zero DTE: V=IV=0, no translation or interrupt remapping.
     * Cover all 65536 requester IDs, including aliases not yet resolved. */
    dma_wmb();
    write_reg(a, DEV_BASE, a->table_pa | (DTE_LEN / PAGE_SIZE - 1));
    write_reg(a, CMD_BASE, a->cmd_pa | RING_ENCODING);
    write_reg(a, EVT_BASE, a->evt_pa | RING_ENCODING);
    write_reg(a, CMD_HEAD, 0);
    write_reg(a, CMD_TAIL, 0);
    write_reg(a, EVT_HEAD, 0);
    write_reg(a, EVT_TAIL, 0);
    write_reg(a, STATUS, 7); /* clear stale W1C completion/event flags */
    uint64_t configured=start|CMD_EN|EVT_EN|EN;
    write_reg(a,CONTROL,configured);
    const char *stage=NULL;
    if((read_reg(a,CONTROL)&configured)!=configured)stage="CONTROL readback";
    else if(wait_status(a,RUN_MASK,RUN_MASK))stage="command/event run";
    else if(read_reg(a,STATUS)&AMD_IOMMU_OTHER_RUN)stage="unexpected log active";
    else if(invalidate_all(a))stage="initial invalidate-all";
    if(stage) {
        printk(KERN_ERR "iommu: AMD-Vi failed at %s head=0x%lx tail=0x%lx seq=%lu completed=%lu\n",
            stage,read_reg(a,CMD_HEAD),read_reg(a,CMD_TAIL),a->seq,*(volatile uint64_t *)a->sem);
        printk(KERN_WARNING "iommu: AMD-Vi startup failed ctrl=0x%lx status=0x%lx\n",read_reg(a,CONTROL),read_reg(a,STATUS));
        write_reg(a, CONTROL, control);
        if(wait_status(a, RUN_MASK, 0) || (read_reg(a, CONTROL) & EN))
            printk(KERN_ERR "iommu: AMD-Vi disable not confirmed at 0x%lx\n", u->base);
        /* Published pages are never freed, even after a timeout. */
        u->state = IOMMU_FAILED;
        return;
    }
    a->active = 1;
    u->state = IOMMU_PASSTHROUGH;
    printk(KERN_INFO "iommu: AMD-Vi legacy remapper ready ctrl=0x%lx status=0x%lx\n",read_reg(a,CONTROL),read_reg(a,STATUS));
}

/* A full log stops taking events, translation goes on. Start it again as the
 * specification wants it: off, wait, clear the overflow, on. */
static int restart_log(amd_unit_t *a) {
    uint64_t control = read_reg(a, CONTROL);
    write_reg(a, CONTROL, control & ~EVT_EN);
    if(wait_status(a, 1ULL << 3, 0))
        return -1;
    write_reg(a, EVT_HEAD, 0);
    write_reg(a, EVT_TAIL, 0);
    write_reg(a, STATUS, 1);
    write_reg(a, CONTROL, control | EVT_EN);
    return wait_status(a, 1ULL << 3, 1ULL << 3);
}

/* Called by the worker and by drivers that wait for their DMA. At most one
 * full log per call; raw event fields for all event types. */
void iommu_amd_poll(void) {
    uint64_t f = spin_lock_irqsave(&event_lock);
    for(unsigned i = 0; i < IOMMU_MAX_UNITS; i++) {
        amd_unit_t *a = &instances[i];
        if(!a->active || a->log_failed)
            continue;
        uint64_t head = read_reg(a, EVT_HEAD), tail = read_reg(a, EVT_TAIL);
        if(head >= RING_LEN || tail >= RING_LEN || ((head | tail) & 15)) {
            a->log_failed=1;
            iommu_fault_overflow(i);
            printk(KERN_ERR "iommu: invalid AMD event pointers unit=%u head=0x%lx tail=0x%lx\n",i,head,tail);
            continue;
        }
        for(unsigned n = 0; head != tail && n < RING_LEN / 16; n++) {
            volatile uint32_t *p = (volatile uint32_t *)((uint8_t *)a->evt + head);
            dma_rmb();
            uint32_t w1 = p[1];
            if(!(w1 >> 28))
                break; /* hardware has not published the event yet */
            uint32_t w0 = p[0], w2 = p[2], w3 = p[3];
            p[0] = p[1] = p[2] = p[3] = 0;
            head = (head + 16) % RING_LEN;
            dma_wmb();
            write_reg(a, EVT_HEAD, head);
            unsigned type = w1 >> 28;
            if(type == 5 || type == 6 || type == 7)
                __atomic_store_n(&a->command_failed,1,__ATOMIC_RELEASE);
            /* Command errors carry no device ID: don't blame requester 0. */
            /* 1, 3, 4: the hardware can't use the tables of this requester; 2, 8:
             * it refused an access. */
            if(type == 5 || type == 6 ||
               iommu_fault_record(i, (uint16_t)w0, type, ((uint64_t)w3 << 32) | w2,
                                  type == 1 || type == 3 || type == 4))
                printk(KERN_WARNING "iommu: AMD event unit=%u type=%u rid=%04x domain=%04x addr=0x%lx raw=%08x %08x\n",
                       i, w1 >> 28, w0 & 0xffff, w1 & 0xffff, ((uint64_t)w3 << 32) | w2, w0, w1);
        }
        if(read_reg(a, STATUS) & 1) {
            iommu_fault_overflow(i);
            if(!a->overflows++)
                printk(KERN_WARNING "iommu: AMD event log overflow unit=%u, events were lost\n", i);
            if(restart_log(a)) {
                a->log_failed = 1;
                printk(KERN_ERR "iommu: AMD event log unit=%u doesn't start again\n", i);
            }
        }
    }
    spin_unlock_irqrestore(&event_lock, f);
}

/* Expose asynchronous command-buffer failure to domain health checks. */
int iommu_amd_status(unsigned index) {
    if(index>=IOMMU_MAX_UNITS || !instances[index].active ||
       __atomic_load_n(&instances[index].command_failed,__ATOMIC_ACQUIRE))return -EIO;
    return 0;
}

/* Legacy DTE host translation; no device TLB, guest translation or interrupt
 * remapping. V is published last, and the old domain is flushed before reuse.
 * All modifications to a live requester require it to be quiescent. */
int iommu_amd_context(unsigned index, uint16_t rid, uint64_t root, unsigned did, unsigned flags, int change) {
    amd_unit_t *a = &instances[index];
    if(!a->active || __atomic_load_n(&a->command_failed,__ATOMIC_ACQUIRE))
        return -EIO;
    if(change) {
        volatile uint64_t *e = (volatile uint64_t *)a->table + (unsigned)rid * 4;
        /* V=TV=1 and IR=IW=0 blocks DMA during context replacement. */
        e[0] = 3;
        dma_wmb();
        if(invalidate_all(a))
            return -EIO;
        uint64_t policy1, policy2;
        amd_iommu_device_policy(flags, &policy1, &policy2);
        e[1] = root ? did | policy1 : 0;
        e[2] = root ? policy2 : 0;
        e[3] = 0;
        dma_wmb();
        e[0] = root ? root | (4ULL << 9) | (3ULL << 61) | 3 :
            (iommu_dma_strict() ? 3ULL : 0ULL);
    }
    dma_wmb();
    return change ? invalidate_all(a) : invalidate_domain(a, did);
}
