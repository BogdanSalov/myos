/*
 * FPU / SSE state of the threads (kernel/include/arch/x86_64/fpu.h)
 */

#include <arch/x86_64/fpu.h>
#include <mm/kheap.h>
#include <shared/string.h>

static uint8_t initial[FPU_STATE_SIZE] __attribute__((aligned(16)));

void fpu_init() {
    fpu_cpu_init();
    fpu_save(initial);
}

/**
 * FPU/SSE control bits of this CPU (each AP when it starts) and a reset FPU
 */
void fpu_cpu_init() {
    uint64_t cr0, cr4;
    asm volatile("mov %%cr0, %0" : "=r" (cr0));
    cr0 &= ~((1UL << 2) | (1UL << 3));     // no emulation, no task switched trap
    cr0 |= (1UL << 1) | (1UL << 5);         // monitor coprocessor, native x87 errors (#MF)
    asm volatile("mov %0, %%cr0" : : "r" (cr0));
    asm volatile("mov %%cr4, %0" : "=r" (cr4));
    cr4 |= (1UL << 9) | (1UL << 10);        // FXSAVE/SSE, SIMD exceptions (#XM)
    asm volatile("mov %0, %%cr4" : : "r" (cr4));
    // The state every thread starts with: x87 reset, SSE exceptions masked, round to nearest
    uint32_t mxcsr = 0x1F80;
    asm volatile("fninit; ldmxcsr %0" : : "m" (mxcsr));
}

void *fpu_alloc() {
    uint8_t *raw = kmalloc(FPU_STATE_SIZE + 32);
    if(raw == NULL)
        return NULL;
    uint8_t *state = (uint8_t *) (((uintptr_t) raw + 8 + 15) & ~(uintptr_t) 15);
    ((void **) state)[-1] = raw;
    memcpy(state, initial, FPU_STATE_SIZE);
    return state;
}

void fpu_copy_initial(void *state) {
    memcpy(state, initial, FPU_STATE_SIZE);
}

void fpu_free(void *state) {
    if(state)
        kfree(((void **) state)[-1]);
}
