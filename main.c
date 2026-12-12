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
#include <hal/hal.h>
#include <drivers/keyboard.h>
#include <mm/kstack.h>
#include <hal/apic.h>
#include <hal/percpu.h>
#include <hal/clock.h>
#include <hal/timer.h>
#include <mm/memory.h>
#include <multiboot.h>
#include <fs/vfs.h>
#include <hal/block.h>
#include <drivers/acpi.h>
#include <drivers/pci.h>
#include <drivers/ahci.h>
#include <drivers/nvme.h>
#include <fs/procfs.h>
#include <fs/devfs.h>
#include <fs/tmpfs.h>
#include <drivers/mouse.h>
#include <drivers/video.h>
#include <proc/sched.h>
#include <drivers/serial.h>
#include <net/net.h>
#include <fs/initrd.h>

// Copy of the Multiboot2 information (in the kernel bss, safe from the heap)
static boot_info_t boot_info;

boot_info_t *get_boot_info() {
    return &boot_info;
}

int kmain(uint32_t magic, uintptr_t mbi_addr) {
    
    // This CPU's data (GS base): spinlocks and the scheduler use it
    percpu_early_init();
    
    // Read the boot information first: GRUB may have placed it where the heap goes
    int ok = multiboot2_parse(magic, mbi_addr, &boot_info);
    
    serial_init();
    kmsg_init();
    video_init(25, 80);
    printk(KERN_NOTICE "MyOS x86_64%s%s\n", boot_info.cmdline[0] ? ", command line: " : "", boot_info.cmdline);
    
    if(!ok) {
        printk(KERN_EMERG "MyOS must be loaded by a Multiboot2 bootloader (GRUB: multiboot2)\n");
        while(1)
            halt();
    }
    
    pmm_init(boot_info.mem_upper + boot_info.mem_lower, (void *) boot_info.mmap,
             boot_info.mmap_count * sizeof(boot_mmap_entry_t));
    vmm_init();
    // The archive of the programs (GRUB module2) out of the kernel heap's way
    initrd_early();
    kheap_init();
    kstack_init();
    
    vbe_init(&boot_info);
    
    hal_init();

    // Firmware tables, then the PCI buses (PCI Express needs the ACPI MCFG table)
    acpi_init();
    // The APICs instead of the 8259s (if the MADT describes them)
    disable_int();
    apic_init();
    enable_int();
    // Clock source (TSC, HPET...) and the event timer (local APIC timer)
    clock_init();
    timer_init();
    pci_init();
    
    keyboard_init();
    mouse_init();
    
    syscall_init();
    install_tss();
    // The other CPUs (they wait outside the scheduler for now)
    smp_boot();
    
    vfs_init();
    block_init();
    floppy_init();
    ata_init();
    ahci_init();
    nvme_init();
    // Network card (e1000) and the addresses from the command line
    net_init();
    vfs_mount_boot();
    
    sched_init();
    
    while(1)
        halt();
    
    return 0;
}

