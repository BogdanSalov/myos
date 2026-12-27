#ifndef PERCPU_H
#define PERCPU_H

#include <types.h>
#include <proc/spinlock.h>

/*
 * Data of each CPU (kernel/arch/x86_64/percpu.c). The kernel reaches the cpu_t of the CPU it
 * runs on through the GS base register: this_cpu() reads %gs:0. Entering the
 * kernel from a program swaps GS (swapgs in kernel/arch/x86_64/isr.asm), so a program can't
 * change it. The NMI and double fault handlers use this_cpu_safe() (local
 * APIC id): they may arrive between the entry and the swapgs.
 */
#include <arch/x86_64/tss.h>
#include <proc/latency.h>
#include <shared/sched.h>

struct thread;

typedef struct cpu {
    struct cpu *self;           // %gs:0
    // The syscall instruction (kernel/arch/x86_64/isr.asm syscall_entry) arrives on the user stack:
    // fixed offsets, read with swapgs done and no register free
    uint64_t syscall_rsp;       // %gs:8  kernel stack of the running thread (= TSS rsp0)
    uint64_t user_rsp;          // %gs:16 the program's rsp while the frame is built
    int id;                     // 0: the boot CPU
    uint32_t apic_id;
    volatile int online;
    int preempt_count;          // > 0: the scheduler doesn't switch on this CPU
    int locks_held;             // spinlocks held
    // Scheduler
    struct thread *current;     // the thread that runs
    struct thread *idle;        // its idle thread
    struct thread *prev;        // switched away: not running once its stack is left
    struct thread *woken;       // woke up: runs at the next scheduling
    uint64_t sched_now, slice_start;
    // Timer
    uint64_t timer_irqs;
    uint64_t irqs;              // all the interrupts (the watchdog looks at them)
    uint64_t ipis;
    uint64_t next_event;        // when the timer fires (ns, 0: not set)
    uint64_t idle_ns;           // time in the idle process
    uint64_t user_ns, sys_ns;   // in programs, in the kernel
    uint64_t last_account;      // ns of the last CPU time accounting
    uint64_t wd_last_irqs;
    int wd_stuck;
    // Descriptor tables
    uint64_t gdt[7];
    tss_t tss;
    void *ist_stacks[2];
    void *df_stack;             // stack of the double fault handler (IST1)
    // TLB shootdown: an address to flush, set by another CPU
    volatile uint64_t tlb_addr;
    volatile int tlb_pending;
    volatile unsigned tlb_pages;
    // SMP (kernel/arch/x86_64/smp.c). sched_ready: this CPU runs the scheduler once sched_on is set.
    // The boot CPU always; a started AP only when sched.c gives it an idle thread
    // (until then it waits in hlt and only takes interrupts: timer, IPIs)
    int sched_ready;
    void *ap_stack;             // kernel stack an AP started on (its idle loop)
    volatile int kick_pending;  // told to look for work (sched_kick), not scheduled since
    int push_prev;              // prev was sent away to a free core (hyper-threading)
    void *pdir;                 // page directory loaded in CR3 (kernel/mm/vmm.c)
    uintptr_t uaccess_fixup;    // recovery RIP while copy_{to,from}_user touches user memory
    uintptr_t uaccess_start;    // first instruction eligible for user-copy fault recovery
    uintptr_t uaccess_end;      // exclusive end of the copy instruction range
    // Topology (CPUID 0x1F / 0xB / 4 / 0x8000001E, filled by each CPU for itself)
    uint32_t x2apic_id;
    uint32_t package_id;        // physical package (socket)
    uint32_t core_id;           // core in the package
    uint32_t smt_id;            // hardware thread in the core (0: the first)
    int smt_threads;            // started CPUs in the same core (2: hyper-threading)
    struct cpu *smt_next;       // the next logical CPU of this core (a circular list)
    // TSC compared with the boot CPU's when the AP started (kernel/arch/x86_64/clock.c)
    int ap_stage;               // BSP/AP startup handshake
    int tsc_req, tsc_ack, tsc_done;
    uint64_t tsc_sample;        // BSP sample published with tsc_ack
    int tsc_sync;               // TSC_SYNC_*
    int64_t tsc_adjusted;       // cycles added to this CPU's TSC (IA32_TSC_ADJUST)
    int64_t tsc_skew;           // offset to CPU 0 left after that (cycles, +- tsc_rtt / 2)
    uint64_t tsc_rtt;           // best round trip of the measurement (cycles)
    // Run queue (kernel/proc/sched.c). rq_lock guards the queue, the timed list, current,
    // woken and the run queue fields of the threads whose cpu is this one
    spinlock_t rq_lock;
    struct thread *rq_first;    // ready threads, in the order they run (thread.run_next)
    struct thread *rq_last;
    volatile int rq_len;
    struct thread *tm_first;    // sleeping with a timeout, the soonest first (thread.tm_next)
    struct thread *limbo;       // to move to a CPU it may run on (after the lock, sched.c)
    volatile int need_resched;  // switch at the next chance (sched_setaffinity)
    volatile uint64_t alarm_next;   // first alarm of the processes whose alarm_cpu is this one
    uint64_t last_balance;      // ns of the last periodic balancing
    uint64_t nr_switches;       // statistics (MX_INFO_CPUS)
    uint64_t nr_pulled;         // threads this CPU took from another queue
    uint64_t nr_pushed;         // threads sent to another CPU (hyper-threading, affinity)
    uint64_t nr_wakeups;
    // Interrupts handled per vector (kernel/arch/x86_64/timer.c, /proc/interrupts)
    uint64_t vec_irqs[256];
    // Written by this CPU with the interrupts off (kernel/proc/latency.c)
    latency_t wakeups, interrupts;
    // Interrupt timings on their way to the entropy pool (kernel/drivers/random/random.c)
    uint64_t rnd_fast[4];
    uint32_t rnd_count;
    uint64_t rnd_last;
} cpu_t;

#define TSC_SYNC_NONE       0   // not measured (the boot CPU, or no other CPU)
#define TSC_SYNC_OK         1   // in step with CPU 0
#define TSC_SYNC_ADJUSTED   2   // was off, moved with IA32_TSC_ADJUST
#define TSC_SYNC_FAILED     3   // off and can't be moved: the clock doesn't use the TSC

/*
 * Fields of this CPU's cpu_t read or changed with ONE instruction through %gs:
 * safe at any time, also with preemption on (an instruction is not interrupted
 * half way, so a move to another CPU can't come between finding the cpu_t and
 * using it). For int, pointer and 64 bit fields.
 *
 *     thread_t *t = this_cpu_read(current);
 *     this_cpu_add(preempt_count, 1);
 */
#define PERCPU_OFF(field)   __builtin_offsetof(cpu_t, field)

// Used by kernel/arch/x86_64/isr.asm (CPU_SYSCALL_RSP, CPU_USER_RSP)
_Static_assert(PERCPU_OFF(syscall_rsp) == 8, "kernel/arch/x86_64/isr.asm reads %gs:8");
_Static_assert(PERCPU_OFF(user_rsp) == 16, "kernel/arch/x86_64/isr.asm uses %gs:16");

#define this_cpu_read(field) ({ \
        __typeof__(((cpu_t *) 0)->field) __v; \
        asm volatile("mov %%gs:%c1, %0" : "=r" (__v) : "i" (PERCPU_OFF(field)) : "memory"); \
        __v; })

#define this_cpu_write(field, val) do { \
        __typeof__(((cpu_t *) 0)->field) __v = (val); \
        asm volatile("mov %0, %%gs:%c1" : : "r" (__v), "i" (PERCPU_OFF(field)) : "memory"); \
    } while(0)

#define this_cpu_add(field, val) do { \
        __typeof__(((cpu_t *) 0)->field) __v = (val); \
        asm volatile("add %0, %%gs:%c1" : : "r" (__v), "i" (PERCPU_OFF(field)) : "memory", "cc"); \
    } while(0)

extern volatile uint32_t sched_on;
void percpu_unsafe_use();

/*
 * The whole cpu_t of this CPU. The pointer stays right only while the thread
 * can't move to another CPU: interrupts off, preemption off (preempt_disable,
 * spin_lock) or before the scheduler starts. Otherwise use this_cpu_read & co.
 * Used anyway (interrupts on, preemption on), it reports the caller once
 * (percpu_unsafe_use: "BUG: this_cpu()" + call chain); make test fails on it
 */
static inline __attribute__((always_inline)) cpu_t *this_cpu_raw() {
    cpu_t *c;
    asm volatile("mov %%gs:0, %0" : "=r" (c));
    return c;
}

static inline __attribute__((always_inline)) cpu_t *this_cpu() {
    uint64_t rflags;
    asm volatile("pushfq; pop %0" : "=r" (rflags));
    if((rflags & 0x200) && sched_on && this_cpu_read(preempt_count) == 0)
        percpu_unsafe_use();
    return this_cpu_raw();
}

void percpu_early_init();       // the boot CPU: GS base (first thing in kmain)
void percpu_set_gs(cpu_t *c);   // GS base of this CPU (after loading the segments)
cpu_t *this_cpu_safe();
cpu_t *get_cpu(int i);
cpu_t *cpu_by_apic(uint32_t apic_id);
int cpu_count();                // known CPUs (online or not)
int cpu_online_count();
void cpu_mark_online(cpu_t *cpu);
void smp_detect_cpus();         // the CPUs of the ACPI MADT (offline until started)
int smp_page_ok();              // AP_TRAMPOLINE is usable RAM
// Starts the other CPUs (kernel/arch/x86_64/smp.c): after timer_init and install_tss, before sched_init
void smp_boot();
void cpu_topology_detect(cpu_t *c);     // on the CPU c itself
int cpu_smt_siblings(cpu_t *a, cpu_t *b);   // two threads of one core

void preempt_disable();
void preempt_enable();
int preemptible();              // the scheduler may switch now

// TLB of the kernel half: flushed on every CPU (IPI to the others). A CPU that
// waits with the interrupts off (spinlocks) answers through tlb_poll
void tlb_flush_kernel(uint64_t addr);
// User pages [start, end) of address space pdir: flushed on every CPU that has it
// in CR3 (threads of one process), this one too; many pages: the whole user TLB
void tlb_flush_user(void *pdir, uint64_t start, uint64_t end);
#define TLB_ALL_USER    1       // tlb_addr: reload CR3 instead of one invlpg
void tlb_poll();
// The scheduler wants CPU c to look at its processes (IPI if it is another one)
void sched_kick(int cpu);
// Panic: the other CPUs stop (NMI)
void smp_stop_others();

// Low memory page for the code that starts the other CPUs (real mode, below 1MB)
#define AP_TRAMPOLINE   0x8000

#endif
