/*
 * HPET (kernel/include/arch/x86_64/hpet.h)
 */

#include <arch/x86_64/hpet.h>
#include <arch/x86_64/apic.h>
#include <drivers/acpi.h>
#include <mm/paging.h>
#include <kmsg.h>

#define HPET_CAP        0x000       // capabilities and id
#define HPET_CONFIG     0x010
#define HPET_STATUS     0x020
#define HPET_COUNTER    0x0F0
#define HPET_TN_CONFIG(n)   (0x100 + 0x20 * (n))
#define HPET_TN_COMP(n)     (0x108 + 0x20 * (n))

#define CFG_ENABLE      (1 << 0)
#define CFG_LEGACY      (1 << 1)

#define TN_INT_LEVEL    (1 << 1)
#define TN_INT_ENABLE   (1 << 2)
#define TN_PERIODIC     (1 << 3)
#define TN_PERIODIC_CAP (1 << 4)
#define TN_64BIT_CAP    (1 << 5)
#define TN_VAL_SET      (1 << 6)
#define TN_32BIT_MODE   (1 << 8)

static volatile uint8_t *regs = NULL;
static uint64_t period_fs = 0;
static int counter64 = 0;
static int ntimers = 0;
static uint16_t vendor = 0;

// NMI comparator
static int nmi_timer = -1;
static uint32_t nmi_gsi = 0;
static uint64_t nmi_period = 0;     // in counts
static int nmi_periodic = 0;

static uint64_t rd(uint32_t off) {
    return *(volatile uint64_t *) (regs + off);
}

static void wr(uint32_t off, uint64_t v) {
    *(volatile uint64_t *) (regs + off) = v;
}

int hpet_present() {
    return regs != NULL;
}

uint64_t hpet_period_fs() {
    return period_fs;
}

uint64_t hpet_mask() {
    return counter64 ? ~0ULL : 0xFFFFFFFFULL;
}

/**
 * The raw counter; the clock code extends 32 bit counters (it reads them often enough)
 */
uint64_t hpet_counter() {
    if(!regs)
        return 0;
    if(counter64)
        return rd(HPET_COUNTER);
    return *(volatile uint32_t *) (regs + HPET_COUNTER);
}

int hpet_init() {
    acpi_info_t *a = acpi_get_info();
    if(!a->present || !a->has_hpet || a->hpet_addr == 0)
        return 0;
    regs = (volatile uint8_t *) vmm_map_mmio(a->hpet_addr, 1024, 0);
    if(regs == NULL)
        return 0;
    uint64_t cap = rd(HPET_CAP);
    period_fs = cap >> 32;
    // The period must be at most 100 ns (10 MHz) and not 0
    if(period_fs == 0 || period_fs > 100000000ULL) {
        printk(KERN_WARNING "HPET: invalid period %lu fs\n", (unsigned long) period_fs);
        regs = NULL;
        return 0;
    }
    counter64 = (cap >> 13) & 1;
    ntimers = ((cap >> 8) & 0x1F) + 1;
    vendor = (cap >> 16) & 0xFFFF;
    // Comparators off, counter running, no legacy replacement (the PIT and RTC keep
    // their interrupts)
    for(int i = 0; i < ntimers; i++)
        wr(HPET_TN_CONFIG(i), rd(HPET_TN_CONFIG(i)) & ~(uint64_t) (TN_INT_ENABLE | TN_PERIODIC));
    wr(HPET_CONFIG, (rd(HPET_CONFIG) & ~(uint64_t) CFG_LEGACY) | CFG_ENABLE);
    printk("HPET: %lu.%03lu MHz, %d bit counter, %d comparators\n",
           (unsigned long) (1000000000ULL / period_fs), (unsigned long) (1000000000000ULL / period_fs % 1000),
           counter64 ? 64 : 32, ntimers);
    return 1;
}

int hpet_nmi_start(uint32_t period_ms) {
    if(!regs || !apic_enabled())
        return 0;
    // A comparator that can be routed to a free I/O APIC pin (QEMU allows only GSI 2,
    // the pin of the PIT: free when the local APIC timer replaced it)
    for(int i = ntimers - 1; i >= 0 && nmi_timer < 0; i--) {
        uint64_t cfg = rd(HPET_TN_CONFIG(i));
        uint32_t routes = cfg >> 32;
        for(int gsi = 0; gsi < 32; gsi++) {
            if((routes & (1u << gsi)) && ioapic_gsi_free(gsi)) {
                nmi_timer = i;
                nmi_gsi = gsi;
                nmi_periodic = (cfg & TN_PERIODIC_CAP) && (counter64 || !(cfg & TN_64BIT_CAP));
                break;
            }
        }
    }
    if(nmi_timer < 0)
        return 0;
    nmi_period = (uint64_t) period_ms * 1000000000000ULL / period_fs;
    uint64_t cfg = rd(HPET_TN_CONFIG(nmi_timer));
    cfg &= ~(uint64_t) (0x1F << 9) & ~(uint64_t) (TN_INT_LEVEL | TN_PERIODIC | TN_32BIT_MODE | (1 << 14));
    cfg |= (uint64_t) nmi_gsi << 9;
    if(!counter64)
        cfg |= TN_32BIT_MODE;
    if(nmi_periodic)
        cfg |= TN_PERIODIC | TN_VAL_SET;
    wr(HPET_TN_CONFIG(nmi_timer), cfg);
    uint64_t now = hpet_counter();
    wr(HPET_TN_COMP(nmi_timer), now + nmi_period);
    if(nmi_periodic)
        wr(HPET_TN_COMP(nmi_timer), nmi_period);   // the period (after VAL_SET)
    ioapic_route_nmi(nmi_gsi);
    wr(HPET_TN_CONFIG(nmi_timer), cfg | TN_INT_ENABLE);
    return 1;
}

void hpet_nmi_rearm() {
    if(nmi_timer >= 0 && !nmi_periodic)
        wr(HPET_TN_COMP(nmi_timer), hpet_counter() + nmi_period);
}

void hpet_text(textbuf_t *t) {
    if(!regs) {
        tb_printf(t, "HPET:            none\n");
        return;
    }
    tb_printf(t, "HPET:            %lu Hz, %d bit counter, %d comparators, vendor 0x%04x\n",
              (unsigned long) (1000000000000000ULL / period_fs), counter64 ? 64 : 32, ntimers, vendor);
    if(nmi_timer >= 0)
        tb_printf(t, "HPET watchdog:   comparator %d, GSI %u (NMI), %s\n", nmi_timer, nmi_gsi,
                  nmi_periodic ? "periodic" : "one-shot");
}
