/*
 * Local APIC and I/O APIC (kernel/include/arch/x86_64/apic.h)
 *
 * The local APIC (one per CPU, at the address in the MADT) receives the
 * interrupts and needs an end of interrupt (EOI register). The I/O APIC
 * forwards the pins of the board (global system interrupts, GSI) to vectors;
 * the ISA IRQs may be on other pins (interrupt source overrides in the MADT:
 * the timer IRQ 0 is usually GSI 2). PCI devices with MSI/MSI-X write their
 * vector directly to the local APIC
 */

#include <proc/spinlock.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/hal.h>
#include <arch/x86_64/idt.h>
#include <drivers/acpi.h>
#include <drivers/io.h>
#include <mm/paging.h>
#include <kmsg.h>
#include <panic.h>
#include <boot_info.h>
#include <proc/mutex.h>
#include <arch/x86_64/percpu.h>
#include <drivers/pci.h>

#define LAPIC_ID        0x20
#define LAPIC_TPR       0x80
#define LAPIC_EOI       0xB0
#define LAPIC_SVR       0xF0
#define LAPIC_LVT_TIMER 0x320
#define LAPIC_LVT_LINT0 0x350
#define LAPIC_LVT_ERROR 0x370
#define LAPIC_ESR       0x280
#define LAPIC_ICR_LOW   0x300
#define LAPIC_ICR_HIGH  0x310

#define IOAPIC_VER      0x01
#define IOAPIC_REDIR    0x10

static volatile uint32_t *lapic = NULL;
static int enabled = 0;
static uint32_t bsp_id = 0;
static uint8_t msi_used[IRQ_MSI_LAST - IRQ_MSI_FIRST + 1];     // vectors given out (ioapic_lock)

typedef struct {
    volatile uint32_t *regs;
    uint32_t gsi_base;
    uint32_t count;
} ioapic_t;

static ioapic_t ioapics[ACPI_MAX_IOAPIC];
static int nioapic = 0;

/*
 * x2APIC: many real PCs (most recent Intel laptops) leave the local APICs in x2APIC
 * mode (IA32_APIC_BASE bit 10), and some CPUs can't even go back (xAPIC disabled by
 * the firmware). In that mode the memory mapped registers don't work: the same
 * registers are MSRs 0x800 + offset / 16, the ICR is one 64 bit MSR (destination in
 * the high half, no delivery status bit) and the ID register holds the whole 32 bit
 * id. lapic_read/lapic_write hide it: the callers keep the xAPIC layout (the ID in
 * bits 24-31, 8 bit ids). The mode is the firmware's: kept as it was handed over
 */
#define MSR_APIC_BASE   0x1B
#define APIC_BASE_EN    (1 << 11)
#define APIC_BASE_EXTD  (1 << 10)
#define X2APIC_MSR(reg) (0x800 + ((reg) >> 4))

static int x2apic;

int apic_is_x2apic() {
    return x2apic;
}

uint32_t lapic_read(uint32_t reg) {
    if(x2apic)
        return (uint32_t) msr_read(X2APIC_MSR(reg));
    return lapic[reg / 4];
}

void lapic_write(uint32_t reg, uint32_t v) {
    if(x2apic) {
        msr_write(X2APIC_MSR(reg), v);
        return;
    }
    lapic[reg / 4] = v;
    (void) lapic[LAPIC_ID / 4];     // wait for the write
}

// Sends an IPI: low = the ICR low word (vector, delivery, shorthand), dest = APIC id
static void lapic_icr(uint32_t dest, uint32_t low) {
    if(x2apic) {
        // Unlike the memory mapped ICR, this wrmsr doesn't wait for earlier
        // stores: without the fences the other CPU may take the interrupt
        // before it can see what the IPI is about (tlb_pending)
        asm volatile("mfence; lfence" : : : "memory");
        msr_write(X2APIC_MSR(LAPIC_ICR_LOW), ((uint64_t) dest << 32) | low);
        return;
    }
    lapic_write(LAPIC_ICR_HIGH, (uint32_t) dest << 24);
    lapic_write(LAPIC_ICR_LOW, low);
}

// The previous IPI has left (xAPIC delivery status; x2APIC has none: always ready)
static int icr_busy() {
    return !x2apic && (lapic_read(LAPIC_ICR_LOW) & (1 << 12));
}

// This CPU's local APIC on, in the mode chosen by apic_init
static void lapic_enable_cpu() {
    uint64_t v = msr_read(MSR_APIC_BASE);
    if(x2apic) {
        // xAPIC -> x2APIC: EN first, then EXTD (an AP the firmware left in xAPIC mode)
        if(!(v & APIC_BASE_EN))
            msr_write(MSR_APIC_BASE, v |= APIC_BASE_EN);
        if(!(v & APIC_BASE_EXTD))
            msr_write(MSR_APIC_BASE, v | APIC_BASE_EXTD);
    } else {
        // x2APIC -> xAPIC must go through "disabled"
        if(v & APIC_BASE_EXTD)
            msr_write(MSR_APIC_BASE, v & ~(uint64_t) (APIC_BASE_EN | APIC_BASE_EXTD));
        msr_write(MSR_APIC_BASE, (v & ~(uint64_t) APIC_BASE_EXTD) | APIC_BASE_EN);
    }
}

static spinlock_t ioapic_lock = RSPINLOCK_INIT("ioapic");

static uint32_t ioapic_read(ioapic_t *io, uint32_t reg) {
    io->regs[0] = reg;
    return io->regs[4];
}

static void ioapic_write(ioapic_t *io, uint32_t reg, uint32_t v) {
    io->regs[0] = reg;
    io->regs[4] = v;
}

static ioapic_t *ioapic_for(uint32_t gsi) {
    for(int i = 0; i < nioapic; i++)
        if(gsi >= ioapics[i].gsi_base && gsi < ioapics[i].gsi_base + ioapics[i].count)
            return &ioapics[i];
    return NULL;
}

/*
 * Device vectors and the CPU each goes to (ioapic_lock). kind: an I/O APIC pin
 * (gsi) or MSI/MSI-X (kernel/drivers/pci/pci.c rewrites the address)
 */
#define VEC_NONE    0
#define VEC_PIN     1
#define VEC_MSI     2
static uint8_t vec_kind[256];
static uint8_t vec_masked[256];
static uint32_t vec_gsi[256];
static int vec_cpu[256];        // cpu_t id (0: the boot CPU)
static int balancing = 0;           // irq_balance ran: new vectors take the next CPU
static int balance_next = 0;        // index in balance_order of the next one
static int balance_order[255]; // CPU ids: one per physical core first, then their siblings
static int balance_n = 0;

/* Compatibility-format IOAPIC/MSI destinations exclude the broadcast ID. */
static int irq_cpu_reachable(const cpu_t *cpu) {
    return cpu && cpu->online && cpu->apic_id < 255;
}

static uint8_t irq_cpu_apic(int cpu) {
    cpu_t *c = get_cpu(cpu);
    return irq_cpu_reachable(c) ? (uint8_t) c->apic_id : (uint8_t) bsp_id;
}

// The next CPU for a new device vector (ioapic_lock held)
static int next_balance_cpu() {
    if(!balancing || balance_n == 0)
        return 0;
    int cpu = balance_order[balance_next % balance_n];
    balance_next++;
    return cpu;
}

// delivery: 0 fixed, 4 NMI (to the boot CPU)
static void route_mode(uint32_t gsi, uint8_t vector, int delivery, int active_low, int level, int masked) {
    ioapic_t *io = ioapic_for(gsi);
    if(io == NULL)
        return;
    uint32_t pin = gsi - io->gsi_base;
    uint32_t lo = vector | (delivery << 8) | (active_low ? (1 << 13) : 0) | (level ? (1 << 15) : 0) |
                  (masked ? (1 << 16) : 0);
    // Register select + data: one CPU at a time
    uint64_t flags = spin_lock_irqsave(&ioapic_lock);
    uint8_t dest = bsp_id;
    if(delivery == 0) {
        if(vec_kind[vector] != VEC_PIN || vec_gsi[vector] != gsi) {
            vec_kind[vector] = VEC_PIN;
            vec_gsi[vector] = gsi;
            vec_cpu[vector] = next_balance_cpu();
        }
        vec_masked[vector] = masked;
        dest = irq_cpu_apic(vec_cpu[vector]);
    }
    ioapic_write(io, IOAPIC_REDIR + pin * 2 + 1, (uint32_t) dest << 24);
    ioapic_write(io, IOAPIC_REDIR + pin * 2, lo);
    spin_unlock_irqrestore(&ioapic_lock, flags);
}

// Sends the vector to CPU cpu (ioapic_lock held)
static int retarget(uint8_t vector, int cpu) {
    cpu_t *target = get_cpu(cpu);
    if(!irq_cpu_reachable(target))
        return -1;
    uint8_t apic = target->apic_id;
    if(vec_kind[vector] == VEC_PIN) {
        ioapic_t *io = ioapic_for(vec_gsi[vector]);
        if(io == NULL)
            return -1;
        // Only the destination (high half): the pin stays as it is meanwhile
        ioapic_write(io, IOAPIC_REDIR + (vec_gsi[vector] - io->gsi_base) * 2 + 1, (uint32_t) apic << 24);
    } else if(vec_kind[vector] == VEC_MSI) {
        if(pci_msi_retarget(vector, apic) < 0)
            return -1;
    } else {
        return -1;
    }
    vec_cpu[vector] = cpu;
    return 0;
}

int irq_set_cpu(uint8_t vector, int cpu) {
    cpu_t *c = get_cpu(cpu);
    if(!enabled || c == NULL || !c->online)
        return -1;
    uint64_t flags = spin_lock_irqsave(&ioapic_lock);
    int r = retarget(vector, cpu);
    spin_unlock_irqrestore(&ioapic_lock, flags);
    return r;
}

int irq_get_cpu(uint8_t vector) {
    if(!enabled || vec_kind[vector] == VEC_NONE || vec_masked[vector])
        return -1;
    return vec_cpu[vector];
}

uint8_t irq_vector_apic(uint8_t vector) {
    uint64_t flags = spin_lock_irqsave(&ioapic_lock);
    if(vec_kind[vector] != VEC_MSI)
        vec_cpu[vector] = next_balance_cpu();
    uint8_t apic = irq_cpu_apic(vec_cpu[vector]);
    spin_unlock_irqrestore(&ioapic_lock, flags);
    return apic;
}

void irq_msi_register(uint8_t vector) {
    uint64_t flags = spin_lock_irqsave(&ioapic_lock);
    vec_kind[vector] = VEC_MSI;
    vec_masked[vector] = 0;
    spin_unlock_irqrestore(&ioapic_lock, flags);
}

/**
 * The device interrupts go to all the CPUs that run the scheduler, round robin:
 * the first hardware thread of each physical core, then the second ones, and
 * starting after the boot CPU (it handles the timer of the early boot, the
 * console...). Called once the scheduler runs on every CPU
 */
void irq_balance() {
    char flag[4];
    if(!enabled || cpu_online_count() < 2)
        return;
    if(cmdline_get("noirqbalance", flag, sizeof(flag))) {
        printk("IRQ: device interrupts stay on CPU 0 (noirqbalance)\n");
        return;
    }
    uint64_t flags = spin_lock_irqsave(&ioapic_lock);
    balance_n = 0;
    for(int pass = 0; pass < 2; pass++) {
        for(int i = 0; i < cpu_count(); i++) {
            cpu_t *c = get_cpu(i);
            if(!irq_cpu_reachable(c) || !c->sched_ready)
                continue;
            if((pass == 0) == (c->smt_id == 0))
                balance_order[balance_n++] = i;
        }
    }
    balancing = 1;
    balance_next = balance_n > 1 ? 1 : 0;
    int moved = 0;
    for(int v = 0; v < 256; v++) {
        if(vec_kind[v] == VEC_NONE || vec_masked[v])
            continue;
        if(retarget(v, next_balance_cpu()) == 0)
            moved++;
    }
    spin_unlock_irqrestore(&ioapic_lock, flags);
    printk("IRQ: %d device interrupt%s spread over %d CPUs\n", moved, moved == 1 ? "" : "s", balance_n);
}

static void route(uint32_t gsi, uint8_t vector, int active_low, int level, int masked) {
    route_mode(gsi, vector, 0, active_low, level, masked);
}

int ioapic_has_gsi(uint32_t gsi) {
    return enabled && ioapic_for(gsi) != NULL;
}

// GSIs of the ISA interrupts no longer used (the PIT after timer_init)
static uint32_t isa_released = 0;

/**
 * A pin no ISA interrupt uses (one with a handler, or the timer)
 */
int ioapic_gsi_free(uint32_t gsi) {
    if(!ioapic_has_gsi(gsi))
        return 0;
    acpi_info_t *a = acpi_get_info();
    for(int irq = 0; irq < 16; irq++) {
        if(a->isa_gsi[irq] != gsi || (isa_released & (1u << irq)))
            continue;
        if(irq == 2)
            continue;   // the cascade of the 8259s: no interrupt
        if(irq == 0 || idt_has_handler(IRQ_VECTOR_BASE + irq))
            return 0;
    }
    return 1;
}

void ioapic_route_nmi(uint32_t gsi) {
    uint64_t flags = spin_lock_irqsave(&ioapic_lock);
    route_mode(gsi, 2, 4, 0, 0, 0);
    spin_unlock_irqrestore(&ioapic_lock, flags);
}

/**
 * An ISA interrupt not wanted any more (the PIT when the local APIC timer takes over)
 */
void irq_disable_isa(int irq) {
    if(!enabled || irq < 0 || irq >= 16)
        return;
    acpi_info_t *a = acpi_get_info();
    uint64_t flags = spin_lock_irqsave(&ioapic_lock);
    route(a->isa_gsi[irq], IRQ_VECTOR_BASE + irq, 0, 0, 1);
    isa_released |= 1u << irq;
    spin_unlock_irqrestore(&ioapic_lock, flags);
}

/**
 * Inter-processor interrupt to the local APIC apic_id (also to itself). The
 * other CPUs get them to run the scheduler, to flush their TLB, and to start
 */
void lapic_send_ipi(uint32_t dest, uint8_t vector) {
    if(!enabled)
        return;
    uint64_t flags = irq_save();
    while(icr_busy())                               // the previous one is still being sent
        asm volatile("pause");
    lapic_icr(dest, vector);                        // fixed delivery, physical destination
    irq_restore(flags);
}

// NMI to every CPU but this one (a panic stops them)
void lapic_send_nmi_others() {
    if(!enabled)
        return;
    lapic_icr(0, (4 << 8) | (3 << 18));             // NMI, shorthand: all excluding self
}

void lapic_send_self_ipi(uint8_t vector) {
    if(!enabled)
        return;
    uint64_t flags = irq_save();
    while(icr_busy())
        asm volatile("pause");
    lapic_icr(0, vector | (1 << 18));               // destination shorthand: self
    irq_restore(flags);
}

/**
 * INIT to another CPU (assert, then deassert for the old APICs that need it)
 */
static void icr_wait() {
    for(int i = 0; i < 1000000 && icr_busy(); i++)
        asm volatile("pause");
}

void lapic_send_init(uint32_t dest) {
    if(!enabled)
        return;
    uint64_t flags = irq_save();
    lapic_write(LAPIC_ESR, 0);
    icr_wait();
    lapic_icr(dest, (5 << 8) | (1 << 14) | (1 << 15));  // INIT, level, assert
    icr_wait();
    if(!x2apic)                                         // x2APIC has no deassert
        lapic_icr(dest, (5 << 8) | (1 << 15));          // INIT, level, deassert
    icr_wait();
    irq_restore(flags);
}

/**
 * Startup IPI: the CPU starts in real mode at page * 4096
 */
void lapic_send_sipi(uint32_t dest, uint8_t page) {
    if(!enabled)
        return;
    uint64_t flags = irq_save();
    lapic_write(LAPIC_ESR, 0);
    icr_wait();
    lapic_icr(dest, (6 << 8) | page);
    icr_wait();
    irq_restore(flags);
}

/**
 * The local APIC of an AP (on the AP, interrupts off): the same setup as the
 * boot CPU's in apic_init, the timer is programmed by timer_init_ap
 */
void lapic_init_ap() {
    lapic_enable_cpu();
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_LVT_TIMER, (1 << 16) | IRQ_LOCAL_TIMER);
    lapic_write(LAPIC_LVT_LINT0, 1 << 16);
    lapic_write(LAPIC_LVT_ERROR, 1 << 16);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_SVR, IRQ_SPURIOUS | 0x100);
    lapic_write(LAPIC_EOI, 0);
}

uint32_t lapic_id() {
    uint32_t id = lapic_read(LAPIC_ID);
    return x2apic ? id : id >> 24;
}

int apic_enabled() {
    return enabled;
}

uint32_t apic_id() {
    return bsp_id;
}

int irq_is_hardware(uint64_t vector) {
    return (vector >= IRQ_VECTOR_BASE && vector < IRQ_VECTOR_BASE + 16) ||
           (vector >= IRQ_MSI_FIRST && vector <= IRQ_MSI_LAST) ||
           vector == IRQ_LOCAL_TIMER || (vector >= IRQ_IPI_FIRST && vector <= IRQ_IPI_LAST);
}

void irq_eoi(uint64_t vector) {
    if(enabled) {
        if(irq_is_hardware(vector))
            lapic_write(LAPIC_EOI, 0);
        return;
    }
    if(vector >= IRQ_VECTOR_BASE && vector < IRQ_VECTOR_BASE + 16) {
        if(vector >= IRQ_VECTOR_BASE + 8)
            outportb(0xA0, 0x20);
        outportb(0x20, 0x20);
    }
}

void irq_enable_isa(int irq) {
    if(!enabled || irq < 0 || irq >= 16 || irq == 2)
        return;
    acpi_info_t *a = acpi_get_info();
    uint16_t f = a->isa_flags[irq];
    // ISA default: active high, edge triggered
    int active_low = (f & 3) == 3;
    int level = ((f >> 2) & 3) == 3;
    uint64_t flags = spin_lock_irqsave(&ioapic_lock);
    route(a->isa_gsi[irq], IRQ_VECTOR_BASE + irq, active_low, level, 0);
    spin_unlock_irqrestore(&ioapic_lock, flags);
}

uint8_t irq_alloc_vector() {
    uint64_t flags = spin_lock_irqsave(&ioapic_lock);
    uint8_t v = 0;
    for(int i = 0; enabled && v == 0 && i < (int) sizeof(msi_used); i++)
        if(!msi_used[i]) {
            msi_used[i] = 1;
            v = IRQ_MSI_FIRST + i;
        }
    spin_unlock_irqrestore(&ioapic_lock, flags);
    return v;
}

void irq_free_vector(uint8_t vector) {
    if(vector < IRQ_MSI_FIRST || vector > IRQ_MSI_LAST)
        return;
    uint64_t flags = spin_lock_irqsave(&ioapic_lock);
    vec_kind[vector] = VEC_NONE;
    msi_used[vector - IRQ_MSI_FIRST] = 0;
    spin_unlock_irqrestore(&ioapic_lock, flags);
}

static int has_x2apic_cpu() {
    uint32_t a, b, c, d;
    asm volatile("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (1), "c" (0));
    return (c >> 21) & 1;
}

static int has_lapic_cpu() {
    uint32_t a, b, c, d;
    asm volatile("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (1), "c" (0));
    return (d >> 9) & 1;
}

/**
 * Switches from the 8259s to the APICs (interrupts must be off). The ISA
 * interrupts that already have a handler (and the timer) are routed
 */
void apic_init() {
    char flag[4];
    acpi_info_t *a = acpi_get_info();
    if(cmdline_get("noapic", flag, sizeof(flag))) {
        printk("APIC: off (noapic), using the 8259 PICs\n");
        return;
    }
    if(!a->present || a->lapic_addr == 0 || a->nioapic == 0 || !has_lapic_cpu()) {
        printk("APIC: not described by ACPI, using the 8259 PICs\n");
        return;
    }
    
    // Local APIC: enabled in the MSR, then by the spurious vector register.
    // x2APIC mode when the firmware left it on (see lapic_read)
    uint64_t apic_base = msr_read(MSR_APIC_BASE);
    uint64_t base = apic_base & 0xFFFFFF000ULL;
    if(base == 0)
        base = a->lapic_addr;
    x2apic = (apic_base & (APIC_BASE_EN | APIC_BASE_EXTD)) == (APIC_BASE_EN | APIC_BASE_EXTD);
    int needs_x2apic = 0;
    for(int i = 0; i < a->ncpus; i++)
        needs_x2apic |= a->cpu_apic_id[i] >= 255;
    if(has_x2apic_cpu() && (cmdline_get("x2apic", flag, sizeof(flag)) || needs_x2apic))
        x2apic = 1;
    if(cmdline_get("nox2apic", flag, sizeof(flag)))
        x2apic = 0;
    if(needs_x2apic && !x2apic)
        printk(KERN_WARNING "APIC: CPUs with IDs above 254 require x2APIC\n");
    lapic_enable_cpu();
    lapic = (volatile uint32_t *) vmm_map_mmio(base, 4096, 0);
    if(x2apic)
        printk("APIC: x2APIC mode, APIC id %u\n", lapic_id());
    for(int i = 0; i < a->nioapic; i++) {
        ioapic_t *io = &ioapics[nioapic];
        io->regs = (volatile uint32_t *) vmm_map_mmio(a->ioapic_addr[i], 4096, 0);
        if(io->regs == NULL)
            continue;
        io->gsi_base = a->ioapic_gsi[i];
        io->count = ((ioapic_read(io, IOAPIC_VER) >> 16) & 0xFF) + 1;
        nioapic++;
    }
    if(lapic == NULL || nioapic == 0) {
        printk(KERN_WARNING "APIC: can't map the registers, using the 8259 PICs\n");
        lapic = NULL;
        nioapic = 0;
        return;
    }
    bsp_id = lapic_id();
    if(bsp_id >= 255)
        panic("APIC: boot CPU ID %u needs interrupt remapping for device IRQs", bsp_id);
    
    // Every pin masked, then the 8259s masked too (their pending interrupts are lost:
    // the drivers that need them are routed below)
    for(int i = 0; i < nioapic; i++)
        for(uint32_t p = 0; p < ioapics[i].count; p++)
            ioapic_write(&ioapics[i], IOAPIC_REDIR + p * 2, 1 << 16);
    outportb(0xA1, 0xFF);
    outportb(0x21, 0xFF);
    
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_LVT_TIMER, (1 << 16) | IRQ_LOCAL_TIMER);
    lapic_write(LAPIC_LVT_LINT0, 1 << 16);
    lapic_write(LAPIC_LVT_ERROR, 1 << 16);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_SVR, IRQ_SPURIOUS | 0x100);
    lapic_write(LAPIC_EOI, 0);
    enabled = 1;
    
    for(int irq = 0; irq < 16; irq++)
        if(irq == 0 || idt_has_handler(IRQ_VECTOR_BASE + irq))
            irq_enable_isa(irq);
    printk("APIC: local APIC id %u, %d I/O APIC%s, timer on GSI %u\n", bsp_id, nioapic,
           nioapic == 1 ? "" : "s", a->isa_gsi[0]);
}
