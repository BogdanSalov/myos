/*
 * Starting the other CPUs (application processors, APs) and the CPU topology
 *
 * smp_boot (boot CPU, from kmain): copies kernel/arch/x86_64/trampoline.asm to AP_TRAMPOLINE,
 * then for each CPU of the ACPI MADT: a kernel stack, INIT, SIPI, SIPI, and
 * waits until the AP reached ap_entry. The AP compares its TSC with the boot
 * CPU's (kernel/arch/x86_64/clock.c) while the boot CPU answers, then sets up its own
 * descriptor tables, local APIC and timer, and is online.
 *
 * A started AP runs no threads until the scheduler gives it an idle thread
 * (main_proc -> sched_start_cpus): until then it waits in hlt and only takes
 * its timer (once a second), the TLB shootdown IPI and NMIs (panic). Then it
 * enters the scheduler (sched_enter_cpu, cpu_t.sched_ready). The hardware
 * interrupts (I/O APIC, MSI) all go to the boot CPU.
 *
 * Kernel command line: nosmp (only the boot CPU), maxcpus=N; crashtest=tsc and
 * crashtest=tscfail: CPU 1 acts as if its TSC were a second behind, which the
 * sync must find and fix (tsc), or give up on and leave the TSC (tscfail)
 */

#include <arch/x86_64/percpu.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/timer.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/tss.h>
#include <arch/x86_64/fpu.h>
#include <arch/x86_64/hal.h>
#include <mm/kstack.h>
#include <arch/x86_64/syscall.h>
#include <mm/paging.h>
#include <mm/mm.h>
#include <proc/atomic.h>
#include <boot_info.h>
#include <shared/string.h>
#include <kmsg.h>
#include <proc/sched.h>

extern uint8_t ap_trampoline_start[], ap_trampoline_end[], ap_trampoline_data[];

// The data part of kernel/arch/x86_64/trampoline.asm (same order)
struct ap_boot {
    uint64_t cr3;
    uint64_t efer;
    uint64_t stack;
    uint64_t entry;
    uint64_t cpu;
} __attribute__((packed));

// What the APs copy from the boot CPU
static uint64_t bsp_cr0, bsp_cr4, bsp_pat;
static int has_pat;
static volatile int ap_alive;       // the AP reached ap_entry
static int tsc_skew_test;

#define STACK_TOP(s)    ((uint64_t) (s) + KSTACK_PAGES * 4096)

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    asm volatile("cpuid" : "=a" (*a), "=b" (*b), "=c" (*c), "=d" (*d) : "a" (leaf), "c" (sub));
}

static uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a" (lo), "=d" (hi) : "c" (msr));
    return ((uint64_t) hi << 32) | lo;
}

static void wrmsr(uint32_t msr, uint64_t v) {
    asm volatile("wrmsr" : : "c" (msr), "a" ((uint32_t) v), "d" ((uint32_t) (v >> 32)));
}

/* ------------------------------------------------------------------------- */
/* Topology                                                                  */
/* ------------------------------------------------------------------------- */

// Bits needed for n values
static int bits_for(uint32_t n) {
    int b = 0;
    while((1u << b) < n)
        b++;
    return b;
}

/**
 * Package, core and thread of this CPU, from its x2APIC id split by the shifts
 * of CPUID 0x1F (V2 extended topology) or 0xB; older CPUs: the counts of
 * CPUID 1 and 4 (Intel) or 0x80000008 and 0x8000001E (AMD). Runs on the CPU c
 */
void cpu_topology_detect(cpu_t *c) {
    uint32_t a, b, cx, d, max, vendor_b;
    cpuid(0, 0, &max, &vendor_b, &cx, &d);
    int smt_bits = -1, pkg_bits = -1;
    uint32_t x2 = 0;
    uint32_t leaves[2] = {0x1F, 0xB};
    for(int l = 0; l < 2 && pkg_bits < 0; l++) {
        if(max < leaves[l])
            continue;
        cpuid(leaves[l], 0, &a, &b, &cx, &d);
        if(b == 0)
            continue;       // leaf not implemented
        for(uint32_t sub = 0; sub < 8; sub++) {
            cpuid(leaves[l], sub, &a, &b, &cx, &d);
            int type = (cx >> 8) & 0xFF;
            if(type == 0)
                break;
            x2 = d;
            if(type == 1)
                smt_bits = a & 0x1F;
            pkg_bits = a & 0x1F;        // the last level: everything below the package
        }
        if(smt_bits < 0)
            smt_bits = 0;
    }
    if(pkg_bits < 0) {
        cpuid(1, 0, &a, &b, &cx, &d);
        x2 = b >> 24;
        uint32_t logical = (d & (1 << 28)) ? (b >> 16) & 0xFF : 1;
        uint32_t cores = 1, maxext;
        cpuid(0x80000000, 0, &maxext, &b, &cx, &d);
        if(vendor_b == 0x756E6547 && max >= 4) {            // "Genu"ineIntel
            cpuid(4, 0, &a, &b, &cx, &d);
            if(a & 0x1F)
                cores = ((a >> 26) & 0x3F) + 1;
        } else if(vendor_b == 0x68747541 && maxext >= 0x80000008) {   // "Auth"enticAMD
            cpuid(0x80000008, 0, &a, &b, &cx, &d);
            int core_size = (cx >> 12) & 0xF;
            uint32_t threads = 1;
            if(maxext >= 0x8000001E) {
                cpuid(0x8000001E, 0, &a, &b, &cx, &d);
                threads = ((b >> 8) & 0xFF) + 1;
            }
            cores = core_size ? (1u << core_size) / threads : ((cx & 0xFF) + 1) / threads;
            if(cores == 0)
                cores = 1;
        }
        if(logical < cores)
            logical = cores;
        pkg_bits = bits_for(logical);
        smt_bits = pkg_bits - bits_for(cores);
        if(smt_bits < 0)
            smt_bits = 0;
    }
    c->x2apic_id = x2;
    c->smt_id = x2 & ((1u << smt_bits) - 1);
    c->core_id = (x2 >> smt_bits) & ((1u << (pkg_bits - smt_bits)) - 1);
    c->package_id = pkg_bits >= 32 ? 0 : x2 >> pkg_bits;
}

int cpu_smt_siblings(cpu_t *a, cpu_t *b) {
    return a != b && a->package_id == b->package_id && a->core_id == b->core_id;
}

// Threads per core among the started CPUs
static void count_smt() {
    for(int i = 0; i < cpu_count(); i++) {
        cpu_t *c = get_cpu(i);
        if(!c->online)
            continue;
        c->smt_threads = 1;
        for(int j = 0; j < cpu_count(); j++)
            if(get_cpu(j)->online && cpu_smt_siblings(c, get_cpu(j)))
                c->smt_threads++;
    }
}

/* ------------------------------------------------------------------------- */
/* AP side                                                                   */
/* ------------------------------------------------------------------------- */

/**
 * First C code of an AP (kernel/arch/x86_64/trampoline.asm): long mode, the kernel page
 * tables, its own stack, interrupts off. Never returns
 */
void ap_entry(cpu_t *c) {
    gdt_load();
    percpu_set_gs(c);
    c->pdir = get_kern_directory();     // the trampoline loaded the boot CPU's CR3 (kmain: the kernel's)
    idt_load();
    // Control registers as on the boot CPU (WP, FPU/SSE bits), then the FPU
    asm volatile("mov %0, %%cr0" : : "r" (bsp_cr0));
    asm volatile("mov %0, %%cr4" : : "r" (bsp_cr4));
    if(has_pat)
        wrmsr(0x277, bsp_pat);      // write combining for the framebuffer, as on CPU 0
    fpu_cpu_init();
    install_tss_cpu((void *) STACK_TOP(c->df_stack));
    syscall_init_cpu();
    lapic_init_ap();
    cpu_topology_detect(c);
    smp_mb();
    ap_alive = 1;
    tsc_sync_ap(c);
    timer_init_ap();
    smp_mb();
    c->online = 1;
    // Wait for the scheduler (sched_start_cpus gives this CPU its idle thread)
    while(1) {
        asm volatile("sti; hlt; cli");
        if(this_cpu_read(idle))
            sched_enter_cpu();
    }
}

/* ------------------------------------------------------------------------- */
/* Boot CPU side                                                             */
/* ------------------------------------------------------------------------- */

static int wait_flag(volatile int *flag, uint64_t ms) {
    uint64_t end = clock_ns() + ms * NSEC_PER_MSEC;
    while(!*flag) {
        if(clock_ns() > end)
            return 0;
        asm volatile("pause");
    }
    return 1;
}

/**
 * Starts one AP; 1 if it is online
 */
static int start_ap(cpu_t *c, struct ap_boot *boot) {
    void *stack = kstack_alloc(), *df = kstack_alloc();
    if(stack == NULL || df == NULL) {
        kstack_free(stack);
        kstack_free(df);
        printk(KERN_ERR "SMP: no memory for the stacks of CPU %d\n", c->id);
        return 0;
    }
    c->ap_stack = stack;
    c->df_stack = df;           // install_tss_cpu replaces it with the top
    boot->stack = STACK_TOP(stack);
    boot->cpu = (uint64_t) c;
    ap_alive = 0;
    tsc_sync_prepare();
    // crashtest=tsc|tscfail: CPU 1 reads its TSC as if it were a second behind
    if(c->id == 1 && tsc_skew_test)
        tsc_sync_simulate(-(int64_t) (tsc_hz() ? tsc_hz() : 1000000000ULL), tsc_skew_test == 1);
    smp_mb();

    printk(KERN_DEBUG "SMP: starting CPU %d (APIC id %u)\n", c->id, c->apic_id);
    // INIT, 10 ms, SIPI, 200 us, SIPI (a started CPU ignores the second one)
    lapic_send_init(c->apic_id);
    mdelay(10);
    for(int i = 0; i < 2 && !ap_alive; i++) {
        lapic_send_sipi(c->apic_id, AP_TRAMPOLINE >> 12);
        udelay(200);
    }
    // Emulators without hardware help can be slow to get there
    if(!wait_flag(&ap_alive, 1000)) {
        printk(KERN_WARNING "SMP: CPU %d (APIC id %u) did not start\n", c->id, c->apic_id);
        // Its stacks stay: it might still wake up and use them
        return 0;
    }
    if(!tsc_sync_bsp()) {
        printk(KERN_ERR "SMP: CPU %d stopped answering while its TSC was compared\n", c->id);
        return 0;
    }
    if(c->tsc_sync == TSC_SYNC_FAILED)
        printk(KERN_WARNING "SMP: TSC of CPU %d is %ld cycles off CPU 0's and can't be moved\n", c->id,
               (long) c->tsc_skew);
    else if(c->tsc_sync == TSC_SYNC_ADJUSTED)
        printk("SMP: TSC of CPU %d moved by %ld cycles (left: %ld, round trip %lu)\n", c->id,
               (long) c->tsc_adjusted, (long) c->tsc_skew, (unsigned long) c->tsc_rtt);
    if(c->tsc_sync == TSC_SYNC_FAILED)
        clock_tsc_unsynced();
    if(!wait_flag(&c->online, 1000)) {
        printk(KERN_WARNING "SMP: CPU %d started but did not get online\n", c->id);
        return 0;
    }
    return 1;
}

void smp_boot() {
    cpu_t *bsp = this_cpu();
    cpu_topology_detect(bsp);
    bsp->smt_threads = 1;
    char val[8];
    int max = MAX_CPUS;
    if(cmdline_get("maxcpus", val, sizeof(val)))
        max = atoi(val) > 0 ? atoi(val) : 1;
    if(cmdline_get("nosmp", val, sizeof(val)))
        max = 1;
    char crash[16];
    if(cmdline_get("crashtest", crash, sizeof(crash)))
        tsc_skew_test = strcmp(crash, "tsc") == 0 ? 1 : strcmp(crash, "tscfail") == 0 ? 2 : 0;
    if(!apic_enabled() || cpu_count() < 2 || max < 2)
        return;
    if(!smp_page_ok()) {
        printk(KERN_WARNING "SMP: page 0x%x is not free RAM, the other CPUs stay off\n", AP_TRAMPOLINE);
        return;
    }

    uint64_t efer;
    asm volatile("mov %%cr0, %0" : "=r" (bsp_cr0));
    asm volatile("mov %%cr4, %0" : "=r" (bsp_cr4));
    efer = rdmsr(0xC0000080);
    uint32_t a, b, cx, d;
    cpuid(1, 0, &a, &b, &cx, &d);
    has_pat = (d >> 16) & 1;
    if(has_pat)
        bsp_pat = rdmsr(0x277);

    // The start code in low memory (identity mapped), its data after it
    uint64_t len = ap_trampoline_end - ap_trampoline_start;
    uint8_t *page = (uint8_t *) PHYS_TO_VIRT(AP_TRAMPOLINE);
    memcpy(page, ap_trampoline_start, len);
    struct ap_boot *boot = (struct ap_boot *) (page + (ap_trampoline_data - ap_trampoline_start));
    uint64_t cr3;
    asm volatile("mov %%cr3, %0" : "=r" (cr3));
    boot->cr3 = cr3;
    // Without LMA (bit 10, "long mode active"): the AP writes this value with paging
    // still off, and a real CPU may refuse LMA there (#GP with no IDT = triple fault,
    // which resets the whole PC). Linux clears it too. LMA comes on with paging
    boot->efer = efer & ~(1ULL << 10);
    boot->entry = (uint64_t) &ap_entry;

    int started = 1;
    uint64_t t0 = clock_ns();
    for(int i = 1; i < cpu_count() && started < max; i++)
        started += start_ap(get_cpu(i), boot);
    count_smt();

    int cores = 0;
    for(int i = 0; i < cpu_count(); i++) {
        cpu_t *c = get_cpu(i);
        if(c->online && c->smt_id == 0)
            cores++;
    }
    printk("SMP: %d of %d CPUs running (%d core%s%s), started in %lu ms, TSC %s\n", started, cpu_count(), cores,
           cores == 1 ? "" : "s", started > cores ? ", hyper-threading" : "",
           (unsigned long) ((clock_ns() - t0) / NSEC_PER_MSEC), tsc_synchronized() ? "in step" : "NOT in step");
}
