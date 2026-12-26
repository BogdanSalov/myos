/*
 * Starting the other CPUs (application processors, APs) and the CPU topology
 *
 * The BSP issues INIT and SIPI in batches. A trampoline selects the AP's
 * immutable startup record using its local APIC ID. The BSP then compares
 * TSCs individually and releases initialized APs to the scheduler.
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
#include <mm/kheap.h>
#include <arch/x86_64/syscall.h>
#include <mm/paging.h>
#include <mm/mm.h>
#include <proc/atomic.h>
#include <boot_info.h>
#include <shared/string.h>
#include <kmsg.h>
#include <proc/sched.h>

extern uint8_t ap_trampoline_start[], ap_trampoline_end[], ap_trampoline_data[];

/* The trampoline assembles these layouts without a C stack. */
struct ap_start {
    uint32_t apic_id;
    uint32_t reserved;
    uint64_t stack;
    cpu_t *cpu;
};
struct ap_boot {
    uint64_t cr3;
    uint64_t efer;
    uint64_t entry;
    const struct ap_start *cpus;
    uint32_t count;
    uint32_t x2apic;
};

_Static_assert(sizeof(struct ap_start) == 24 &&
               __builtin_offsetof(struct ap_start, stack) == 8 &&
               __builtin_offsetof(struct ap_start, cpu) == 16, "AP trampoline CPU layout");
_Static_assert(sizeof(struct ap_boot) == 40 &&
               __builtin_offsetof(struct ap_boot, x2apic) == 36, "AP trampoline data layout");

enum { AP_STARTING, AP_ARRIVED, AP_SYNC, AP_ACCEPTED, AP_READY, AP_FAILED };
#define AP_BATCH 32

static uint64_t bsp_cr0, bsp_cr4, bsp_pat;
static int has_pat, release_aps;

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

/* Build each core's circular list once. Scheduling only walks its siblings. */
static int build_smt_groups(void) {
    int cores = 0;
    for(int i = 0; i < cpu_count(); i++) {
        cpu_t *c = get_cpu(i);
        if(!c->online)
            continue;
        c->smt_next = c;
        c->smt_threads = 1;
        int j;
        for(j = 0; j < i; j++) {
            cpu_t *peer = get_cpu(j);
            if(!peer->online || !cpu_smt_siblings(c, peer))
                continue;
            c->smt_next = peer->smt_next;
            peer->smt_next = c;
            c->smt_threads = peer->smt_threads + 1;
            for(cpu_t *sibling = c->smt_next; sibling != c; sibling = sibling->smt_next)
                sibling->smt_threads = c->smt_threads;
            break;
        }
        if(j == i)
            cores++;
    }
    return cores;
}

/* ------------------------------------------------------------------------- */
/* AP side                                                                   */
/* ------------------------------------------------------------------------- */

/**
 * First C code of an AP (kernel/arch/x86_64/trampoline.asm): long mode, the kernel page
 * tables, its own stack, interrupts off. Never returns
 */
void ap_entry(cpu_t *c) {
    percpu_set_gs(c);
    gdt_init();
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
    int expected = AP_STARTING;
    if(!__atomic_compare_exchange_n(&c->ap_stage, &expected, AP_ARRIVED, 0,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        goto failed;
    int stage;
    while((stage = __atomic_load_n(&c->ap_stage, __ATOMIC_ACQUIRE)) == AP_ARRIVED)
        asm volatile("sti; hlt; cli" ::: "memory");
    if(stage != AP_SYNC)
        goto failed;
    tsc_sync_ap(c);
    while((stage = __atomic_load_n(&c->ap_stage, __ATOMIC_ACQUIRE)) == AP_SYNC)
        asm volatile("sti; hlt; cli" ::: "memory");
    if(stage != AP_ACCEPTED)
        goto failed;

    /* Only the BSP may switch the clock source while synchronizing the APs. */
    while(!__atomic_load_n(&release_aps, __ATOMIC_ACQUIRE))
        asm volatile("sti; hlt; cli" ::: "memory");
    timer_init_ap();
    expected = AP_ACCEPTED;
    if(!__atomic_compare_exchange_n(&c->ap_stage, &expected, AP_READY, 0,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        goto failed;
    // Wait for the scheduler (sched_start_cpus gives this CPU its idle thread)
    while(1) {
        asm volatile("sti; hlt; cli");
        if(this_cpu_read(idle))
            sched_enter_cpu();
    }
failed:
    for(;;)
        asm volatile("cli; hlt");
}

/* ------------------------------------------------------------------------- */
/* Boot CPU side                                                             */
/* ------------------------------------------------------------------------- */

static int prepare_ap(struct ap_start *start) {
    cpu_t *c = start->cpu;
    void *stacks[4] = {0};
    for(int i = 0; i < 4; i++) {
        stacks[i] = kstack_alloc();
        if(!stacks[i]) {
            for(int j = 0; j < i; j++)
                kstack_free(stacks[j]);
            printk(KERN_WARNING "SMP: no memory for CPU %d stacks\n", c->id);
            return 0;
        }
    }
    c->ap_stack = stacks[0];
    c->df_stack = stacks[1];
    c->ist_stacks[0] = stacks[2];
    c->ist_stacks[1] = stacks[3];
    start->stack = STACK_TOP(c->ap_stack);
    return 1;
}

static void launch_batch(cpu_t **batch, int count) {
    smp_mb();
    for(int i = 0; i < count; i++)
        lapic_send_init(batch[i]->apic_id);
    mdelay(10);
    for(int attempt = 0; attempt < 2; attempt++) {
        for(int i = 0; i < count; i++) {
            cpu_t *c = batch[i];
            if(__atomic_load_n(&c->ap_stage, __ATOMIC_ACQUIRE) == AP_STARTING)
                lapic_send_sipi(c->apic_id, AP_TRAMPOLINE >> 12);
        }
        udelay(200);
    }
}

static int sync_ap(cpu_t *c, uint64_t deadline) {
    while(__atomic_load_n(&c->ap_stage, __ATOMIC_ACQUIRE) == AP_STARTING && clock_ns() < deadline)
        cpu_relax();
    int expected = AP_ARRIVED;
    if(!__atomic_compare_exchange_n(&c->ap_stage, &expected, AP_SYNC, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        printk(KERN_WARNING "SMP: CPU %d (APIC id %u) did not start\n", c->id, c->apic_id);
        goto failed;
    }
    lapic_send_ipi(c->apic_id, IRQ_IPI_RESCHED);
    if(!tsc_sync_bsp(c)) {
        printk(KERN_ERR "SMP: CPU %d stopped answering during TSC synchronization\n", c->id);
        goto failed;
    }
    if(c->tsc_sync == TSC_SYNC_FAILED) {
        printk(KERN_WARNING "SMP: TSC of CPU %d is %ld cycles off CPU 0's and can't be moved\n",
               c->id, (long) c->tsc_skew);
        clock_tsc_unsynced();
        if(clock_source() == CLOCK_SRC_TSC)
            goto failed;
    } else if(c->tsc_sync == TSC_SYNC_ADJUSTED) {
        printk("SMP: TSC of CPU %d moved by %ld cycles (left: %ld, round trip %lu)\n", c->id,
               (long) c->tsc_adjusted, (long) c->tsc_skew, (unsigned long) c->tsc_rtt);
    }
    __atomic_store_n(&c->ap_stage, AP_ACCEPTED, __ATOMIC_RELEASE);
    return 1;
    int prior;
failed:
    /* A late AP can still read its trampoline record and use its stacks. */
    prior = __atomic_exchange_n(&c->ap_stage, AP_FAILED, __ATOMIC_ACQ_REL);
    if(prior == AP_ARRIVED || prior == AP_SYNC)
        lapic_send_ipi(c->apic_id, IRQ_IPI_RESCHED);
    return 0;
}

void smp_boot() {
    cpu_t *bsp = this_cpu();
    cpu_topology_detect(bsp);
    bsp->smt_threads = 1;
    char val[8];
    int max = cpu_count();
    if(cmdline_get("maxcpus", val, sizeof(val)))
        max = atoi(val) > 0 ? atoi(val) : 1;
    if(cmdline_get("nosmp", val, sizeof(val)))
        max = 1;
    char crash[16];
    if(cmdline_get("crashtest", crash, sizeof(crash)) &&
       (!strcmp(crash, "tsc") || !strcmp(crash, "tscfail")))
        tsc_sync_simulate(-(int64_t) (tsc_hz() ? tsc_hz() : NSEC_PER_SEC), !strcmp(crash, "tsc"));
    if(!apic_enabled() || cpu_count() < 2 || max < 2)
        return;
    if(!smp_page_ok()) {
        printk(KERN_WARNING "SMP: page 0x%x is not free RAM, the other CPUs stay off\n", AP_TRAMPOLINE);
        return;
    }

    int count = cpu_count() - 1;
    struct ap_start *records = kmalloc((size_t) count * sizeof(*records));
    if(!records) {
        printk(KERN_WARNING "SMP: no memory for AP startup records\n");
        return;
    }
    for(int i = 0; i < count; i++) {
        cpu_t *c = get_cpu(i + 1);
        records[i] = (struct ap_start){ .apic_id = c->apic_id, .cpu = c };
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
    boot->cpus = records;
    boot->count = count;
    boot->x2apic = apic_is_x2apic();

    int accepted = 1;
    uint64_t t0 = clock_ns();
    tsc_sync_prepare();
    for(int i = 0; i < count && accepted < max; ) {
        cpu_t *batch[AP_BATCH];
        int n = 0;
        while(i < count && n < AP_BATCH && accepted + n < max) {
            struct ap_start *record = &records[i++];
            if(prepare_ap(record))
                batch[n++] = record->cpu;
        }
        if(n == 0)
            continue;
        launch_batch(batch, n);
        uint64_t deadline = clock_ns() + NSEC_PER_SEC;
        for(int j = 0; j < n; j++)
            accepted += sync_ap(batch[j], deadline);
    }
    __atomic_store_n(&release_aps, 1, __ATOMIC_RELEASE);
    for(int i = 1; i < cpu_count(); i++) {
        cpu_t *c = get_cpu(i);
        if(__atomic_load_n(&c->ap_stage, __ATOMIC_ACQUIRE) == AP_ACCEPTED)
            lapic_send_ipi(c->apic_id, IRQ_IPI_RESCHED);
    }
    uint64_t deadline = clock_ns() + NSEC_PER_SEC;
    int started = 1;
    for(int i = 1; i < cpu_count(); i++) {
        cpu_t *c = get_cpu(i);
        int stage;
        while((stage = __atomic_load_n(&c->ap_stage, __ATOMIC_ACQUIRE)) == AP_ACCEPTED &&
              clock_ns() < deadline)
            cpu_relax();
        if(stage == AP_ACCEPTED) {
            if(__atomic_compare_exchange_n(&c->ap_stage, &stage, AP_FAILED, 0,
                                           __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                printk(KERN_WARNING "SMP: CPU %d started but did not get online\n", c->id);
                continue;
            }
        }
        if(stage == AP_READY) {
            cpu_mark_online(c);
            started++;
        }
    }
    int cores = build_smt_groups();
    printk("SMP: %d of %d CPUs running (%d core%s%s), started in %lu ms, TSC %s\n", started, cpu_count(), cores,
           cores == 1 ? "" : "s", started > cores ? ", hyper-threading" : "",
           (unsigned long) ((clock_ns() - t0) / NSEC_PER_MSEC), tsc_synchronized() ? "in step" : "NOT in step");
}
