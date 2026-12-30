/*
 * kmain: the start of the kernel, step by step, after the entry code (boot/init.asm)
 */

#include <arch/x86_64/apic.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/cpu.h>
#include <arch/x86_64/fpu.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/msr.h>
#include <arch/x86_64/percpu.h>
#include <arch/x86_64/syscall.h>
#include <arch/x86_64/timer.h>
#include <arch/x86_64/tss.h>
#include <boot_info.h>
#include <drivers/acpi.h>
#include <drivers/ahci.h>
#include <drivers/amd_gpu.h>
#include <drivers/block.h>
#include <drivers/i8042.h>
#include <drivers/intel_hda.h>
#include <drivers/iommu.h>
#include <drivers/net/mt7921e.h>
#include <drivers/nvme.h>
#include <drivers/pci.h>
#include <drivers/random.h>
#include <drivers/serial.h>
#include <drivers/usb.h>
#include <drivers/video.h>
#include <fs/vfs.h>
#include <kmsg.h>
#include <mm/kstack.h>
#include <mm/memory.h>
#include <net/net.h>
#include <proc/sched.h>
#include <proc/subject.h>
#include <shared/string.h>

// Decoded boot information (in the kernel bss, safe from the heap)
static boot_info_t boot_info;

boot_info_t *get_boot_info() {
    return &boot_info;
}

/*
 * Boot steps (kernel command line "bootdebug" or "bootdebug=<ms>"): every step of
 * kmain is printed before it runs and the kernel waits a moment (default 1.5 s), so
 * when a real PC resets or hangs during the boot the last line on the screen tells
 * which step it was. "bootdebug" also shows all the kernel messages (loglevel=7)
 */
static uint32_t boot_delay_ms;

// TSC ticks per ms before the clock is calibrated: CPUID 0x16 (base MHz) when the
// CPU has it, else 3 GHz (a real CPU this fast or slower: the wait is that long or longer)
static uint64_t early_tsc_per_ms() {
    uint32_t a, b, c, d;
    asm volatile("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (0), "c" (0));
    if(a >= 0x16) {
        asm volatile("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (0x16), "c" (0));
        if((a & 0xFFFF) >= 500)
            return (uint64_t) (a & 0xFFFF) * 1000;
    }
    return 3000000;
}

static void early_delay_ms(uint32_t ms) {
    uint64_t lo, hi;
    asm volatile("rdtsc" : "=a" (lo), "=d" (hi));
    uint64_t start = (hi << 32) | lo, ticks = early_tsc_per_ms() * ms;
    do {
        asm volatile("pause");
        asm volatile("rdtsc" : "=a" (lo), "=d" (hi));
    } while(((hi << 32) | lo) - start < ticks);
}

static void boot_step(const char *name) {
    if(!boot_delay_ms)
        return;
    printk(KERN_EMERG "boot: %s\n", name);
    early_delay_ms(boot_delay_ms);
}

static void boot_debug_init() {
    char v[12];
    if(!cmdline_get("bootdebug", v, sizeof(v)))
        return;
    boot_delay_ms = v[0] ? (uint32_t) atoi(v) : 1500;
    if(boot_delay_ms == 0)
        boot_delay_ms = 1;
    console_loglevel = 7;
}

// What the loader handed over (debug level: "bootdebug" or "debug" shows it)
static void boot_info_print() {
    boot_info_t *b = &boot_info;
    uint32_t r[12];
    for(uint32_t i = 0; i < 3; i++)
        asm volatile("cpuid" : "=a" (r[i * 4]), "=b" (r[i * 4 + 1]), "=c" (r[i * 4 + 2]), "=d" (r[i * 4 + 3])
                     : "a" (0x80000002 + i), "c" (0));
    char cpu[49];
    memcpy(cpu, r, 48);
    cpu[48] = 0;
    uint64_t apic = msr_read(MSR_APIC_BASE);
    printk(KERN_DEBUG "CPU: %s, APIC base 0x%lx (%s)\n", cpu, apic & ~0xFFFUL,
           (apic & (1 << 10)) ? "x2APIC on" : (apic & (1 << 11)) ? "xAPIC" : "off");
    printk(KERN_DEBUG "Memory: %u ranges%s, %lu MB\n", b->ram_count,
           b->ram_count == BOOT_RAM_MAX ? " (list cut)" : "", b->ram_kb >> 10);
    if(b->has_framebuffer)
        printk(KERN_DEBUG "Framebuffer: 0x%lx %ux%u, pitch %u\n", b->fb_addr, b->fb_width,
               b->fb_height, b->fb_pitch);
    else
        printk(KERN_DEBUG "Framebuffer: none\n");
    printk(KERN_DEBUG "ACPI RSDP: %s\n", b->has_rsdp ? "yes" : "none");
}

// ok: the entry code could decode what the loader handed over
int kmain(int ok) {
    // This CPU's data (GS base): spinlocks and the scheduler use it
    percpu_early_init();
    // Exceptions from now on are a panic on the screen, not a triple fault (an
    // instant reset of the PC: the firmware's IDT is still loaded until here)
    idt_init(GDT_KERNEL_CODE);

    serial_init();
    kmsg_init();
    if(!ok) {
        printk(KERN_EMERG "MyOS: invalid or unsupported UBS handoff\n");
        while(1)
            halt();
    }
    // The console on the firmware's framebuffer from the start (boot page tables)
    earlycon_early(&boot_info);
    boot_debug_init();
    printk(KERN_NOTICE "MyOS x86_64%s%s\n", boot_info.cmdline[0] ? ", command line: " : "", boot_info.cmdline);
    if(boot_delay_ms)
        printk(KERN_EMERG "MyOS: boot steps shown (bootdebug), %u ms each\n", boot_delay_ms);
    
    // crashtest=early: a kernel page fault right here (checks that an early crash
    // is a panic on the screen, not a reset)
    char crash[16];
    if(cmdline_get("crashtest", crash, sizeof(crash)) && strcmp(crash, "early") == 0)
        *(volatile uint64_t *) 0x00007E0000000000ULL = 1;
    
    boot_info_print();
    if(boot_info.has_memory_inventory)
        printk(KERN_INFO "UBS: %u observed physical memory fragments\n",boot_info.memory_count);
    else
        printk(KERN_DEBUG "UBS: legacy handoff without memory inventory\n");
    
    boot_step("pmm_init (physical memory)");
    pmm_init(boot_info.ram, boot_info.ram_count);
    boot_step("vmm_init (paging)");
    vmm_init();
    boot_step("kheap_init");
    kheap_init();
    boot_step("kstack_init");
    kstack_init();
    boot_step("video_init (framebuffer)");
    video_init(&boot_info);

    boot_step("fpu_init, gdt_init");
    fpu_init();
    gdt_init();
    // Firmware tables, then the PCI buses (PCI Express needs the ACPI MCFG table)
    boot_step("acpi_init");
    acpi_init();
    boot_step("apic_init");
    apic_init();
    enable_int();
    // Clock source (TSC, HPET...) and the event timer (local APIC timer)
    boot_step("clock_init (TSC, HPET, PM timer)");
    clock_init();
    boot_step("timer_init (local APIC timer)");
    timer_init();
    // Entropy pool and CRNG (needs the TSC and HPET; before anything draws keys)
    boot_step("random_init (entropy, CRNG)");
    random_init();
    boot_step("pci_init");
    pci_init();
    boot_step("iommu_init");
    iommu_init();
    boot_step("amd_gpu_init");
    amd_gpu_init();
    boot_step("intel_hda_init");
    intel_hda_init();
    boot_step("i8042_init (PS/2 keyboard and mouse)");
    i8042_init();

    boot_step("syscall_init");
    syscall_init();
    boot_step("install_tss");
    install_tss();
    // The other CPUs (they wait outside the scheduler for now)
    boot_step("smp_boot (other CPUs)");
    smp_boot();

    boot_step("vfs_init");
    vfs_init();
    boot_step("block_init");
    block_init();
    boot_step("ahci_init (SATA)");
    ahci_init();
    boot_step("nvme_init");
    nvme_init();
    boot_step("usb_init (xHCI, USB drives)");
    usb_init();
    // Network cards and the addresses from the command line
    boot_step("net_init");
    net_init();
    boot_step("vfs_mount_boot (root filesystem)");
    vfs_mount_boot();
    boot_step("mt7921e_firmware_init");
    mt7921e_firmware_init();
    boot_step("amd_gpu_firmware_init");
    amd_gpu_firmware_init();

    subject_init();
    boot_step("sched_init (init process)");
    sched_init();       // doesn't return
    return 0;
}
