#ifndef PANIC_H
#define PANIC_H

#include <types.h>

/*
 * Stops the system: prints the message and the call chain (function names from
 * the symbol table linked into the kernel), then halts the CPU
 */
void panic(const char *fmt, ...) __attribute__((noreturn));

// The CPU that panicked (-1: none)
extern volatile int panic_cpu;

// Same, starting the call chain at a saved rip/rbp (an exception in the kernel)
void panic_at(uint64_t rip, uint64_t rbp, const char *fmt, ...) __attribute__((noreturn));

// Prints the call chain that starts at rip/rbp (rbp chain: needs frame pointers)
void backtrace(uint64_t rip, uint64_t rbp);

// Name of the kernel function that contains addr (NULL if unknown), *off = addr - start
const char *ksym_lookup(uint64_t addr, uint64_t *off);

#define ASSERT(cond) do { \
        if(!(cond)) \
            panic("ASSERT(%s) failed at %s:%d", #cond, __FILE__, __LINE__); \
    } while(0)

#endif
