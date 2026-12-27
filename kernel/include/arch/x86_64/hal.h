/*
 * The basic hardware in one include (kernel/arch/x86_64/hal.c)
 *
 * Based on code Copyright 2016 Davide Pianca (Apache 2.0)
 */

#ifndef HAL_H
#define HAL_H

#include <drivers/ata.h>
#include <drivers/cpu.h>
#include <drivers/dma.h>
#include <drivers/device.h>
#include <arch/x86_64/exception.h>
#include <drivers/floppy.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/syscall.h>
#include <arch/x86_64/tss.h>
#include <drivers/io.h>
#include <drivers/keyboard.h>
#include <mm/memory.h>
#include <drivers/pic.h>
#include <drivers/pit.h>
#include <types.h>

extern uint8_t kernel_start[];
extern uint8_t kernel_end[];

void hal_init();
void sleep(int s);
void reboot();
void power_off();

#endif

