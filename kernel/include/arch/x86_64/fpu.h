#ifndef FPU_H
#define FPU_H

#include <types.h>

/*
 * x87 FPU and SSE registers of the threads. The kernel itself never uses them
 * (it is built with -mgeneral-regs-only): the registers of the running thread stay
 * in the CPU during interrupts and system calls, and the scheduler saves and
 * restores them (FXSAVE / FXRSTOR, 512 bytes) when it switches thread.
 */
#define FPU_STATE_SIZE 512

void fpu_init();                // CR0/CR4 bits, the state of a new thread
void fpu_cpu_init();            // CR0/CR4 bits of this CPU (the APs)
void *fpu_alloc();              // a new state (16 byte aligned), NULL if no memory
void fpu_free(void *state);
void fpu_copy_initial(void *state);

static inline void fpu_save(void *state) {
    asm volatile("fxsave64 (%0)" : : "r" (state) : "memory");
}

static inline void fpu_restore(void *state) {
    asm volatile("fxrstor64 (%0)" : : "r" (state) : "memory");
}

#endif
