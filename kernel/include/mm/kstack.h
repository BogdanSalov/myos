#ifndef KSTACK_H
#define KSTACK_H

#include <types.h>

/*
 * Kernel stacks of the threads, in their own part of the kernel half:
 * every stack has 16KB of unmapped guard pages below it, so a stack overflow
 * is a page fault (reported with the process name) and not a silent
 * overwrite of other kernel memory
 */
#define KSTACK_BASE         0xFFFFA00000000000ULL
#define KSTACK_PAGES        4           // 16KB of stack
#define KSTACK_GUARD_PAGES  4           // 16KB of guard below it
#define KSTACK_SLOT         ((KSTACK_PAGES + KSTACK_GUARD_PAGES) * 4096ULL)
#define KSTACK_MAX          8192        // thread stacks and per-CPU startup/IST stacks
#define KSTACK_END          (KSTACK_BASE + KSTACK_MAX * KSTACK_SLOT)

void kstack_init();
void *kstack_alloc();           // lowest address of the stack, NULL if no memory
void kstack_free(void *stack);
int kstack_is_guard(uint64_t addr);

#endif
