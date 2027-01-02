/*
 * PCI and PCI Express
 *
 *  - configuration space through the I/O ports 0xCF8/0xCFC (256 bytes, segment 0)
 *    or, if the ACPI MCFG table gives one, through ECAM (memory mapped, 4KB per
 *    function, every segment). ECAM is mapped uncached, one bus (1MB) at a time
 *  - the buses are walked from the host bridges through the PCI-to-PCI bridges
 *  - the size of every BAR is measured once at boot (decoding off meanwhile)
 *  - what the configuration space means is for lspci to tell: programs read it
 *    from /dev/pci
 */

#include <kmsg.h>
#include <proc/spinlock.h>
#include <mm/memory.h>
#include <shared/string.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <drivers/io.h>
#include <drivers/pci.h>
#include <drivers/iommu.h>
#include <drivers/acpi.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/clock.h>
#include <proc/mutex.h>
#include <proc/waitq.h>
#include <boot_info.h>
#include <fs/textbuf.h>

static pci_dev_t devices[PCI_MAX_DEVICES];
static int ndevices = 0;

int pci_count() {
    return ndevices;
}

pci_dev_t *pci_get(int index) {
    return (index >= 0 && index < ndevices) ? &devices[index] : NULL;
}

void pci_dev_name(const pci_dev_t *d, char *out, int len) {
    int n = d->segment ? snprintf(out, len, "%04x:", d->segment) : 0;
    snprintf(out + n, len - n, "%02x:%02x.%x", d->bus, d->dev, d->func);
}

pci_dev_t *pci_find_class(uint8_t class_code, uint8_t subclass, int from) {
    for(int i = (from < 0) ? 0 : from; i < ndevices; i++)
        if(devices[i].class_code == class_code && devices[i].subclass == subclass)
            return &devices[i];
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* Configuration space                                                       */
/* ------------------------------------------------------------------------- */

// ECAM: the 1MB of every bus is mapped the first time it is used
static uint8_t *ecam_bus[ACPI_MAX_ECAM][256];

/**
 * ECAM address of a register, NULL if this segment/bus has no ECAM
 */
static volatile uint8_t *ecam_addr(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off) {
    acpi_info_t *a = acpi_get_info();
    for(int i = 0; i < a->necam; i++) {
        if(a->ecam_segment[i] != seg || bus < a->ecam_start[i] || bus > a->ecam_end[i])
            continue;
        if(ecam_bus[i][bus] == NULL) {
            uint64_t phys = a->ecam_base[i] + ((uint64_t) (bus - a->ecam_start[i]) << 20);
            ecam_bus[i][bus] = (uint8_t *) vmm_map_mmio(phys, 1 << 20, 0);
            if(ecam_bus[i][bus] == NULL)
                return NULL;
        }
        return ecam_bus[i][bus] + ((uint32_t) dev << 15) + ((uint32_t) func << 12) + (off & 0xFFF);
    }
    return NULL;
}

static uint32_t port_address(uint8_t bus, uint8_t dev, uint8_t func, uint16_t off) {
    return 0x80000000u | ((uint32_t) bus << 16) | ((uint32_t) (dev & 31) << 11) |
           ((uint32_t) (func & 7) << 8) | (off & 0xFC);
}

static spinlock_t pci_lock = SPINLOCK_INIT("pci config");

uint32_t pci_config_read32(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off) {
    off &= ~3;
    volatile uint8_t *e = ecam_addr(seg, bus, dev, func, off);
    if(e)
        return *(volatile uint32_t *) e;
    if(seg != 0 || off >= 256)
        return 0xFFFFFFFF;
    uint64_t flags = spin_lock_irqsave(&pci_lock);    // the address and data ports are one operation
    outportl(0xCF8, port_address(bus, dev, func, off));
    uint32_t v = inportl(0xCFC);
    spin_unlock_irqrestore(&pci_lock, flags);
    return v;
}

uint16_t pci_config_read16(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off) {
    return pci_config_read32(seg, bus, dev, func, off) >> ((off & 2) * 8);
}

uint8_t pci_config_read8(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off) {
    return pci_config_read32(seg, bus, dev, func, off) >> ((off & 3) * 8);
}

void pci_config_write32(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off, uint32_t v) {
    off &= ~3;
    volatile uint8_t *e = ecam_addr(seg, bus, dev, func, off);
    if(e) {
        *(volatile uint32_t *) e = v;
        return;
    }
    if(seg != 0 || off >= 256)
        return;
    uint64_t flags = spin_lock_irqsave(&pci_lock);
    outportl(0xCF8, port_address(bus, dev, func, off));
    outportl(0xCFC, v);
    spin_unlock_irqrestore(&pci_lock, flags);
}

void pci_config_write16(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off, uint16_t v) {
    volatile uint8_t *e = ecam_addr(seg, bus, dev, func, off & ~1);
    if(e) {
        *(volatile uint16_t *) e = v;
        return;
    }
    if(seg != 0 || off >= 256)
        return;
    uint64_t flags = spin_lock_irqsave(&pci_lock);
    outportl(0xCF8, port_address(bus, dev, func, off));
    outportw(0xCFC + (off & 2), v);
    spin_unlock_irqrestore(&pci_lock, flags);
}

void pci_config_write8(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off, uint8_t v) {
    volatile uint8_t *e = ecam_addr(seg, bus, dev, func, off);
    if(e) {
        *e = v;
        return;
    }
    if(seg != 0 || off >= 256)
        return;
    uint64_t flags = spin_lock_irqsave(&pci_lock);
    outportl(0xCF8, port_address(bus, dev, func, off));
    outportb(0xCFC + (off & 3), v);
    spin_unlock_irqrestore(&pci_lock, flags);
}

int pci_enable_memory(pci_dev_t *d) {
    if(d == NULL)
        return -1;
    uint16_t cmd = pci_config_read16(d->segment, d->bus, d->dev, d->func, 0x04);
    if(cmd == 0xFFFF)
        return -1;
    pci_config_write16(d->segment, d->bus, d->dev, d->func, 0x04, cmd | (1U << 1));
    return (pci_config_read16(d->segment, d->bus, d->dev, d->func, 0x04) & (1U << 1)) ? 0 : -1;
}

/* Do not call until descriptor rings and DMA buffers are ready. */
int pci_enable_busmaster(pci_dev_t *d) {
    if(d == NULL || (iommu_dma_strict() && (!d->dma_prepared || !d->dma_domain)) ||
       (d->dma_domain && !iommu_domain_healthy(d->dma_domain)))
        return -1;
    uint16_t cmd = pci_config_read16(d->segment, d->bus, d->dev, d->func, 0x04);
    if(cmd == 0xFFFF)
        return -1;
    pci_config_write16(d->segment, d->bus, d->dev, d->func, 0x04, cmd | (1U << 2));
    uint16_t actual=pci_config_read16(d->segment,d->bus,d->dev,d->func,0x04);
    return actual!=0xffff && (actual&(1U<<2)) ? 0 : -1;
}

int pci_disable_busmaster(pci_dev_t *d) {
    if(d == NULL)
        return -1;
    uint16_t cmd = pci_config_read16(d->segment, d->bus, d->dev, d->func, 0x04);
    if(cmd == 0xFFFF)
        return -1;
    pci_config_write16(d->segment, d->bus, d->dev, d->func, 0x04,
                       cmd & ~(1U << 2));
    return (pci_config_read16(d->segment, d->bus, d->dev, d->func, 0x04) &
            (1U << 2)) ? -1 : 0;
}

void *pci_map_bar(pci_dev_t *d, int bar, int write_combining) {
    if(d == NULL || bar < 0 || bar >= 6)
        return NULL;
    pci_bar_t *b = &d->bar[bar];
    if((b->type != PCI_BAR_MEM32 && b->type != PCI_BAR_MEM64) ||
       b->addr == 0 || b->size == 0 || b->size - 1 > (~(uint64_t) 0) - b->addr)
        return NULL;
    if(pci_enable_memory(d) < 0)
        return NULL;
    return vmm_map_mmio(b->addr, b->size, write_combining);
}

#define R8(d, o)    pci_config_read8((d)->segment, (d)->bus, (d)->dev, (d)->func, (o))
#define R16(d, o)   pci_config_read16((d)->segment, (d)->bus, (d)->dev, (d)->func, (o))
#define R32(d, o)   pci_config_read32((d)->segment, (d)->bus, (d)->dev, (d)->func, (o))
#define W16(d, o, v) pci_config_write16((d)->segment, (d)->bus, (d)->dev, (d)->func, (o), (v))
#define W32(d, o, v) pci_config_write32((d)->segment, (d)->bus, (d)->dev, (d)->func, (o), (v))

uint16_t pci_find_cap(pci_dev_t *d, uint8_t id) {
    if(!(R16(d, 0x06) & (1 << 4)))
        return 0;   // no capability list
    uint8_t ptr = R8(d, d->header_type == 2 ? 0x14 : 0x34) & 0xFC;
    for(int n = 0; ptr >= 0x40 && n < 48; n++) {
        if(R8(d, ptr) == id)
            return ptr;
        ptr = R8(d, ptr + 1) & 0xFC;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Message signaled interrupts                                               */
/* ------------------------------------------------------------------------- */

// The device writes data (the vector) to this address: the local APIC of the CPU
static uint32_t msi_address(uint8_t apic) {
    return 0xFEE00000 | ((uint32_t) apic << 12);
}

/*
 * The MSI and MSI-X vectors given out, so that kernel/arch/x86_64/apic.c can move them to
 * another CPU (irq_balance, pci_msi_retarget)
 */
#define MSI_ROUTES 32
typedef struct {
    uint8_t vector;
    pci_dev_t *dev;
    uint16_t cap;
    int entry;                  // MSI-X table entry, -1: MSI
    volatile uint32_t *table;   // MSI-X table
    int remapped;
    unsigned ir_unit, ir_index;
} msi_route_t;
static msi_route_t msi_routes[MSI_ROUTES];
static int n_msi_routes = 0;
// The routes; taken under apic.c's ioapic_lock (retarget), so never the other way round
static spinlock_t msi_lock = SPINLOCK_INIT("msi routes");

/* msi_lock held. Prepare a complete route before programming the device.
 * Direct format remains available for requesters not eligible for remapping. */
static int msi_prepare(msi_route_t *route,uint8_t apic,uint32_t *address,uint16_t *data) {
    if(n_msi_routes>=MSI_ROUTES) return -1;
    for(int i=0;i<n_msi_routes;i++) {
        if(msi_routes[i].vector==route->vector ||
           (msi_routes[i].dev==route->dev && msi_routes[i].entry==route->entry))
            return -1;
    }
    *address=msi_address(apic);
    *data=route->vector;
    pci_dev_t *d=route->dev;
    iommu_route_t r;
    if(iommu_pci_route(d->segment,d->bus,d->dev,d->func,&r) ||
       r.requester!=r.alias || r.firmware_flags) return 0;
    int ir=iommu_vtd_ir_status(r.unit);
    if(ir<0) return -1; /* failed remapper: don't silently downgrade */
    if(!ir) return 0; /* no published remappable MSI for this request */
    if(iommu_vtd_ir_alloc(r.unit,r.requester,route->vector,apic,
                         &route->ir_index,address,data)) return -1;
    route->remapped=1;
    route->ir_unit=r.unit;
    return 0;
}

// How many vectors of d are routed
static int msi_count(pci_dev_t *d) {
    uint64_t f = spin_lock_irqsave(&msi_lock);
    int n = 0;
    for(int i = 0; i < n_msi_routes; i++)
        n += msi_routes[i].dev == d;
    spin_unlock_irqrestore(&msi_lock, f);
    return n;
}

/**
 * The vector goes to the local APIC apic from now on (the address register of
 * MSI, the entry of MSI-X, masked while it changes). 0, -1 if not an MSI vector
 */
int pci_msi_retarget(uint8_t vector, uint8_t apic) {
    uint64_t f = spin_lock_irqsave(&msi_lock);
    for(int i = 0; i < n_msi_routes; i++) {
        if(msi_routes[i].vector != vector)
            continue;
        pci_dev_t *d = msi_routes[i].dev;
        if(msi_routes[i].remapped) {
            int err=iommu_vtd_ir_retarget(msi_routes[i].ir_unit,msi_routes[i].ir_index,vector,apic);
            spin_unlock_irqrestore(&msi_lock,f);
            return err ? -1 : 0;
        }
        if(msi_routes[i].entry < 0) {
            W32(d, msi_routes[i].cap + 4, msi_address(apic));
        } else {
            volatile uint32_t *e = msi_routes[i].table + msi_routes[i].entry * 4;
            uint32_t ctl = e[3];
            e[3] = ctl | 1;
            e[0] = msi_address(apic);
            e[3] = ctl;
        }
        spin_unlock_irqrestore(&msi_lock, f);
        return 0;
    }
    spin_unlock_irqrestore(&msi_lock, f);
    return -1;
}

/**
 * MSI: the device sends the vector itself (no pin, no sharing).
 * Returns 0 on success, -1 if the device has no MSI
 */
int pci_enable_msi(pci_dev_t *d, uint8_t vector) {
    uint16_t cap=pci_find_cap(d,0x05);
    if(!cap || !vector) return -1;
    uint8_t apic=irq_vector_apic(vector);
    uint64_t f=spin_lock_irqsave(&msi_lock);
    msi_route_t route={.vector=vector,.dev=d,.cap=cap,.entry=-1};
    uint32_t address;
    uint16_t data;
    if(msi_prepare(&route,apic,&address,&data)) {
        spin_unlock_irqrestore(&msi_lock,f);
        return -1;
    }
    uint16_t ctl=R16(d,cap+2);
    W16(d,cap+2,ctl&~1); /* disable before changing message */
    W32(d,cap+4,address);
    if(ctl&(1<<7)) {
        W32(d,cap+8,0);
        W16(d,cap+12,data);
    } else W16(d,cap+8,data);
    ctl&=~(7<<4);
    msi_routes[n_msi_routes++]=route;
    W16(d,cap+2,ctl|1);
    W16(d,0x04,R16(d,0x04)|(1<<10));
    spin_unlock_irqrestore(&msi_lock,f);
    irq_msi_register(vector);
    return 0;
}

/**
 * MSI-X: entry of the device's table gets the vector (the table is in a BAR).
 * Returns 0 on success, -1 if the device has no MSI-X
 */
int pci_enable_msix(pci_dev_t *d,int entry,uint8_t vector) {
    uint16_t cap=pci_find_cap(d,0x11);
    if(!cap || !vector) return -1;
    uint16_t ctl=R16(d,cap+2);
    int size=(ctl&0x7ff)+1;
    uint32_t table=R32(d,cap+4);
    int bir=table&7;
    uint64_t offset=table&~7U;
    if(entry<0 || entry>=size || bir>5 || d->bar[bir].type==PCI_BAR_NONE ||
       d->bar[bir].type==PCI_BAR_IO || offset>d->bar[bir].size ||
       (uint64_t)size*16>d->bar[bir].size-offset ||
       offset>~0ULL-d->bar[bir].addr) return -1;
    if(!d->msix_table)
        d->msix_table=(volatile uint32_t *)vmm_map_mmio(d->bar[bir].addr+offset,size*16,0);
    volatile uint32_t *t=d->msix_table;
    if(!t) return -1;
    uint8_t apic=irq_vector_apic(vector);
    uint64_t f=spin_lock_irqsave(&msi_lock);
    msi_route_t route={.vector=vector,.dev=d,.cap=cap,.entry=entry,.table=t};
    uint32_t address;
    uint16_t data;
    if(msi_prepare(&route,apic,&address,&data)) {
        spin_unlock_irqrestore(&msi_lock,f);
        return -1;
    }
    int existing=0;
    for(int i=0;i<n_msi_routes;i++) existing+=msi_routes[i].dev==d;
    ctl=R16(d,cap+2);
    W16(d,cap+2,ctl|(1<<15)|(1<<14));
    if(!existing)
        for(int i=0;i<size;i++) t[i*4+3]=1;
    t[entry*4+3]=1;
    t[entry*4]=address;
    t[entry*4+1]=0;
    t[entry*4+2]=data;
    (void)t[entry*4+2]; /* flush posted MMIO before unmasking */
    msi_routes[n_msi_routes++]=route;
    t[entry*4+3]=0;
    W16(d,cap+2,(ctl|(1<<15))&~(1<<14));
    W16(d,0x04,R16(d,0x04)|(1<<10));
    spin_unlock_irqrestore(&msi_lock,f);
    irq_msi_register(vector);
    return 0;
}

int pci_irq_count(pci_dev_t *d) {
    uint16_t cap = pci_find_cap(d, 0x11);
    if(cap)
        return (R16(d, cap + 2) & 0x7FF) + 1;
    return pci_find_cap(d, 0x05) ? 1 : 0;
}

int pci_irq_attach(pci_dev_t *d, int index, uint8_t vector) {
    if(index < 0 || index >= pci_irq_count(d))
        return -1;
    return pci_find_cap(d, 0x11) ? pci_enable_msix(d, index, vector) : pci_enable_msi(d, vector);
}

void pci_irq_detach(pci_dev_t *d,uint8_t vector) {
    uint64_t f=spin_lock_irqsave(&msi_lock);
    int left=0, entry=-1, quarantine=0;
    uint16_t cap=0;
    for(int i=0;i<n_msi_routes;i++) {
        msi_route_t *r=&msi_routes[i];
        if(r->dev!=d) continue;
        if(r->vector!=vector) { left++; continue; }
        cap=r->cap; entry=r->entry;
        if(entry>=0) {
            r->table[entry*4+3]=1;
            (void)r->table[entry*4+3]; /* confirm mask reached the device */
        } else W16(d,cap+2,R16(d,cap+2)&~1);
        if(r->remapped && iommu_vtd_ir_release(r->ir_unit,r->ir_index)) {
            quarantine=1;
            printk(KERN_ERR "pci: interrupt remapping release failed for vector %u\n",(unsigned)vector);
        }
        msi_routes[i--]=msi_routes[--n_msi_routes];
    }
    if(cap && !left) {
        uint16_t ctl=R16(d,cap+2);
        W16(d,cap+2,entry>=0?ctl&~(1<<15):ctl&~1);
    }
    spin_unlock_irqrestore(&msi_lock,f);
    /* APIC lock precedes msi_lock in affinity changes. */
    if(quarantine) irq_quarantine_vector(vector);
}

/* The interrupts of a driver whose probe failed; their vectors are free again */
void pci_irq_detach_all(pci_dev_t *d) {
    for(;;) {
        uint8_t vector=0;
        uint64_t f=spin_lock_irqsave(&msi_lock);
        for(int i=0;i<n_msi_routes && !vector;i++)
            if(msi_routes[i].dev==d) vector=msi_routes[i].vector;
        spin_unlock_irqrestore(&msi_lock,f);
        if(!vector) return;
        pci_irq_detach(d,vector);
        irq_free_vector(vector);
    }
}

/* ------------------------------------------------------------------------- */
/* Taking a device away from its driver                                      */
/* ------------------------------------------------------------------------- */

#define PCIE_CAP        0x10
#define PCIE_DEVCAP     4
#define PCIE_DEVCTL     8
#define PCIE_DEVSTA     10
#define PCIE_DEVCTL2    0x28

/**
 * No more DMA by d: bus mastering off, then the requests it already sent end.
 * May sleep (up to 100 ms, for a device that is stuck)
 */
int pci_stop_dma_checked(pci_dev_t *d) {
    if(pci_disable_busmaster(d))
        return -1;
    uint16_t cap = pci_find_cap(d, PCIE_CAP);
    if(!cap)
        return 0; /* traditional PCI keeps its existing behavior */
    for(int i = 0; i < 100; i++) {
        uint16_t status = R16(d, cap + PCIE_DEVSTA);
        if(status == 0xffff) return -1;
        if(!(status & (1 << 5))) return 0;
        /* Called before sched_init: do not depend on an interrupt to leave HLT. */
        mdelay(1);
    }
    return -1;
}
void pci_stop_dma(pci_dev_t *d) { (void)pci_stop_dma_checked(d); }

int pci_can_reset(pci_dev_t *d) {
    uint16_t cap = pci_find_cap(d, PCIE_CAP);
    return cap && (R32(d, cap + PCIE_DEVCAP) & (1 << 28));
}

/**
 * Function level reset: the device as after power on, with the configuration
 * the firmware gave it (BARs, decoding). No interrupts may be attached. 0, -1:
 * the device can't, or it didn't come back
 */
int pci_reset_function(pci_dev_t *d) {
    if(!pci_can_reset(d) || msi_count(d))
        return -1;
    uint16_t cap = pci_find_cap(d, PCIE_CAP);
    uint32_t saved[16];
    pci_stop_dma(d);
    for(int i = 1; i < 16; i++)
        saved[i] = R32(d, i * 4);
    uint16_t ctl = R16(d, cap + PCIE_DEVCTL), ctl2 = R16(d, cap + PCIE_DEVCTL2);
    int v2 = (R16(d, cap + 2) & 0xF) >= 2;
    W16(d, cap + PCIE_DEVCTL, ctl | (1 << 15));
    sleep_ms(100);
    for(int i = 0; R32(d, 0) == 0xFFFFFFFF; i++) {
        if(i == 100)
            return -1;
        sleep_ms(10);
    }
    W16(d, cap + PCIE_DEVCTL, ctl);
    if(v2)
        W16(d, cap + PCIE_DEVCTL2, ctl2);
    for(int i = 15; i >= 1; i--)        // the command register after the BARs
        W32(d, i * 4, i == 1 ? saved[i] & 0xFFFF : saved[i]);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Enumeration                                                               */
/* ------------------------------------------------------------------------- */

/**
 * Reads the BARs and measures their size (writing all ones, with the decoding off)
 */
static void read_bars(pci_dev_t *d) {
    int n = (d->header_type == 0) ? 6 : (d->header_type == 1) ? 2 : 0;
    uint16_t cmd = R16(d, 0x04);
    W16(d, 0x04, cmd & ~3);     // no I/O and memory decoding while the BARs change
    for(int i = 0; i < n; i++) {
        uint16_t off = 0x10 + i * 4;
        uint32_t orig = R32(d, off);
        pci_bar_t *b = &d->bar[i];
        if(orig & 1) {
            W32(d, off, 0xFFFFFFFF);
            uint32_t mask = R32(d, off) & ~3u;
            W32(d, off, orig);
            b->type = PCI_BAR_IO;
            b->addr = orig & ~3u;
            b->size = mask ? ((~mask + 1) & 0xFFFF) : 0;
            if(b->size == 0 && b->addr == 0)
                b->type = PCI_BAR_NONE;
            continue;
        }
        int is64 = ((orig >> 1) & 3) == 2 && i + 1 < n;
        b->prefetch = (orig >> 3) & 1;
        uint32_t orig_hi = is64 ? R32(d, off + 4) : 0;
        W32(d, off, 0xFFFFFFFF);
        if(is64)
            W32(d, off + 4, 0xFFFFFFFF);
        uint32_t low = R32(d, off) & ~0xFu;
        uint32_t high = is64 ? R32(d, off + 4) : 0;
        W32(d, off, orig);
        if(is64)
            W32(d, off + 4, orig_hi);
        b->addr = (orig & ~0xFu) | ((uint64_t) orig_hi << 32);
        if(low == 0 && high == 0) {
            b->size = 0;    // no BAR here (it keeps no bits)
        } else if(is64) {
            uint64_t mask = ((uint64_t) high << 32) | low;
            b->size = ~mask + 1;
        } else {
            b->size = (uint32_t) (~low + 1);
        }
        b->type = is64 ? PCI_BAR_MEM64 : PCI_BAR_MEM32;
        if(b->size == 0 && b->addr == 0)
            b->type = PCI_BAR_NONE;
        if(is64)
            i++;    // the next BAR is the high half
    }
    W16(d, 0x04, cmd);
}

static uint8_t bus_seen[ACPI_MAX_ECAM + 1][32];     // bitmap of the buses walked, per segment

static void scan_bus(uint16_t seg, int seg_index, uint8_t bus);

static void add_function(uint16_t seg, int seg_index, uint8_t bus, uint8_t dev, uint8_t func) {
    if(ndevices >= PCI_MAX_DEVICES)
        return;
    pci_dev_t *d = &devices[ndevices];
    memset(d, 0, sizeof(*d));
    d->segment = seg;
    d->bus = bus;
    d->dev = dev;
    d->func = func;
    uint32_t id = R32(d, 0x00);
    d->vendor = id & 0xFFFF;
    d->device = id >> 16;
    uint32_t cls = R32(d, 0x08);
    d->revision = cls & 0xFF;
    d->progif = (cls >> 8) & 0xFF;
    d->subclass = (cls >> 16) & 0xFF;
    d->class_code = cls >> 24;
    uint8_t ht = R8(d, 0x0E);
    d->header_type = ht & 0x7F;
    d->multifunction = (ht & 0x80) ? 1 : 0;
    d->ecam = (ecam_addr(seg, bus, dev, func, 0) != NULL);
    if(d->header_type == 0) {
        d->subsys_vendor = R16(d, 0x2C);
        d->subsys_id = R16(d, 0x2E);
    } else if(d->header_type == 2) {
        d->subsys_vendor = R16(d, 0x40);
        d->subsys_id = R16(d, 0x42);
    }
    d->irq_line = R8(d, 0x3C);
    d->irq_pin = R8(d, 0x3D);
    if(d->header_type == 1 || d->header_type == 2) {
        d->secondary = R8(d, 0x19);
        d->subordinate = R8(d, 0x1A);
    }
    read_bars(d);
    ndevices++;

    // A bridge: walk the bus behind it
    if(d->header_type == 1 && d->secondary > bus)
        scan_bus(seg, seg_index, d->secondary);
}

static void scan_bus(uint16_t seg, int seg_index, uint8_t bus) {
    if(bus_seen[seg_index][bus / 8] & (1 << (bus % 8)))
        return;
    bus_seen[seg_index][bus / 8] |= 1 << (bus % 8);
    for(uint8_t dev = 0; dev < 32; dev++) {
        if(pci_config_read16(seg, bus, dev, 0, 0) == 0xFFFF)
            continue;
        int funcs = (pci_config_read8(seg, bus, dev, 0, 0x0E) & 0x80) ? 8 : 1;
        for(uint8_t f = 0; f < funcs; f++)
            if(pci_config_read16(seg, bus, dev, f, 0) != 0xFFFF)
                add_function(seg, seg_index, bus, dev, f);
    }
}

/**
 * Walks the buses from the host bridges: several host bridges are functions of
 * device 0 on bus 0 (each one owns the bus of its function number). Buses not
 * reached through bridges (other host bridges) are found by a final pass
 */
static void scan_segment(uint16_t seg, int seg_index, uint8_t start, uint8_t end) {
    if(pci_config_read8(seg, start, 0, 0, 0x0E) & 0x80) {
        for(uint8_t f = 0; f < 8; f++)
            if(pci_config_read16(seg, start, 0, f, 0) != 0xFFFF)
                scan_bus(seg, seg_index, start + f);
    } else {
        scan_bus(seg, seg_index, start);
    }
    for(int bus = start; bus <= end; bus++) {
        if(bus_seen[seg_index][bus / 8] & (1 << (bus % 8)))
            continue;
        for(uint8_t dev = 0; dev < 32; dev++) {
            if(pci_config_read16(seg, bus, dev, 0, 0) != 0xFFFF) {
                scan_bus(seg, seg_index, bus);
                break;
            }
        }
    }
}

void pci_init() {
    acpi_info_t *a = acpi_get_info();
    ndevices = 0;
    memset(bus_seen, 0, sizeof(bus_seen));
    if(a->necam) {
        for(int i = 0; i < a->necam; i++)
            scan_segment(a->ecam_segment[i], i, a->ecam_start[i], a->ecam_end[i]);
    } else {
        // Without ECAM: the I/O ports reach segment 0. Only the buses with
        // devices are walked (reading an empty bus costs 32 port reads)
        scan_segment(0, ACPI_MAX_ECAM, 0, 255);
    }
    // In address order (bridges are walked depth first)
    for(int i = 0; i < ndevices; i++) {
        for(int j = i + 1; j < ndevices; j++) {
            pci_dev_t *x = &devices[i], *y = &devices[j];
            uint64_t kx = ((uint64_t) x->segment << 16) | (x->bus << 8) | (x->dev << 3) | x->func;
            uint64_t ky = ((uint64_t) y->segment << 16) | (y->bus << 8) | (y->dev << 3) | y->func;
            if(ky < kx) {
                pci_dev_t tmp = *x;
                *x = *y;
                *y = tmp;
            }
        }
    }
    printk("PCI%s: %d devices\n", a->necam ? " Express" : "", ndevices);
}

/* ------------------------------------------------------------------------- */
/* Drivers                                                                   */
/* ------------------------------------------------------------------------- */

static pci_driver_t *drivers = NULL;

static const pci_id_t *pci_match(pci_driver_t *drv, pci_dev_t *d) {
    for(const pci_id_t *id = drv->ids; id && id->valid; id++) {
        if(id->vendor != PCI_ANY_ID && id->vendor != d->vendor)
            continue;
        if(id->device != PCI_ANY_ID && id->device != d->device)
            continue;
        if(id->class_code != PCI_ANY_CLASS && id->class_code != d->class_code)
            continue;
        if(id->subclass != PCI_ANY_CLASS && id->subclass != d->subclass)
            continue;
        if(id->progif != PCI_ANY_CLASS && id->progif != d->progif)
            continue;
        return id;
    }
    return NULL;
}

/**
 * "userdrv=vvvv:dddd[,vvvv:dddd...]" on the kernel command line: these devices
 * are left to the drivers in user space (devmgr), no kernel driver takes them
 */
static int left_to_user(pci_dev_t *d) {
    char list[128], id[12];
    if(!cmdline_get("userdrv", list, sizeof(list)))
        return 0;
    snprintf(id, sizeof(id), "%04x:%04x", d->vendor, d->device);
    for(char *p = list; *p; p++) {
        if(strncmp(p, id, 9) == 0 && (p[9] == 0 || p[9] == ','))
            return 1;
        while(p[1] && *p != ',')
            p++;
    }
    return 0;
}

int pci_register_driver(pci_driver_t *drv) {
    drv->next = drivers;
    drivers = drv;
    int taken = 0;
    for(int i = 0; i < ndevices; i++) {
        pci_dev_t *d = &devices[i];
        if(d->driver)
            continue;
        const pci_id_t *id = pci_match(drv, d);
        if(id && !left_to_user(d)) {
            if(drv->probe(d,id)==0 || (pci_dma_fall_back(d)==0 && drv->probe(d,id)==0)) {
                d->driver=drv->name;
                taken++;
            } else if(d->dma_domain) {
                (void)pci_stop_dma_checked(d);
                iommu_domain_quarantine(d->dma_domain);
                d->driver="dma-quarantine";
            }
        }
    }
    return taken;
}

const pci_driver_t *pci_driver_of(const pci_dev_t *d) {
    const char *name = d->driver;
    for(pci_driver_t *drv = drivers; drv && name; drv = drv->next)
        if(drv->name == name)
            return drv;
    return NULL;
}
