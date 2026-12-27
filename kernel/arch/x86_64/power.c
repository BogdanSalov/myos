/*
 * Turning the computer off and restarting it (kernel/include/arch/x86_64/power.h)
 */

#include <arch/x86_64/power.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/cpu.h>
#include <drivers/acpi.h>
#include <drivers/io.h>

static void __attribute__((noreturn)) stop_here() {
    disable_int();
    while(1)
        halt();
}

/**
 * ACPI S5; if the tables have none, the power management ports QEMU's machines use
 */
void power_off() {
    acpi_poweroff();            // returns if it didn't work
    disable_int();
    outportw(0x604, 0x2000);
    stop_here();
}

/**
 * The reset register of the ACPI tables, else the one of the chipset (a warm reset
 * request, then the reset itself), else a triple fault: an exception with an
 * empty IDT
 */
void reboot() {
    disable_int();
    acpi_reset();
    outportb(0xCF9, 0x02);
    udelay(50);
    outportb(0xCF9, 0x06);
    mdelay(100);
    struct { uint16_t limit; uint64_t base; } __attribute__((__packed__)) none = { 0, 0 };
    asm volatile("lidt %0; ud2" : : "m" (none));
    stop_here();
}
