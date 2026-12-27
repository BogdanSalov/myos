#ifndef POWER_H
#define POWER_H

/*
 * Turning the computer off and restarting it (kernel/arch/x86_64/power.c)
 */
void power_off() __attribute__((noreturn));
void reboot() __attribute__((noreturn));

#endif
