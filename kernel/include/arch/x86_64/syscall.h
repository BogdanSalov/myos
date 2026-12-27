/*
 * Setup of the syscall instruction (kernel/arch/x86_64/syscall.c)
 */

#ifndef SYSCALL_H
#define SYSCALL_H

#include <drivers/video.h>

void syscall_init();
void syscall_init_cpu();      // MSRs of the syscall instruction (each AP too)

#endif
