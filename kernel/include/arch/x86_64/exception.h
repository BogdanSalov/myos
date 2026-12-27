/*
 * CPU exceptions (kernel/arch/x86_64/exception.c)
 */

#ifndef EXCEPTION_H
#define EXCEPTION_H

#include <arch/x86_64/idt.h>

/**
 * Handler of the CPU exceptions (vectors 0 - 31): in kernel mode the system stops,
 * in user mode the process is terminated
 */
void exception_handler(struct regs *r);

#endif
