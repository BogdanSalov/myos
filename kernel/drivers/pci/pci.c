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
 * PCI and PCI Express
 *
 *  - configuration space through the I/O ports 0xCF8/0xCFC (256 bytes, segment 0)
 *    or, if the ACPI MCFG table gives one, through ECAM (memory mapped, 4KB per
 *    function, every segment). ECAM is mapped uncached, one bus (1MB) at a time
 *  - the buses are walked from the host bridges through the PCI-to-PCI bridges
 *  - the size of every BAR is measured once at boot (decoding off meanwhile)
 *  - capabilities (MSI, MSI-X, PCI Express, power management...) are read when
 *    /proc/pci/<device> is opened
 */

#include <proc/spinlock.h>
#include <arch/x86_64/hal.h>
#include <shared/string.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <drivers/io.h>
#include <drivers/pci.h>
#include <drivers/acpi.h>
#include <arch/x86_64/apic.h>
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
    if(d == NULL)
        return -1;
    uint16_t cmd = pci_config_read16(d->segment, d->bus, d->dev, d->func, 0x04);
    if(cmd == 0xFFFF)
        return -1;
    pci_config_write16(d->segment, d->bus, d->dev, d->func, 0x04, cmd | (1U << 2));
    return (pci_config_read16(d->segment, d->bus, d->dev, d->func, 0x04) & (1U << 2)) ? 0 : -1;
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
static struct {
    uint8_t vector;
    pci_dev_t *dev;
    uint16_t cap;
    int entry;                  // MSI-X table entry, -1: MSI
    volatile uint32_t *table;   // MSI-X table
} msi_routes[MSI_ROUTES];
static int n_msi_routes = 0;
// The routes; taken under apic.c's ioapic_lock (retarget), so never the other way round
static spinlock_t msi_lock = SPINLOCK_INIT("msi routes");

static void msi_remember(uint8_t vector, pci_dev_t *d, uint16_t cap, int entry, volatile uint32_t *t) {
    uint64_t f = spin_lock_irqsave(&msi_lock);
    if(n_msi_routes >= MSI_ROUTES) {
        spin_unlock_irqrestore(&msi_lock, f);
        return;
    }
    msi_routes[n_msi_routes].vector = vector;
    msi_routes[n_msi_routes].dev = d;
    msi_routes[n_msi_routes].cap = cap;
    msi_routes[n_msi_routes].entry = entry;
    msi_routes[n_msi_routes].table = t;
    n_msi_routes++;
    spin_unlock_irqrestore(&msi_lock, f);
    irq_msi_register(vector);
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
 * MSI: the device sends the vector itself (no pin, no sharing). Needs the APIC.
 * Returns 0 on success, -1 if the device has no MSI or the APIC is off
 */
int pci_enable_msi(pci_dev_t *d, uint8_t vector) {
    uint16_t cap = pci_find_cap(d, 0x05);
    if(cap == 0 || !apic_enabled() || vector == 0)
        return -1;
    uint16_t ctl = R16(d, cap + 2);
    W32(d, cap + 4, msi_address(irq_vector_apic(vector)));
    if(ctl & (1 << 7)) {            // 64 bit address
        W32(d, cap + 8, 0);
        W16(d, cap + 12, vector);
    } else {
        W16(d, cap + 8, vector);
    }
    ctl &= ~(7 << 4);               // one message
    W16(d, cap + 2, ctl | 1);
    W16(d, 0x04, R16(d, 0x04) | (1 << 10));     // no INTx any more
    msi_remember(vector, d, cap, -1, NULL);
    return 0;
}

/**
 * MSI-X: entry of the device's table gets the vector (the table is in a BAR).
 * Returns 0 on success, -1 if the device has no MSI-X or the APIC is off
 */
int pci_enable_msix(pci_dev_t *d, int entry, uint8_t vector) {
    uint16_t cap = pci_find_cap(d, 0x11);
    if(cap == 0 || !apic_enabled() || vector == 0)
        return -1;
    uint16_t ctl = R16(d, cap + 2);
    int size = (ctl & 0x7FF) + 1;
    uint32_t table = R32(d, cap + 4);
    int bir = table & 7;
    if(entry >= size || bir > 5 || d->bar[bir].type == PCI_BAR_NONE || d->bar[bir].type == PCI_BAR_IO)
        return -1;
    // Mapped once per device (kernel mappings of registers are never removed)
    if(d->msix_table == NULL)
        d->msix_table = (volatile uint32_t *) vmm_map_mmio(d->bar[bir].addr + (table & ~7U), size * 16, 0);
    volatile uint32_t *t = d->msix_table;
    if(t == NULL)
        return -1;
    // Enabled with the whole function masked while the entries change
    W16(d, cap + 2, ctl | (1 << 15) | (1 << 14));
    if(msi_count(d) == 0)
        for(int i = 0; i < size; i++)
            t[i * 4 + 3] = 1;       // the first vector: every entry masked
    t[entry * 4 + 0] = msi_address(irq_vector_apic(vector));
    t[entry * 4 + 1] = 0;
    t[entry * 4 + 2] = vector;
    t[entry * 4 + 3] = 0;           // unmasked
    W16(d, cap + 2, (ctl | (1 << 15)) & ~(1 << 14));
    W16(d, 0x04, R16(d, 0x04) | (1 << 10));
    msi_remember(vector, d, cap, entry, t);
    return 0;
}

int pci_irq_count(pci_dev_t *d) {
    if(!apic_enabled())
        return 0;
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

void pci_irq_detach(pci_dev_t *d, uint8_t vector) {
    uint64_t f = spin_lock_irqsave(&msi_lock);
    int left = 0, entry = -1;
    uint16_t cap = 0;
    for(int i = 0; i < n_msi_routes; i++) {
        if(msi_routes[i].dev != d)
            continue;
        if(msi_routes[i].vector != vector) {
            left++;
            continue;
        }
        cap = msi_routes[i].cap;
        entry = msi_routes[i].entry;
        if(entry >= 0)
            msi_routes[i].table[entry * 4 + 3] = 1;     // masked
        msi_routes[i--] = msi_routes[--n_msi_routes];
    }
    spin_unlock_irqrestore(&msi_lock, f);
    if(cap == 0 || left)
        return;
    // The last one: MSI (bit 0) or MSI-X (bit 15) off
    uint16_t ctl = R16(d, cap + 2);
    W16(d, cap + 2, entry >= 0 ? ctl & ~(1 << 15) : ctl & ~1);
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
void pci_stop_dma(pci_dev_t *d) {
    pci_disable_busmaster(d);
    uint16_t cap = pci_find_cap(d, PCIE_CAP);
    for(int i = 0; cap && i < 100 && (R16(d, cap + PCIE_DEVSTA) & (1 << 5)); i++)
        sleep_ms(1);        // transactions pending
}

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
/* Names                                                                     */
/* ------------------------------------------------------------------------- */

static const struct {
    uint8_t cls, sub;       // sub 0xFF: any
    int progif;             // -1: any
    char *name;
} class_names[] = {
    {0x00, 0x01, -1, "VGA compatible unclassified device"},
    {0x01, 0x00, -1, "SCSI storage controller"},
    {0x01, 0x01, -1, "IDE interface"},
    {0x01, 0x02, -1, "Floppy disk controller"},
    {0x01, 0x04, -1, "RAID bus controller"},
    {0x01, 0x05, -1, "ATA controller"},
    {0x01, 0x06, 0x01, "SATA controller (AHCI)"},
    {0x01, 0x06, -1, "SATA controller"},
    {0x01, 0x07, -1, "Serial attached SCSI controller"},
    {0x01, 0x08, 0x02, "NVMe controller"},
    {0x01, 0x08, -1, "Non-volatile memory controller"},
    {0x01, 0xFF, -1, "Mass storage controller"},
    {0x02, 0x00, -1, "Ethernet controller"},
    {0x02, 0x80, -1, "Network controller"},
    {0x02, 0xFF, -1, "Network controller"},
    {0x03, 0x00, -1, "VGA compatible controller"},
    {0x03, 0x01, -1, "XGA controller"},
    {0x03, 0x02, -1, "3D controller"},
    {0x03, 0xFF, -1, "Display controller"},
    {0x04, 0x00, -1, "Multimedia video controller"},
    {0x04, 0x01, -1, "Multimedia audio controller"},
    {0x04, 0x03, -1, "Audio device (HD Audio)"},
    {0x04, 0xFF, -1, "Multimedia controller"},
    {0x05, 0x00, -1, "RAM memory"},
    {0x05, 0xFF, -1, "Memory controller"},
    {0x06, 0x00, -1, "Host bridge"},
    {0x06, 0x01, -1, "ISA bridge"},
    {0x06, 0x04, -1, "PCI bridge"},
    {0x06, 0x07, -1, "CardBus bridge"},
    {0x06, 0x80, -1, "Bridge"},
    {0x06, 0xFF, -1, "Bridge"},
    {0x07, 0x00, -1, "Serial controller"},
    {0x07, 0x01, -1, "Parallel controller"},
    {0x07, 0x03, -1, "Modem"},
    {0x07, 0xFF, -1, "Communication controller"},
    {0x08, 0x00, -1, "PIC"},
    {0x08, 0x01, -1, "DMA controller"},
    {0x08, 0x02, -1, "Timer"},
    {0x08, 0x03, -1, "RTC"},
    {0x08, 0x05, -1, "SD host controller"},
    {0x08, 0x06, -1, "IOMMU"},
    {0x08, 0xFF, -1, "System peripheral"},
    {0x09, 0x00, -1, "Keyboard controller"},
    {0x09, 0x02, -1, "Mouse controller"},
    {0x09, 0xFF, -1, "Input device controller"},
    {0x0B, 0xFF, -1, "Processor"},
    {0x0C, 0x00, -1, "FireWire (IEEE 1394)"},
    {0x0C, 0x03, 0x00, "USB controller (UHCI)"},
    {0x0C, 0x03, 0x10, "USB controller (OHCI)"},
    {0x0C, 0x03, 0x20, "USB controller (EHCI, USB 2.0)"},
    {0x0C, 0x03, 0x30, "USB controller (xHCI, USB 3)"},
    {0x0C, 0x03, 0x40, "USB4 host controller"},
    {0x0C, 0x03, -1, "USB controller"},
    {0x0C, 0x05, -1, "SMBus"},
    {0x0C, 0x80, -1, "Serial bus controller"},
    {0x0C, 0xFF, -1, "Serial bus controller"},
    {0x0D, 0xFF, -1, "Wireless controller"},
    {0x0E, 0xFF, -1, "Intelligent controller"},
    {0x0F, 0xFF, -1, "Satellite communication controller"},
    {0x10, 0xFF, -1, "Encryption controller"},
    {0x11, 0xFF, -1, "Signal processing controller"},
    {0x12, 0xFF, -1, "Processing accelerator"},
    {0x13, 0xFF, -1, "Non-essential instrumentation"},
    {0xFF, 0xFF, -1, "Unassigned class"},
};

const char *pci_class_name(uint8_t class_code, uint8_t subclass, uint8_t progif) {
    for(unsigned i = 0; i < sizeof(class_names) / sizeof(class_names[0]); i++) {
        if(class_names[i].cls != class_code)
            continue;
        if(class_names[i].sub != 0xFF && class_names[i].sub != subclass)
            continue;
        if(class_names[i].progif >= 0 && class_names[i].progif != progif)
            continue;
        return class_names[i].name;
    }
    return "Unknown device";
}

/* ------------------------------------------------------------------------- */
/* Text for /proc/pci                                                        */
/* ------------------------------------------------------------------------- */

static void size_text(char *out, int len, uint64_t s) {
    if(s >= (1ULL << 30) && !(s & ((1ULL << 30) - 1)))
        snprintf(out, len, "%lu GB", (unsigned long) (s >> 30));
    else if(s >= (1 << 20) && !(s & ((1 << 20) - 1)))
        snprintf(out, len, "%lu MB", (unsigned long) (s >> 20));
    else if(s >= 1024 && !(s & 1023))
        snprintf(out, len, "%lu KB", (unsigned long) (s >> 10));
    else
        snprintf(out, len, "%lu bytes", (unsigned long) s);
}

/**
 * One line per device: address vendor:device class revision irq secondary-bus name
 */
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
        if(id && !left_to_user(d) && drv->probe(d, id) == 0) {
            d->driver = drv->name;
            taken++;
        }
    }
    return taken;
}

void pci_text_list(textbuf_t *t) {
    for(int i = 0; i < ndevices; i++) {
        pci_dev_t *d = &devices[i];
        tb_printf(t, "%04x:%02x:%02x.%x %04x:%04x %02x%02x%02x %02x %u %d %s\n", d->segment, d->bus, d->dev,
                  d->func, d->vendor, d->device, d->class_code, d->subclass, d->progif, d->revision, d->irq_line,
                  d->header_type == 1 ? d->secondary : -1, pci_class_name(d->class_code, d->subclass, d->progif));
    }
}

static const char *pcie_speed(int s) {
    static char *speeds[] = {"?", "2.5 GT/s", "5 GT/s", "8 GT/s", "16 GT/s", "32 GT/s", "64 GT/s"};
    return (s >= 1 && s <= 6) ? speeds[s] : "?";
}

static void text_caps(textbuf_t *t, pci_dev_t *d) {
    if(!(R16(d, 0x06) & (1 << 4)))
        return;
    tb_printf(t, "Capabilities:\n");
    uint8_t ptr = R8(d, d->header_type == 2 ? 0x14 : 0x34) & 0xFC;
    for(int n = 0; ptr >= 0x40 && n < 48; n++) {
        uint8_t id = R8(d, ptr);
        switch(id) {
            case 0x01: {
                uint16_t pmc = R16(d, ptr + 2);
                uint16_t csr = R16(d, ptr + 4);
                tb_printf(t, "  [%02x] Power management: version %u, now D%u, supports D0%s%s D3", ptr, pmc & 7,
                          csr & 3, (pmc & (1 << 9)) ? " D1" : "", (pmc & (1 << 10)) ? " D2" : "");
                if(pmc >> 11)
                    tb_printf(t, ", wake (PME) from%s%s%s%s%s", (pmc & (1 << 11)) ? " D0" : "", (pmc & (1 << 12)) ? " D1" : "",
                              (pmc & (1 << 13)) ? " D2" : "", (pmc & (1 << 14)) ? " D3hot" : "", (pmc & (1 << 15)) ? " D3cold" : "");
                tb_printf(t, "\n");
                break;
            }
            case 0x05: {
                uint16_t ctl = R16(d, ptr + 2);
                tb_printf(t, "  [%02x] MSI: %s, %u vector%s (enabled %u), %s%s\n", ptr, (ctl & 1) ? "enabled" : "disabled",
                          1 << ((ctl >> 1) & 7), ((ctl >> 1) & 7) ? "s" : "", 1 << ((ctl >> 4) & 7),
                          (ctl & (1 << 7)) ? "64 bit" : "32 bit", (ctl & (1 << 8)) ? ", per vector masking" : "");
                break;
            }
            case 0x10: {
                uint16_t cap = R16(d, ptr + 2);
                static char *types[] = {"endpoint", "legacy endpoint", "?", "?", "root port", "upstream switch port",
                                        "downstream switch port", "PCIe to PCI bridge", "PCI to PCIe bridge",
                                        "root complex integrated endpoint", "root complex event collector"};
                int type = (cap >> 4) & 0xF;
                tb_printf(t, "  [%02x] PCI Express %u: %s", ptr, cap & 0xF, type <= 10 ? types[type] : "?");
                if(type != 9 && type != 10) {
                    uint32_t lcap = R32(d, ptr + 0x0C);
                    uint16_t lsta = R16(d, ptr + 0x12);
                    tb_printf(t, ", link %s x%u (max %s x%u)", pcie_speed(lsta & 0xF), (lsta >> 4) & 0x3F,
                              pcie_speed(lcap & 0xF), (lcap >> 4) & 0x3F);
                }
                uint32_t dcap = R32(d, ptr + 4);
                tb_printf(t, ", max payload %u bytes\n", 128 << (dcap & 7));
                break;
            }
            case 0x11: {
                uint16_t ctl = R16(d, ptr + 2);
                uint32_t table = R32(d, ptr + 4);
                uint32_t pba = R32(d, ptr + 8);
                tb_printf(t, "  [%02x] MSI-X: %s, %u vectors, table BAR%u+0x%x, pending bits BAR%u+0x%x\n", ptr,
                          (ctl & (1 << 15)) ? "enabled" : "disabled", (ctl & 0x7FF) + 1, table & 7, table & ~7u,
                          pba & 7, pba & ~7u);
                break;
            }
            case 0x09:
                tb_printf(t, "  [%02x] Vendor specific (%u bytes)\n", ptr, R8(d, ptr + 2));
                break;
            case 0x0D:
                tb_printf(t, "  [%02x] Bridge subsystem: %04x:%04x\n", ptr, R16(d, ptr + 4), R16(d, ptr + 6));
                break;
            case 0x12:
                tb_printf(t, "  [%02x] SATA index/data pair\n", ptr);
                break;
            case 0x13:
                tb_printf(t, "  [%02x] Advanced features\n", ptr);
                break;
            case 0x03:
                tb_printf(t, "  [%02x] VPD (vital product data)\n", ptr);
                break;
            case 0x0A:
                tb_printf(t, "  [%02x] Debug port\n", ptr);
                break;
            case 0x0E:
                tb_printf(t, "  [%02x] AGP 8x\n", ptr);
                break;
            default:
                tb_printf(t, "  [%02x] capability 0x%02x\n", ptr, id);
                break;
        }
        ptr = R8(d, ptr + 1) & 0xFC;
    }
}

static void text_ext_caps(textbuf_t *t, pci_dev_t *d) {
    if(!d->ecam)
        return;
    uint16_t off = 0x100;
    uint32_t h = R32(d, off);
    if(h == 0 || h == 0xFFFFFFFF)
        return;
    static const struct { uint16_t id; char *name; } ext[] = {
        {0x01, "Advanced Error Reporting"}, {0x02, "Virtual Channel"}, {0x03, "Device serial number"},
        {0x04, "Power budgeting"}, {0x0B, "Vendor specific"}, {0x0D, "Access control services"},
        {0x0E, "Alternative routing ID"}, {0x0F, "Address translation services"},
        {0x10, "SR-IOV"}, {0x13, "Page request"}, {0x15, "Resizable BAR"}, {0x17, "TPH requester"},
        {0x18, "Latency tolerance reporting"}, {0x19, "Secondary PCI Express"}, {0x1E, "L1 PM substates"},
        {0x1F, "Precision time measurement"}, {0x25, "Data link feature"}, {0x26, "Physical layer 16 GT/s"},
        {0x27, "Lane margining"}, {0, NULL}
    };
    tb_printf(t, "Extended capabilities:\n");
    for(int n = 0; n < 64 && off >= 0x100; n++) {
        h = R32(d, off);
        if(h == 0 || h == 0xFFFFFFFF)
            break;
        uint16_t id = h & 0xFFFF;
        char *name = "?";
        for(int i = 0; ext[i].name; i++)
            if(ext[i].id == id)
                name = ext[i].name;
        tb_printf(t, "  [%03x] %s (id 0x%04x, version %u)\n", off, name, id, (h >> 16) & 0xF);
        off = (h >> 20) & 0xFFC;
    }
}

/**
 * Details of device index
 */
void pci_text_device(textbuf_t *t, int index) {
    pci_dev_t *d = pci_get(index);
    if(d == NULL)
        return;
    tb_printf(t, "Address:        %04x:%02x:%02x.%x\n", d->segment, d->bus, d->dev, d->func);
    tb_printf(t, "Vendor:         0x%04x\n", d->vendor);
    tb_printf(t, "Device:         0x%04x\n", d->device);
    tb_printf(t, "Class:          %02x.%02x.%02x %s\n", d->class_code, d->subclass, d->progif,
              pci_class_name(d->class_code, d->subclass, d->progif));
    tb_printf(t, "Revision:       0x%02x\n", d->revision);
    tb_printf(t, "Driver:         %s\n", d->driver ? d->driver : "none");
    static char *headers[] = {"device", "PCI-to-PCI bridge", "CardBus bridge"};
    tb_printf(t, "Header:         type %u (%s)%s\n", d->header_type, d->header_type < 3 ? headers[d->header_type] : "?",
              d->multifunction ? ", multifunction" : "");
    if(d->subsys_vendor || d->subsys_id)
        tb_printf(t, "Subsystem:      %04x:%04x\n", d->subsys_vendor, d->subsys_id);
    uint16_t cmd = R16(d, 0x04), sta = R16(d, 0x06);
    tb_printf(t, "Command:        0x%04x%s%s%s%s%s\n", cmd, (cmd & 1) ? " I/O" : "", (cmd & 2) ? " memory" : "",
              (cmd & 4) ? " bus-master" : "", (cmd & (1 << 8)) ? " SERR" : "", (cmd & (1 << 10)) ? " INTx-disabled" : "");
    tb_printf(t, "Status:         0x%04x%s%s%s%s\n", sta, (sta & (1 << 3)) ? " interrupt" : "",
              (sta & (1 << 4)) ? " capabilities" : "", (sta & (1 << 5)) ? " 66MHz" : "",
              (sta & 0xF900) ? " errors" : "");
    if(d->irq_pin)
        tb_printf(t, "Interrupt:      pin %c, line %u\n", 'A' + d->irq_pin - 1, d->irq_line);
    else
        tb_printf(t, "Interrupt:      none\n");
    for(int i = 0; i < 6; i++) {
        pci_bar_t *b = &d->bar[i];
        if(b->type == PCI_BAR_NONE)
            continue;
        char s[24];
        size_text(s, sizeof(s), b->size);
        if(b->type == PCI_BAR_IO)
            tb_printf(t, "BAR%d:           I/O ports 0x%lx, %s\n", i, (unsigned long) b->addr, s);
        else
            tb_printf(t, "BAR%d:           memory %s at 0x%lx, %s%s%s\n", i, b->type == PCI_BAR_MEM64 ? "64 bit" : "32 bit",
                      (unsigned long) b->addr, s, b->prefetch ? ", prefetchable" : "",
                      (b->addr == 0) ? ", not assigned" : "");
    }
    if(d->header_type == 0 && R32(d, 0x30))
        tb_printf(t, "Expansion ROM:  0x%x%s\n", R32(d, 0x30) & ~0x7FFu, (R32(d, 0x30) & 1) ? " (enabled)" : "");
    if(d->header_type == 1) {
        tb_printf(t, "Buses:          primary %u, secondary %u, subordinate %u\n", R8(d, 0x18), d->secondary, d->subordinate);
        uint16_t mb = R16(d, 0x20), ml = R16(d, 0x22);
        if(ml >= mb)
            tb_printf(t, "Memory window:  0x%x-0x%x\n", (uint32_t) (mb & 0xFFF0) << 16, ((uint32_t) (ml & 0xFFF0) << 16) | 0xFFFFF);
        uint8_t ib = R8(d, 0x1C), il = R8(d, 0x1D);
        if(il >= ib)
            tb_printf(t, "I/O window:     0x%x-0x%x\n", (ib & 0xF0) << 8, ((il & 0xF0) << 8) | 0xFFF);
    }
    tb_printf(t, "Config space:   %s\n", d->ecam ? "4096 bytes (PCI Express, ECAM)" : "256 bytes (I/O ports)");
    text_caps(t, d);
    text_ext_caps(t, d);
}
