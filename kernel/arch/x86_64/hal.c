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

#include <arch/x86_64/fpu.h>
#include <drivers/acpi.h>
#include <arch/x86_64/hal.h>

void hal_init() {
    disable_int();
    fpu_init();
    gdt_init();
    idt_init(0x8);
    pic_init(0x20, 0x28);
    pit_init();
    // 1000 Hz: one tick per millisecond (thread time slices are expressed in ms)
    pit_start_counter(PIT_FREQUENCY, PIT_COUNTER_0, PIT_MODE_SQUAREWAVEGEN);
    enable_int();
}

/**
 * Waits for the given number of milliseconds (interrupts must be enabled)
 */
void sleep(int ms) {
    if(ms <= 0)
        return;
    uint32_t start = get_total_ticks();
    while(get_total_ticks() - start < (uint32_t) ms)
        halt();
}

/**
 * Turns the computer off: ACPI S5 (real PCs and emulators), then the ports of
 * the emulators (QEMU, Bochs, VirtualBox) if ACPI didn't work
 */
void power_off() {
    acpi_poweroff();            // returns if it didn't work
    disable_int();
    outportw(0x604, 0x2000);    // QEMU (q35/i440fx with ACPI)
    outportw(0xB004, 0x2000);   // Bochs, old QEMU
    outportw(0x4004, 0x3400);   // VirtualBox
    while(1)
        asm volatile("hlt");
}

void reboot() {
    disable_int();
    acpi_reset();               // the FADT reset register, if there is one
    outportb(0xCF9, 0x02);      // reset control register (PCI chipsets)
    outportb(0xCF9, 0x06);
    for(volatile int k = 0; k < 1000000; k++);
    outportb(0x64, 0xFE);       // keyboard controller
}

