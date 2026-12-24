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

#include <fs/fat.h>
#include <arch/x86_64/hal.h>
#include <drivers/keyboard.h>
#include <mm/kstack.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/percpu.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/timer.h>
#include <mm/memory.h>
#include <boot_info.h>
#include <fs/vfs.h>
#include <drivers/block.h>
#include <drivers/acpi.h>
#include <drivers/pci.h>
#include <drivers/intel_hda.h>
#include <drivers/ahci.h>
#include <drivers/nvme.h>
#include <drivers/usb.h>
#include <drivers/net/mt7921e.h>
#include <fs/procfs.h>
#include <fs/devfs.h>
#include <fs/tmpfs.h>
#include <drivers/mouse.h>
#include <drivers/video.h>
#include <proc/sched.h>
#include <drivers/serial.h>
#include <net/net.h>
#include <fs/initrd.h>
#include <arch/x86_64/idt.h>
#include <shared/string.h>
#include <drivers/random.h>
#include <proc/subject.h>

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
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a" (lo), "=d" (hi) : "c" (0x1B));
    printk(KERN_DEBUG "CPU: %s, APIC base 0x%x%08x (%s)\n", cpu, hi, lo & ~0xFFFU,
           (lo & (1 << 10)) ? "x2APIC on" : (lo & (1 << 11)) ? "xAPIC" : "off");

    uint64_t below = 0, above = 0;
    for(uint32_t i = 0; i < b->mmap_count; i++) {
        boot_mmap_entry_t *e = &b->mmap[i];
        uint64_t addr = ((uint64_t) e->addr_high << 32) | e->addr_low;
        uint64_t len = ((uint64_t) e->len_high << 32) | e->len_low;
        if(e->type != 1)
            continue;
        if(addr < 0x100000000ULL) {
            uint64_t l = (addr + len > 0x100000000ULL) ? 0x100000000ULL - addr : len;
            below += l;
            above += len - l;
        } else {
            above += len;
        }
    }
    printk(KERN_DEBUG "Memory: %u map entries%s, usable %lu MB below 4GB, %lu MB above\n",
           b->mmap_count, b->mmap_count == BOOT_MMAP_MAX ? " (map cut)" : "", below >> 20, above >> 20);
    if(b->has_framebuffer)
        printk(KERN_DEBUG "Framebuffer: 0x%lx %ux%u %u bpp, pitch %u, type %u\n", b->fb_addr,
               b->fb_width, b->fb_height, b->fb_bpp, b->fb_pitch, b->fb_type);
    else
        printk(KERN_DEBUG "Framebuffer: none\n");
    printk(KERN_DEBUG "ACPI RSDP from UBS: %s; module: 0x%lx-0x%lx (%u)\n",
           b->rsdp_len ? (b->rsdp_len > 20 ? "2.0+" : "1.0") : "none", b->mod_start, b->mod_end, b->mod_count);
}

int kmain(int ok) {
    
    // This CPU's data (GS base): spinlocks and the scheduler use it
    percpu_early_init();
    
    
    // Exceptions from now on are a panic on the screen, not a triple fault (an
    // instant reset of the PC: the firmware's IDT is still loaded until here)
    idt_init(0x8);
    
    serial_init();
    kmsg_init();
    if(!ok) {
        printk(KERN_EMERG "MyOS: invalid or unsupported UBS handoff\n");
        while(1)
            halt();
    }
    video_init(25, 80);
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
    
    boot_step("pmm_init (physical memory)");
    pmm_init(boot_info.mem_upper + boot_info.mem_lower, (void *) boot_info.mmap,
             boot_info.mmap_count * sizeof(boot_mmap_entry_t));
    boot_step("vmm_init (paging)");
    vmm_init();
    // The optional boot archive out of the kernel heap's way
    boot_step("initrd_early (program archive)");
    initrd_early();
    boot_step("kheap_init");
    kheap_init();
    boot_step("kstack_init");
    kstack_init();
    
    boot_step("vbe_init (framebuffer)");
    vbe_init(&boot_info);
    
    boot_step("hal_init (GDT, IDT, PIC, PIT)");
    hal_init();

    // Firmware tables, then the PCI buses (PCI Express needs the ACPI MCFG table)
    boot_step("acpi_init");
    acpi_init();
    // The APICs instead of the 8259s (if the MADT describes them)
    boot_step("apic_init");
    disable_int();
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
    boot_step("intel_hda_init");
    intel_hda_init();
    
    boot_step("keyboard_init (PS/2)");
    keyboard_init();
    boot_step("mouse_init (PS/2)");
    mouse_init();
    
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
    boot_step("floppy_init");
    floppy_init();
    boot_step("ata_init (IDE)");
    ata_init();
    boot_step("ahci_init (SATA)");
    ahci_init();
    boot_step("nvme_init");
    nvme_init();
    boot_step("usb_init (xHCI, USB drives)");
    usb_init();
    // Network card (e1000) and the addresses from the command line
    boot_step("net_init");
    net_init();
    boot_step("vfs_mount_boot (root filesystem)");
    vfs_mount_boot();
    boot_step("mt7921e_firmware_init");
    mt7921e_firmware_init();
    
    subject_init();
    boot_step("sched_init (init process)");
    sched_init();
    
    while(1)
        halt();
    
    return 0;
}

