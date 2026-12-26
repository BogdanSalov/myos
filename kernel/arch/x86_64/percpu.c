/*
 * Per-CPU data, preemption, TLB shootdown (kernel/include/arch/x86_64/percpu.h)
 */

#include <arch/x86_64/percpu.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/clock.h>
#include <drivers/acpi.h>
#include <proc/spinlock.h>
#include <proc/atomic.h>
#include <boot_info.h>
#include <mm/mm.h>
#include <mm/kheap.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <kmsg.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/gdt.h>
#include <proc/mutex.h>
#include <panic.h>

#define MSR_GS_BASE         0xC0000101
#define MSR_KERNEL_GS_BASE  0xC0000102

static cpu_t boot_cpu;
static cpu_t *boot_cpu_table[] = { &boot_cpu };
static cpu_t **cpus = boot_cpu_table;
static int ncpus = 1;
static int online_cpus = 1;
static int page_ok = 0;

static void wrmsr(uint32_t msr, uint64_t v) {
    asm volatile("wrmsr" : : "c" (msr), "a" ((uint32_t) v), "d" ((uint32_t) (v >> 32)));
}

void percpu_set_gs(cpu_t *c) {
    wrmsr(MSR_GS_BASE, (uint64_t) c);
    wrmsr(MSR_KERNEL_GS_BASE, 0);       // the programs start with GS base 0
}

void percpu_early_init() {
    cpu_t *c = &boot_cpu;
    c->self = c;
    c->id = 0;
    c->online = 1;
    c->sched_ready = 1;
    percpu_set_gs(c);
}

cpu_t *get_cpu(int i) {
    return (i >= 0 && i < ncpus) ? cpus[i] : NULL;
}

cpu_t *cpu_by_apic(uint32_t apic) {
    int count = __atomic_load_n(&ncpus, __ATOMIC_ACQUIRE);
    for(int i = 0; i < count; i++)
        if(cpus[i]->apic_id == apic)
            return cpus[i];
    return NULL;
}

cpu_t *this_cpu_safe() {
    if(!apic_enabled() || ncpus == 1)
        return &boot_cpu;
    cpu_t *c = cpu_by_apic(lapic_id());
    return c ? c : &boot_cpu;
}

int cpu_count() {
    return ncpus;
}

int cpu_online_count() {
    return __atomic_load_n(&online_cpus, __ATOMIC_ACQUIRE);
}

void cpu_mark_online(cpu_t *cpu) {
    __atomic_store_n(&cpu->online, 1, __ATOMIC_RELEASE);
    __atomic_add_fetch(&online_cpus, 1, __ATOMIC_RELEASE);
}

/**
 * The CPUs listed by ACPI: the boot one is 0, the others are known but offline
 * until they are started. Checks the page for their start code too
 */
void smp_detect_cpus() {
    acpi_info_t *a = acpi_get_info();
    boot_cpu.apic_id = apic_id();
    int capacity = a->ncpus >= CPU_SETSIZE ? CPU_SETSIZE : a->ncpus + 1;
    if(capacity > 1) {
        cpu_t **table = kmalloc((size_t) capacity * sizeof(*table));
        if(table) {
            int count = 1;
            table[0] = &boot_cpu;
            for(int i = 0; i < a->ncpus && count < capacity; i++) {
                uint32_t id = a->cpu_apic_id[i];
                if(id == boot_cpu.apic_id || (!apic_is_x2apic() && id >= 255))
                    continue;
                cpu_t *c = kmalloc(sizeof(*c));
                if(!c) {
                    printk(KERN_WARNING "SMP: no memory for CPU %u\n", id);
                    break;
                }
                memset(c, 0, sizeof(*c));
                c->self = c;
                c->id = count;
                c->apic_id = id;
                table[count++] = c;
            }
            cpus = table;
            __atomic_store_n(&ncpus, count, __ATOMIC_RELEASE);
        } else {
            printk(KERN_WARNING "SMP: no memory for CPU table\n");
        }
    }
    if(a->ncpus > CPU_SETSIZE)
        printk(KERN_WARNING "SMP: at most %d CPUs fit the affinity ABI\n", CPU_SETSIZE);
    // The start code of the other CPUs runs in real mode at AP_TRAMPOLINE: usable
    // RAM below 1MB, inside the kernel area (never given away by the memory manager)
    boot_info_t *bi = get_boot_info();
    int ok = 0;
    for(uint32_t i = 0; i < bi->mmap_count; i++) {
        boot_mmap_entry_t *e = &bi->mmap[i];
        uint64_t base = ((uint64_t) e->addr_high << 32) | e->addr_low;
        uint64_t len = ((uint64_t) e->len_high << 32) | e->len_low;
        if(e->type == 1 && base <= AP_TRAMPOLINE && base + len >= AP_TRAMPOLINE + 4096)
            ok = 1;
    }
    page_ok = ok;
    printk("SMP: %d CPU%s detected, boot APIC ID %u; start page 0x%x %s\n",
           ncpus, ncpus == 1 ? "" : "s", boot_cpu.apic_id, AP_TRAMPOLINE, ok ? "free" : "NOT usable");
}

int smp_page_ok() {
    return page_ok;
}

// One instruction each (incl/decl %gs:...): no move to another CPU in between
void preempt_disable() {
    this_cpu_add(preempt_count, 1);
    barrier();
}

void preempt_enable() {
    barrier();
    this_cpu_add(preempt_count, -1);
}

int preemptible() {
    return sched_on && this_cpu_read(preempt_count) == 0;
}

/*
 * this_cpu() while the thread may move to another CPU (kernel/include/arch/x86_64/percpu.h):
 * reported once for each place (the first 32), with the call chain
 */
#define UNSAFE_SEEN 32
static uint64_t unsafe_seen[UNSAFE_SEEN];
static int unsafe_reports;

void percpu_unsafe_use() {
    uint64_t where = (uint64_t) __builtin_return_address(0);
    uint64_t f = irq_save();
    for(int i = 0; i < UNSAFE_SEEN && unsafe_seen[i]; i++)
        if(unsafe_seen[i] == where) {
            irq_restore(f);
            return;
        }
    unsafe_reports++;
    for(int i = 0; i < UNSAFE_SEEN; i++)
        if(unsafe_seen[i] == 0) {
            unsafe_seen[i] = where;
            break;
        }
    uint64_t off = 0;
    const char *fn = ksym_lookup(where, &off);
    printk(KERN_ERR "BUG: this_cpu() with interrupts and preemption on in %s+0x%lx "
           "(the thread may move to another CPU: use this_cpu_read or preempt_disable)\n",
           fn ? fn : "?", (unsigned long) off);
    uint64_t rbp;
    asm volatile("mov %%rbp, %0" : "=r" (rbp));
    backtrace(where, ((uint64_t *) rbp)[0]);     // from the caller's frame
    irq_restore(f);
}

/* ------------------------------------------------------------------------- */
/* Inter-processor work                                                      */
/* ------------------------------------------------------------------------- */

static spinlock_t tlb_lock = SPINLOCK_INIT("tlb shootdown");

/**
 * A flush asked by another CPU, if any (the IPI handler, and every spin loop
 * that waits with the interrupts off: two CPUs that wait for each other this
 * way would otherwise never answer)
 */
void tlb_poll() {
    if(!this_cpu_read(tlb_pending))
        return;
    uint64_t addr = this_cpu_read(tlb_addr);
    if(addr & TLB_ALL_USER) {
        // Many user pages: reloading CR3 drops every entry that isn't global
        uint64_t cr3;
        asm volatile("mov %%cr3, %0; mov %0, %%cr3" : "=r" (cr3) : : "memory");
    } else {
        unsigned pages = this_cpu_read(tlb_pages);
        for(unsigned i = 0; i < pages; i++)
            flush_tlb(addr + (uint64_t)i * PAGE_SIZE);
    }
    this_cpu_add(ipis, 1);
    smp_mb();
    this_cpu_write(tlb_pending, 0);
}

static void tlb_ipi(struct regs *r) {
    (void) r;
    tlb_poll();
}

static int tlb_ipi_installed = 0;

// No answer for this long: the CPU is stuck. Like a spinlock (spinlock.c): a
// virtual CPU may get no time from a busy host for more than a second
#define TLB_ACK_SECONDS 5

/*
 * Asks the other CPUs to flush addr (TLB_ALL_USER: their whole user TLB) and
 * waits until they did. pdir NULL: every CPU (the kernel half is in every
 * address space), else only the CPUs whose CR3 is pdir (the threads of a
 * process). A CPU that loads pdir later reloads CR3, which flushes it anyway
 */
static void tlb_shootdown(uint64_t addr, void *pdir, unsigned pages) {
    uint64_t f;
    while(!spin_trylock_irqsave(&tlb_lock, &f)) {
        uint64_t g = irq_save();
        tlb_poll();
        irq_restore(g);
        cpu_relax();
    }
    if(!tlb_ipi_installed) {
        install_ir(IRQ_IPI_TLB, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &tlb_ipi);
        tlb_ipi_installed = 1;
    }
    cpu_t *me = this_cpu();
    cpu_set_t targets = {0};
    for(int i = 0; i < ncpus; i++) {
        cpu_t *c = cpus[i];
        if(c == me || !c->online || (pdir && c->pdir != pdir))
            continue;
        CPU_SET(i, &targets);
        c->tlb_addr = addr;
        c->tlb_pages = pages;
        smp_mb();
        c->tlb_pending = 1;
        lapic_send_ipi(c->apic_id, IRQ_IPI_TLB);
    }
    /* Waiting can run with interrupts off even in PIT mode. A local TSC
     * timeout works without timer interrupts or cross-CPU TSC agreement. */
    uint64_t start = rdtsc(), cycles = tsc_hz();
    if(!cycles)
        cycles = 4000000000ULL;
    cycles *= TLB_ACK_SECONDS;
    for(int word = 0; word < (ncpus + 63) / 64; word++) {
        unsigned long bits = targets.bits[word];
        while(bits) {
            int i = word * 64 + __builtin_ctzl(bits);
            bits &= bits - 1;
            while(cpus[i]->tlb_pending) {
                if(rdtsc() - start >= cycles)
                    panic("CPU %d did not acknowledge TLB invalidation", i);
                cpu_relax();
            }
        }
    }
    spin_unlock_irqrestore(&tlb_lock, f);
}

void tlb_flush_kernel(uint64_t addr) {
    asm volatile("invlpg (%0)" : : "r" (addr) : "memory");
    if(cpu_online_count() < 2)
        return;
    tlb_shootdown(addr, NULL, 1);
}

// More pages than this: reloading CR3 is cheaper than one invlpg each
#define TLB_FLUSH_PAGES 16

/**
 * User pages [start, end) of the address space pdir changed (unmapped, made
 * read only, another frame) or page tables of the range were taken out: every
 * CPU that runs pdir flushes them, this one too. The caller must not count on
 * an invlpg of its own: it may have moved here from another CPU since, and a
 * switch between threads of one process keeps CR3 and the old entries.
 * Called after the page table change and before the old frames are freed
 */
void tlb_flush_user(void *pdir, uint64_t start, uint64_t end) {
    if(end <= start)
        return;
    // The page table change must be visible before we look at the CR3s
    smp_mb();
    uint64_t f = irq_save();
    start &= ~(uint64_t) (PAGE_SIZE - 1);
    uint64_t pages = (end - start + PAGE_SIZE - 1) / PAGE_SIZE;
    if(this_cpu_read(pdir) == pdir) {
        if(pages <= TLB_FLUSH_PAGES) {
            for(uint64_t i = 0; i < pages; i++)
                flush_tlb(start + i * PAGE_SIZE);
        } else {
            load_pdbr(get_pdbr());
        }
    }
    cpu_t *me = this_cpu();
    int others = 0;
    for(int i = 0; i < ncpus && !others; i++)
        others = cpus[i] != me && cpus[i]->online && cpus[i]->pdir == pdir;
    if(!others) {
        irq_restore(f);
        return;
    }
    // One IPI per CPU. Keep unrelated translations for short ranges.
    if(pages <= TLB_FLUSH_PAGES) {
        tlb_shootdown(start, pdir, pages);
    } else {
        tlb_shootdown(TLB_ALL_USER, pdir, 0);
    }
    irq_restore(f);
}

void sched_kick(int cpu) {
    cpu_t *c = get_cpu(cpu);
    if(c == NULL || c == this_cpu() || !c->online)
        return;
    lapic_send_ipi(c->apic_id, IRQ_IPI_RESCHED);
}

void smp_stop_others() {
    if(cpu_online_count() > 1)
        lapic_send_nmi_others();
}
